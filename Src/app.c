#include "app.h"
#include "board.h"
#include "commands.h"
#include "control.h"
#include "faults.h"
#include "heat_model.h"
#include "profiles.h"
#include "sensors.h"
#include "settings.h"
#include "temps.h"
#include "tune.h"
#include "supervisor.h"
#include "serial_log.h"
#include "storage.h"
#include "ui.h"
#include <string.h>

#define APP_TEMP_UPDATE_MS 250U
#define APP_SERIAL_FLASH_START_MS 80U
#define APP_BAKE_BAND_C_X10 20
#define APP_SUMMARY_PEAK_BAND_C_X10 20
#define APP_PROFILE_FAN_PULSE_PERIOD_MS 3000U
#define APP_TARGET_MIN_C_X10      300
#define APP_TARGET_MAX_C_X10     2600
#define APP_DEADBAND_MIN_C_X10      5
#define APP_DEADBAND_MAX_C_X10    300
#define APP_COOL_MARGIN_MIN_C_X10  10
#define APP_COOL_MARGIN_MAX_C_X10  500
#define APP_PROFILE_FAN_DUTY_MIN_PCT   0
#define APP_PROFILE_FAN_DUTY_MAX_PCT 100
#define APP_CASE_FAN_CJ_MIN_C_X10   200
#define APP_CASE_FAN_CJ_MAX_C_X10   700

#define APP_LEFT_GAIN_MIN_X1000    800
#define APP_LEFT_GAIN_MAX_X1000   1200
#define APP_RIGHT_GAIN_MIN_X1000   800
#define APP_RIGHT_GAIN_MAX_X1000  1200
#define APP_CAL_OFFSET_MIN_C_X10  -200
#define APP_CAL_OFFSET_MAX_C_X10   200

static app_status_t g_app;
static app_run_trace_t g_run_trace;
static uint32_t g_last_temp_update_ms;
static uint8_t g_run_trace_active;
static uint32_t g_run_trace_start_ms;
static uint8_t g_run_summary_cooling;
static int16_t g_run_trace_offset_c_x10; /* The unified offset the run started at. */
static uint32_t g_run_last_control_ms;
static uint16_t g_live_interval_ds;
static uint8_t g_run_trace_cross_valid;
static uint32_t g_run_trace_cross_last_ms;
static int16_t g_run_trace_cross_last_temp_c_x10;
static uint32_t g_bake_duration_ms;
static uint32_t g_bake_start_ms;

/* The run is over, however it ended. Only a finished sequence is fitted. */
static void app_end_tune(void)
{
    if (g_app.tuning == 0U)
        return;
    g_app.tuning = 0U;
    tune_end();
}

static void app_clear_bake(void)
{
    g_bake_duration_ms = 0U;
    g_app.bake_duration_s = 0U;
    g_app.bake_warming_up = 0U;
    g_app.bake_remaining_s = 0U;
}

static bool app_update_bake(uint32_t now_ms, bool cj_ok)
{
    if (g_bake_duration_ms == 0U)
        return false;
    if (g_app.bake_warming_up)
    {
        int error = g_app.temps.oven_avg_c_x10 - control_hold_target();
        if (!cj_ok || !g_app.temps.oven_avg_valid || error < -APP_BAKE_BAND_C_X10 ||
            error > APP_BAKE_BAND_C_X10)
            return false;
        g_bake_start_ms = now_ms;
        g_app.bake_warming_up = 0U;
    }

    uint32_t elapsed_ms = now_ms - g_bake_start_ms;
    if (elapsed_ms >= g_bake_duration_ms)
    {
        /* End before supervisor_step, as for a profile completing at its limit. */
        app_stop_hold(now_ms);
        return true;
    }
    g_app.bake_remaining_s = (g_bake_duration_ms - elapsed_ms + 999U) / 1000U;
    return false;
}

static void app_run_trace_clear(void)
{
    memset(&g_run_trace, 0, sizeof(g_run_trace));
    g_run_trace_active = 0U;
    g_run_trace_start_ms = 0U;
    g_run_summary_cooling = 0U;
    g_run_trace_cross_valid = 0U;
    g_run_trace_cross_last_ms = 0U;
    g_run_trace_cross_last_temp_c_x10 = 0;
}

static void app_run_trace_update_target_hits(uint32_t now_ms, const profile_status_t *profile, int16_t temp_c_x10)
{
    const profile_t *selected = profiles_get_profile();
    if (selected->kind != PROFILE_STEPS)
        return;

    for (uint8_t step = 0U; step <= profile->current_step; ++step)
    {
        if (g_run_trace.target_hit_valid[step])
            continue;

        /* Compared as the run follows them, in sensor temperature. The hit is kept as the profile's own number. */
        int16_t asked = profiles_segment(selected, step).target_c_x10;
        int16_t target = temps_setpoint_c_x10(asked);
        int16_t previous_target = step == 0U ? profile->start_c_x10 :
                                               temps_setpoint_c_x10(profiles_segment(selected, step - 1U).target_c_x10);
        int16_t last_temp = g_run_trace_cross_last_temp_c_x10;
        uint32_t hit_elapsed_ms = now_ms - g_run_trace_start_ms;
        bool rising = target >= previous_target;
        if (rising ? temp_c_x10 < target : temp_c_x10 > target)
            continue;
        if (g_run_trace_cross_valid && (rising ? last_temp < target : last_temp > target))
        {
            int32_t interval = (int32_t)(now_ms - g_run_trace_cross_last_ms);
            hit_elapsed_ms = g_run_trace_cross_last_ms - g_run_trace_start_ms +
                             (uint32_t)((target - last_temp) * interval / (temp_c_x10 - last_temp));
        }

        g_run_trace.target_hit_valid[step] = 1U;
        g_run_trace.target_hit_elapsed_ms[step] = hit_elapsed_ms;
        g_run_trace.target_hit_c_x10[step] = asked;
    }
    g_run_trace_cross_last_ms = now_ms;
    g_run_trace_cross_last_temp_c_x10 = temp_c_x10;
    g_run_trace_cross_valid = 1U;
}

static void app_live_sample(uint32_t now_ms, const profile_status_t *profile, bool average_valid)
{
    app_live_sample_t *latest = &g_run_trace.live_latest;
    latest->elapsed_ds = (now_ms - g_run_trace_start_ms) / 100U;
    /* The trace holds board temperatures, as the screen shows them. */
    if (!profile->paused)
        latest->aim_c_x10 = temps_board_setpoint_c_x10(profile->aim_c_x10);
    latest->measured_c_x10 = average_valid ? temps_board_c_x10(g_app.temps.oven_avg_c_x10) : INT16_MIN;
    g_run_trace.live_profile_ms = profile->elapsed_ms;

    uint16_t count = g_run_trace.live_count;
    if (count && latest->elapsed_ds - g_run_trace.live[count - 1U].elapsed_ds < g_live_interval_ds)
        return;
    if (count == APP_RUN_TRACE_MAX_SAMPLES)
    {
        /* Keep the first sample and double the spacing. The latest control
         * sample is always plotted separately from the retained history. */
        for (uint16_t i = 0; i < count / 2U; ++i)
            g_run_trace.live[i] = g_run_trace.live[i * 2U];
        count /= 2U;
        g_live_interval_ds *= 2U;
    }
    g_run_trace.live[count] = *latest;
    g_run_trace.live_count = count + 1U;
}

static void app_run_summary_sample(uint32_t now_ms, bool average_valid)
{
    uint32_t interval_ms = now_ms - g_run_last_control_ms;
    g_run_last_control_ms = now_ms; /* Never carry an invalid interval forward. */
    /* A run is counted at one unified offset: one changed during the cool-down ends the count. */
    if (g_run_trace_offset_c_x10 != settings_get()->unified_offset_c_x10)
    {
        g_run_summary_cooling = 0U;
        return;
    }
    if (!average_valid)
        return;

    int16_t average = temps_board_c_x10(g_app.temps.oven_avg_c_x10);
    if (g_run_summary_cooling && average < g_run_trace.melting_c_x10 &&
        average < g_run_trace.peak_c_x10 - APP_SUMMARY_PEAK_BAND_C_X10)
    {
        g_run_summary_cooling = 0U;
        return;
    }
    if (average > g_run_trace.peak_c_x10)
        g_run_trace.peak_c_x10 = average;
    /* Credit the interval ending at this sample, starting no earlier than the run. */
    if (average >= g_run_trace.melting_c_x10)
        g_run_trace.above_melt_ms += interval_ms;
}

static void app_run_trace_start(uint32_t now_ms, int16_t temp_c_x10, int16_t peak_target)
{
    uint32_t nominal_ms = profiles_get_total_duration_ms(profiles_get_profile());

    app_run_trace_clear();
    g_run_trace.valid = 1U;
    g_run_trace.nominal_duration_ms = nominal_ms;
    g_run_trace_offset_c_x10 = settings_get()->unified_offset_c_x10;
    g_run_trace_active = 1U;
    g_run_trace_start_ms = now_ms;
    g_run_last_control_ms = now_ms;
    g_run_trace.peak_c_x10 = INT16_MIN;
    g_run_trace.melting_c_x10 = profiles_get_melting_c_x10(peak_target);
    g_live_interval_ds = 2U;
    bool average_valid = g_app.temps.oven_avg_valid && g_app.temps.cj_valid;
    app_live_sample(now_ms, profiles_get_status(), average_valid);

    g_run_trace_cross_valid = average_valid;
    g_run_trace_cross_last_ms = now_ms;
    g_run_trace_cross_last_temp_c_x10 = temp_c_x10;
}

static void app_run_trace_finish(uint32_t now_ms, uint8_t completed)
{
    if (g_run_trace_active != 0U)
    {
        g_run_trace.total_elapsed_ms = now_ms - g_run_trace_start_ms;
        g_run_trace.completed = completed;
        g_run_summary_cooling = completed;
    }

    g_run_trace_active = 0U;
}

static int16_t app_clamp_i16(int16_t value, int16_t min_value, int16_t max_value)
{
    if (value < min_value)
    {
        return min_value;
    }
    if (value > max_value)
    {
        return max_value;
    }
    return value;
}

static void app_apply_outputs(uint32_t now_ms, supervisor_cycle_t *cycle)
{
    const control_status_t *control = control_get_status();
    uint8_t heat_on = 0U;
    uint8_t fan_on = 0U;
    uint8_t between_pulses = 0U; /* A profile's fan is asked for and its pulse is off. */

    if (g_app.fault_critical != 0U)
    {
        heat_on = 0U;
        fan_on = 1U;
    }
    else if (g_app.fan_forced_on != 0U && !g_app.profile_active && !g_app.control_enabled)
    {
        heat_on = 0U;
        fan_on = 1U;
    }
    else
    {
        heat_on = control->heat_request;
        fan_on = control->fan_request;

        if (fan_on != 0U && g_app.tuning == 0U)
        {
            int16_t fan_forbidden_ceiling_c_x10 = (int16_t)(control->target_c_x10 + control->deadband_c_x10);

            if (!g_app.profile_active && control->control_temp_c_x10 <= fan_forbidden_ceiling_c_x10)
            {
                /* Final output-level guard: normal automatic fan control is
                 * physically forbidden at/below target + deadband.
                 *
                 * This uses the same chamber-average control temperature used by
                 * control.c, so the fan cannot keep running just because one
                 * probe is hotter while the displayed/profile chamber temp has
                 * already fallen into the heating no-go zone.
                 */
                fan_on = 0U;
            }
            else if (g_app.profile_active != 0U)
            {
                uint8_t duty_percent = settings_get()->profile_fan_duty_percent;

                if (duty_percent == 0U)
                {
                    fan_on = 0U;
                }
                else if (duty_percent < 100U)
                {
                    uint32_t pulse_pos_ms = now_ms % APP_PROFILE_FAN_PULSE_PERIOD_MS;
                    uint32_t on_time_ms = ((uint32_t)duty_percent * APP_PROFILE_FAN_PULSE_PERIOD_MS) / 100U;

                    if (on_time_ms == 0U)
                    {
                        on_time_ms = 1U;
                    }
                    if (pulse_pos_ms >= on_time_ms)
                    {
                        fan_on = 0U;
                        between_pulses = 1U;
                    }
                }
            }
        }
    }

    cycle->heat_request = heat_on;
    cycle->fan_request = fan_on;
    cycle->fan_cooling = (fan_on != 0U || between_pulses != 0U) &&
                         (g_app.profile_active == 0U || settings_get()->profile_fan_duty_percent > 0U);
    g_app.heat_output_on = supervisor_step(now_ms, cycle);
    control_outputs_applied(g_app.heat_output_on != 0U, (FAN_CTRL_GPIO_Port->ODR & FAN_CTRL_Pin) != 0U);
    g_app.fault_bits = faults_display_bits(cycle, supervisor_stop()->cause);
    g_app.fault_critical = supervisor_stop()->cause != STOP_NONE;
    if (g_app.fault_critical)
    {
        profiles_abort();
        supervisor_end_run();
        control_set_enabled(0U);
        heat_model_forget_drift(); /* Nor does the next run start from what a stopped one learned. */
        app_clear_bake();
        tune_cancel(); /* A stopped run is not fitted. */
        g_app.tuning = 0U;
        app_run_trace_finish(now_ms, 0U);
        g_run_summary_cooling = 0U;
        g_app.fan_forced_on = 0U;
        g_app.control_enabled = 0U;
        g_app.control_heat_request = 0U;
        g_app.control_fan_request = 0U;
        g_app.profile_active = 0U;
        g_app.profile_paused = 0U;
    }

    {
        const settings_data_t *settings = settings_get();
        uint8_t case_fan_on = g_app.case_fan_output_on;
        int16_t case_fan_off_c_x10 = (int16_t)(settings->case_fan_cj_setpoint_c_x10 - settings->control_deadband_c_x10);

        if (g_app.fault_critical != 0U)
        {
            case_fan_on = 1U;
        }
        else if (g_app.temps.cj_c_x10 >= settings->case_fan_cj_setpoint_c_x10)
        {
            case_fan_on = 1U;
        }
        else if (g_app.temps.cj_c_x10 <= case_fan_off_c_x10)
        {
            case_fan_on = 0U;
        }

        board_case_fan_set(case_fan_on != 0U);
        g_app.case_fan_output_on = case_fan_on;
    }

}

static int16_t max_temp(int16_t a, int16_t b) { return a > b ? a : b; }

static void app_update_profile_display(void)
{
    const profile_status_t *profile = profiles_get_status();
    int16_t profile_current_c_x10 = g_app.temps.oven_avg_valid != 0U
        ? g_app.temps.oven_avg_c_x10
        : (int16_t)((g_app.temps.left_c_x10 + g_app.temps.right_c_x10) / 2);
    g_app.profile_active = profile->active;
    g_app.profile_paused = profile->paused;
    g_app.profile_completed = profile->completed;
    g_app.profile_step_index = profile->current_step;
    g_app.profile_step_count = profile->step_count;
    g_app.profile_step_elapsed_s = profile->step_elapsed_ms / 1000U;
    g_app.profile_step_remaining_s = profile->step_remaining_ms / 1000U;
    int16_t target_c_x10 = temps_board_setpoint_c_x10(profile->current_target_c_x10);
    profile_current_c_x10 = temps_board_c_x10(profile_current_c_x10);
    if (g_app.display_units_f != 0U)
    {
        g_app.profile_target_display_x10 = temps_c_to_f_x10(target_c_x10);
        g_app.profile_current_display_x10 = temps_c_to_f_x10(profile_current_c_x10);
    }
    else
    {
        g_app.profile_target_display_x10 = target_c_x10;
        g_app.profile_current_display_x10 = profile_current_c_x10;
    }
}

static int16_t display_temp(int16_t value)
{
    return g_app.display_units_f ? temps_c_to_f_x10(value) : value;
}

int16_t app_shown_side_c_x10(int16_t side_c_x10, int16_t mean_c_x10)
{
    return temps_shown_side_c_x10(side_c_x10, g_app.temps.one_probe ? g_app.temps.oven_avg_c_x10 : mean_c_x10);
}

static void refresh_display_values(void)
{
    const settings_data_t *settings = settings_get();
    const control_status_t *control = control_get_status();
    bool following = profiles_get_status()->active && control->enabled;
    g_app.control_target_display_x10 = display_temp(following ? temps_board_setpoint_c_x10(control->target_c_x10) :
                                                    control_hold_shown_c_x10());
    g_app.control_target_limited = !following && control_hold_limited();
    g_app.control_temp_display_x10 = display_temp(temps_board_c_x10(control->control_temp_c_x10));
    g_app.control_deadband_display_x10 = display_temp(settings->control_deadband_c_x10) - display_temp(0);
    g_app.control_cool_margin_display_x10 = display_temp(settings->control_cool_margin_c_x10) - display_temp(0);
    g_app.profile_fan_duty_percent = settings->profile_fan_duty_percent;
    g_app.case_fan_cj_setpoint_display_x10 = display_temp(settings->case_fan_cj_setpoint_c_x10);
    app_update_profile_display();
    int16_t mean_c_x10 = (int16_t)((g_app.temps.left_c_x10 + g_app.temps.right_c_x10) / 2);
    g_app.temps.left_display_x10 = display_temp(app_shown_side_c_x10(g_app.temps.left_c_x10, mean_c_x10));
    g_app.temps.right_display_x10 = display_temp(app_shown_side_c_x10(g_app.temps.right_c_x10, mean_c_x10));
    g_app.temps.cj_display_x10 = display_temp(g_app.temps.cj_c_x10);
    g_app.temps.oven_avg_display_x10 = display_temp(temps_board_c_x10(g_app.temps.oven_avg_c_x10));
}

void app_refresh_settings_display(void)
{
    g_app.display_units_f = settings_get()->display_units_f;
    refresh_display_values();
}

static void app_update_temperature_snapshot(void)
{
    sensor_adc_sample_t left_sample;
    sensor_adc_sample_t right_sample;
    sensor_adc_sample_t cj_sample;

    sensors_adc_sample_channel(ADC_CHANNEL_0, &left_sample);
    sensors_adc_sample_channel(ADC_CHANNEL_2, &right_sample);
    sensors_adc_sample_channel(ADC_CHANNEL_6, &cj_sample);

    g_app.temps.left_raw = left_sample.raw;
    g_app.temps.right_raw = right_sample.raw;
    g_app.temps.cj_raw = cj_sample.raw;
    g_app.temps.left_filtered_raw = left_sample.filtered_raw;
    g_app.temps.right_filtered_raw = right_sample.filtered_raw;
    g_app.temps.cj_filtered_raw = cj_sample.filtered_raw;

    g_app.temps.left_mv = left_sample.raw_mv;
    g_app.temps.right_mv = right_sample.raw_mv;
    g_app.temps.cj_mv = cj_sample.raw_mv;
    g_app.temps.left_filtered_mv = left_sample.filtered_mv;
    g_app.temps.right_filtered_mv = right_sample.filtered_mv;
    g_app.temps.cj_filtered_mv = cj_sample.filtered_mv;

    uint8_t left_valid;
    uint8_t right_valid;
    uint8_t was_active;

    g_app.temps.cj_c_x10 = temps_cold_junction_mv_to_temp_c_x10(g_app.temps.cj_filtered_mv);
    g_app.temps.left_c_x10 = temps_left_probe_mv_to_temp_c_x10(g_app.temps.left_filtered_mv, g_app.temps.cj_c_x10);
    g_app.temps.right_c_x10 = temps_right_probe_mv_to_temp_c_x10(g_app.temps.right_filtered_mv, g_app.temps.cj_c_x10);

    int16_t raw_cj = temps_cold_junction_mv_to_temp_c_x10(cj_sample.raw_mv);
    supervisor_cycle_t cycle = {
        .valid = {left_sample.valid, right_sample.valid},
        .cj_valid = cj_sample.valid,
        .cj_hot = raw_cj > 700 || g_app.temps.cj_c_x10 > 700,
        .calibrated = {g_app.temps.left_c_x10, g_app.temps.right_c_x10},
        .code = {left_sample.raw, right_sample.raw},
    };
    g_app.temps.left_uncalibrated_c_x10 =
        temps_probe_mv_to_temp_c_x10_raw(left_sample.filtered_mv, g_app.temps.cj_c_x10);
    g_app.temps.right_uncalibrated_c_x10 =
        temps_probe_mv_to_temp_c_x10_raw(right_sample.filtered_mv, g_app.temps.cj_c_x10);
    cycle.uncalibrated[0] = g_app.temps.left_uncalibrated_c_x10;
    cycle.uncalibrated[1] = g_app.temps.right_uncalibrated_c_x10;
    cycle.peak[0] = max_temp(cycle.calibrated[0], cycle.uncalibrated[0]);
    cycle.peak[1] = max_temp(cycle.calibrated[1], cycle.uncalibrated[1]);

    left_valid = cycle.valid[0];
    right_valid = cycle.valid[1];
    g_app.temps.cj_valid = cycle.cj_valid;
    g_app.fault_bits = faults_display_bits(&cycle, supervisor_stop()->cause);
    g_app.fault_critical = supervisor_stop()->cause != STOP_NONE;

    g_app.temps.one_probe = (left_valid != 0U) != (right_valid != 0U);
    if ((left_valid != 0U) && (right_valid != 0U))
    {
        g_app.temps.oven_avg_c_x10 = (int16_t)((g_app.temps.left_c_x10 + g_app.temps.right_c_x10) / 2);
        g_app.temps.oven_avg_valid = 1U;
    }
    else if (left_valid != 0U)
    {
        g_app.temps.oven_avg_c_x10 = g_app.temps.left_c_x10;
        g_app.temps.oven_avg_valid = 1U;
    }
    else if (right_valid != 0U)
    {
        g_app.temps.oven_avg_c_x10 = g_app.temps.right_c_x10;
        g_app.temps.oven_avg_valid = 1U;
    }
    else
    {
        g_app.temps.oven_avg_c_x10 = 0;
        g_app.temps.oven_avg_valid = 0U;
    }

    uint32_t now_ms = HAL_GetTick();
    const profile_status_t *profile = profiles_get_status();
    was_active = profile->active;
    uint8_t preheating = profile->preheating;
    if (preheating && !profile->paused && control_preheated(profiles_first_rise_c_s()))
        profiles_end_preheat(now_ms);
    profiles_update(now_ms, g_app.temps.oven_avg_valid, g_app.temps.oven_avg_c_x10);
    /* The trace, the graph and the summary start with the profile's clock. */
    if (preheating && !profile->preheating)
        g_run_trace_start_ms = g_run_last_control_ms = g_run_trace_cross_last_ms = now_ms;
    bool average_valid = g_app.temps.oven_avg_valid && cycle.cj_valid;
    bool summary_valid = average_valid && !cycle.cj_hot;
    if (was_active && g_run_trace_active && !profile->preheating)
    {
        app_live_sample(now_ms, profile, average_valid);
        app_run_summary_sample(now_ms, summary_valid);
    }
    if (was_active && !profile->preheating)
    {
        if (average_valid)
            app_run_trace_update_target_hits(now_ms, profile, g_app.temps.oven_avg_c_x10);
        else
            g_run_trace_cross_valid = 0U;
    }

    if (was_active && !profile->active)
    {
        /* Completion and the deadline use the same sample time. */
        control_set_enabled(0U);
        supervisor_end_run();
    }

    bool bake_finished = app_update_bake(now_ms, cycle.cj_valid && !cycle.cj_hot);
    control_update(g_app.temps.left_c_x10,
                   g_app.temps.right_c_x10,
                   g_app.temps.cj_c_x10,
                   g_app.fault_bits,
                   g_app.fault_critical, profile);
    {
        const control_status_t *control = control_get_status();
        cycle.heating = profile->active || control->enabled;
        cycle.cannot_follow = profile->cannot_follow;
        cycle.model_lost = control->model_lost;
        cycle.control_complete = true;
        cycle.target = control->target_c_x10;
        g_app.control_enabled = control->enabled;
        g_app.control_heat_request = control->heat_request;
        g_app.control_fan_request = control->fan_request;
    }
    refresh_display_values();

    app_apply_outputs(now_ms, &cycle);
    /* After the outputs, so that a cycle that turns the heater on says so. */
    tune_sample(&(tune_sample_t){
        .heat_on = g_app.heat_output_on != 0U,
        .cj_valid = cycle.cj_valid,
        .cj_hot = cycle.cj_hot,
        .valid = {cycle.valid[0], cycle.valid[1]},
        .code = {cycle.code[0], cycle.code[1]},
        .cj_c_x10 = g_app.temps.cj_c_x10,
        .rise_c_x10 = {(int16_t)(g_app.temps.left_uncalibrated_c_x10 - g_app.temps.cj_c_x10),
                       (int16_t)(g_app.temps.right_uncalibrated_c_x10 - g_app.temps.cj_c_x10)},
    });
    if (g_app.fault_critical)
        refresh_display_values();
    if (g_run_summary_cooling)
        app_run_summary_sample(now_ms, summary_valid);
    serial_log_mode_update(now_ms);
    if (was_active && !g_app.profile_active && !g_app.fault_critical)
    {
        app_run_trace_finish(now_ms, g_app.profile_completed);
        if (g_app.profile_completed)
            ui_run_finished(false);
    }
    if (bake_finished && !g_app.fault_critical)
        ui_run_finished(true);
    if (g_app.tuning && tune_sequence_done() && !g_app.fault_critical)
    {
        app_stop_hold(now_ms);
        ui_tune_finished();
    }
}

void app_init(void)
{
    const settings_data_t *settings;

    memset(&g_app, 0, sizeof(g_app));
    app_clear_bake();
    app_run_trace_clear();
    board_all_outputs_off();
    settings_init();
    profiles_init();
    control_init();
    sensors_analog_pins_init();
    sensors_filter_reset();
    g_last_temp_update_ms = HAL_GetTick();
    serial_log_init(g_last_temp_update_ms);
    commands_init();
    bool factory_reset = supervisor_init(g_last_temp_update_ms);
    tune_sample_reset((supervisor_reset_flags() & RCC_CSR_PORRSTF) != 0U);
    settings_save_result_t reset_result = factory_reset ? app_factory_reset() : SETTINGS_SAVE_UNCHANGED;
    settings = settings_get();
    g_app.display_units_f = settings->display_units_f;
    app_update_temperature_snapshot();
    ui_init(factory_reset, reset_result);
}

void app_task(uint32_t now_ms)
{
    /* A received stop takes effect before another control sample or button. */
    commands_apply_stop();
    if ((now_ms - g_last_temp_update_ms) >= APP_TEMP_UPDATE_MS)
    {
        g_last_temp_update_ms = now_ms;
        app_update_temperature_snapshot();
        /* The fit uses a bounded slice of the cycle, only while no run can heat. */
        if (!profiles_get_status()->active && !control_get_status()->enabled)
        {
            const settings_data_t *settings = settings_get();
            int offsets = settings->left_offset_c_x10 + settings->right_offset_c_x10;
            tune_fit_task(!ui_editing() && supervisor_stop()->cause == STOP_NONE);
            int step = settings->left_offset_c_x10 + settings->right_offset_c_x10 - offsets;
            /* The save refitted the constants and moved the readings: the model starts again from the new average, or
             * a run begun now takes the jump for heat going missing. */
            if (step != 0)
                heat_model_reset((float)(g_app.temps.left_c_x10 + g_app.temps.right_c_x10 + step) * 0.05f);
        }
    }

    ui_task(HAL_GetTick());

    uint32_t now = HAL_GetTick();
    /* Leave time for the EEPROM read and main's next 10 ms poll. */
    bool eeprom_time = now - g_last_temp_update_ms < APP_TEMP_UPDATE_MS - STORAGE_DUMP_BUDGET_MS - 10U;
    serial_log_task(now, eeprom_time && !commands_eeprom_active());
    /* Check again at the writer, after record validation/CRC. Start in the
     * first 80 ms: 74 ms of flash leaves at least 96 ms for software and
     * polling, including the next pass's deferred LCD update.
     */
    commands_task(eeprom_time, g_last_temp_update_ms + APP_SERIAL_FLASH_START_MS);
}

const app_status_t *app_get_status(void)
{
    return &g_app;
}

const app_run_trace_t *app_get_run_trace(void)
{
    return &g_run_trace;
}

void app_toggle_fan_force(void)
{
    g_app.fan_forced_on ^= 1U;
}

void app_toggle_display_units(void)
{
    g_app.display_units_f ^= 1U;
    settings_set_display_units_f(g_app.display_units_f);
}

static void app_heat_off(void)
{
    board_heat_off();
    g_app.heat_output_on = 0U;
}

void app_toggle_heat_force(uint32_t now_ms)
{
    if (control_get_status()->enabled)
        app_stop_hold(now_ms);
    else
        app_start_hold(now_ms, 0, settings_get()->bake_minutes * 60000U);
}

void app_start_hold(uint32_t now_ms, int16_t target_override_c_x10, uint32_t duration_ms)
{
    if (profiles_get_status()->active || control_get_status()->enabled ||
        supervisor_stop()->cause != STOP_NONE)
        return;
    control_start_hold(target_override_c_x10);
    g_app.control_enabled = 1U;
    g_run_summary_cooling = 0U;
    g_bake_duration_ms = duration_ms;
    g_app.bake_duration_s = (uint16_t)(duration_ms / 1000U);
    g_app.bake_warming_up = duration_ms != 0U;
    supervisor_begin_run(now_ms, control_hold_target(), duration_ms);
    refresh_display_values();
    serial_log_mode_update(now_ms);
}

void app_stop_hold(uint32_t now_ms)
{
    if (profiles_get_status()->active || supervisor_stop()->cause != STOP_NONE)
        return;
    app_heat_off();
    supervisor_end_run();
    control_set_enabled(0U);
    app_end_tune();
    g_app.control_enabled = g_app.control_heat_request = g_app.control_fan_request = 0U;
    app_clear_bake();
    refresh_display_values();
    serial_log_mode_update(now_ms);
}

app_refusal_t app_sensor_refusal(void)
{
    if (g_app.fault_bits & FAULT_CJ_SENSOR)
        return g_app.temps.cj_valid ? APP_START_CJ_HOT : APP_START_CJ_INVALID;
    if (g_app.fault_bits & FAULT_LEFT_SENSOR)
        return APP_START_LEFT_PROBE;
    return g_app.fault_bits & FAULT_RIGHT_SENSOR ? APP_START_RIGHT_PROBE : APP_START_OK;
}

app_refusal_t app_tune_refusal(void)
{
    const app_temps_t *temps = &g_app.temps;

    if (supervisor_stop()->cause != STOP_NONE)
        return APP_START_STOPPED;
    if (profiles_get_status()->active || control_get_status()->enabled || (HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin))
        return APP_START_RUNNING;
    app_refusal_t why = app_sensor_refusal();
    if (why != APP_START_OK)
        return why;
    return temps->left_c_x10 >= TUNE_START_MAX_C_X10 || temps->right_c_x10 >= TUNE_START_MAX_C_X10
               ? APP_START_TOO_HOT : APP_START_OK;
}

app_refusal_t app_start_tune(uint32_t now_ms)
{
    app_refusal_t why = app_tune_refusal();
    if (why != APP_START_OK)
        return why;
    tune_begin();
    control_start_tune();
    g_app.control_enabled = g_app.tuning = 1U;
    g_run_summary_cooling = 0U;
    supervisor_begin_tune(now_ms, TUNE_TARGET_C_X10);
    refresh_display_values();
    serial_log_mode_update(now_ms);
    return APP_START_OK;
}

void app_adjust_hold_target_c_x10(int16_t delta_c_x10)
{
    int16_t stored = (int16_t)settings_get()->hold_target_c_x10;
    int16_t value = (int16_t)(stored + delta_c_x10);

    if (delta_c_x10 > 0)
    {
        /* Not past what a setpoint can reach at this offset. A stored number already past that (from a lower offset,
         * or over serial) is left as it is. */
        int16_t reach = temps_board_max_c_x10();
        if (value > reach)
            value = stored > reach ? stored : reach;
    }
    else if (delta_c_x10 < 0 && temps_setpoint_limited(stored))
        value = (int16_t)(temps_board_max_c_x10() + delta_c_x10); /* Down from what is shown, not from what is kept. */

    value = app_clamp_i16(value, APP_TARGET_MIN_C_X10, APP_TARGET_MAX_C_X10);
    settings_set_hold_target_c_x10(value);
}

void app_adjust_deadband_c_x10(int16_t delta_c_x10)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->control_deadband_c_x10 + delta_c_x10);

    value = app_clamp_i16(value, APP_DEADBAND_MIN_C_X10, APP_DEADBAND_MAX_C_X10);
    settings_set_control_deadband_c_x10(value);
}

void app_adjust_cool_margin_c_x10(int16_t delta_c_x10)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->control_cool_margin_c_x10 + delta_c_x10);

    value = app_clamp_i16(value, APP_COOL_MARGIN_MIN_C_X10, APP_COOL_MARGIN_MAX_C_X10);
    settings_set_control_cool_margin_c_x10(value);
}

void app_adjust_profile_fan_duty_percent(int16_t delta_percent)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)settings->profile_fan_duty_percent + delta_percent;

    value = app_clamp_i16(value, APP_PROFILE_FAN_DUTY_MIN_PCT, APP_PROFILE_FAN_DUTY_MAX_PCT);
    settings_set_profile_fan_duty_percent((uint8_t)value);
}

void app_adjust_case_fan_cj_setpoint_c_x10(int16_t delta_c_x10)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->case_fan_cj_setpoint_c_x10 + delta_c_x10);

    value = app_clamp_i16(value, APP_CASE_FAN_CJ_MIN_C_X10, APP_CASE_FAN_CJ_MAX_C_X10);
    settings_set_case_fan_cj_setpoint_c_x10(value);
}

void app_adjust_unified_offset_c_x10(int16_t delta_c_x10)
{
    settings_set_unified_offset_c_x10((int16_t)(settings_get()->unified_offset_c_x10 + delta_c_x10));
}

void app_adjust_left_cal_offset_c_x10(int16_t delta_c_x10)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->left_offset_c_x10 + delta_c_x10);

    value = app_clamp_i16(value, APP_CAL_OFFSET_MIN_C_X10, APP_CAL_OFFSET_MAX_C_X10);
    settings_set_left_calibration(settings->left_gain_x1000, value);
}

void app_adjust_left_cal_gain_x1000(int16_t delta_x1000)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->left_gain_x1000 + delta_x1000);

    value = app_clamp_i16(value, APP_LEFT_GAIN_MIN_X1000, APP_LEFT_GAIN_MAX_X1000);
    settings_set_left_calibration(value, settings->left_offset_c_x10);
}

void app_adjust_right_cal_offset_c_x10(int16_t delta_c_x10)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->right_offset_c_x10 + delta_c_x10);

    value = app_clamp_i16(value, APP_CAL_OFFSET_MIN_C_X10, APP_CAL_OFFSET_MAX_C_X10);
    settings_set_right_calibration(settings->right_gain_x1000, value);
}

void app_adjust_right_cal_gain_x1000(int16_t delta_x1000)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->right_gain_x1000 + delta_x1000);

    value = app_clamp_i16(value, APP_RIGHT_GAIN_MIN_X1000, APP_RIGHT_GAIN_MAX_X1000);
    settings_set_right_calibration(value, settings->right_offset_c_x10);
}

settings_save_result_t app_save_settings(void)
{
    return settings_save();
}

settings_save_result_t app_save_heat_model(const uint32_t millionths[HEAT_CONSTANTS])
{
    if (profiles_get_status()->active || control_get_status()->enabled)
        return SETTINGS_SAVE_FAILED;
    uint32_t previous[HEAT_CONSTANTS];
    memcpy(previous, settings_get_heat_model(), sizeof previous);
    if (!settings_set_heat_model(millionths))
        return SETTINGS_SAVE_FAILED;
    settings_save_result_t result = settings_save();
    if (result == SETTINGS_SAVE_FAILED)
        (void)settings_set_heat_model(previous);
    else
        tune_cancel(); /* A fit still running must not replace what was just set. */
    return result;
}

void app_restore_settings(const settings_data_t *snapshot)
{
    settings_restore(snapshot);
    g_app.display_units_f = snapshot->display_units_f;
}


void app_toggle_profile(uint32_t now_ms)
{
    if (profiles_get_status()->active)
        app_abort_profile();
    else
        app_start_profile(now_ms);
}

void app_start_profile(uint32_t now_ms)
{
    if (profiles_get_status()->active || supervisor_stop()->cause != STOP_NONE)
        return;
    int16_t start_c_x10 = g_app.temps.oven_avg_valid ?
                         g_app.temps.oven_avg_c_x10 : PROFILE_AMBIENT_C_X10;
    /* A profile replaces any manual hold. Reset the controller and deadline. */
    app_heat_off();
    control_set_enabled(0U);
    supervisor_end_run();
    app_clear_bake();
    g_app.tuning = 0U; /* An unfinished tune is dropped. */
    const profile_t *profile = profiles_get_profile();
    int16_t peak_target = profiles_get_highest_target_c_x10(profile);
    profiles_start(now_ms, start_c_x10);
    if (control_preheated(profiles_first_rise_c_s()))
        profiles_end_preheat(now_ms); /* With the elements already hot, the clock starts now. */
    app_run_trace_start(now_ms, start_c_x10, peak_target);
    supervisor_begin_profile(now_ms, profiles_get_status()->aim_c_x10,
                             profiles_get_total_duration_ms(profile), temps_setpoint_c_x10(peak_target));
    control_set_enabled(1U);
    serial_log_profile_start(now_ms, profiles_get_profile()->name);
    app_update_profile_display();
    g_app.control_enabled = control_get_status()->enabled;
    serial_log_mode_update(now_ms);
}

void app_toggle_profile_pause(uint32_t now_ms)
{
    if (!profiles_get_status()->active || supervisor_stop()->cause != STOP_NONE)
    {
        return;
    }

    bool was_paused = profiles_get_status()->paused;
    if (!was_paused && !profiles_can_pause(now_ms))
        return;
    profiles_toggle_pause(now_ms);
    supervisor_set_profile_paused(now_ms, profiles_get_status()->paused);
    app_update_profile_display();
    if (g_app.profile_paused != 0U)
    {
        app_heat_off();
        control_set_enabled(0U);
    }
    else
    {
        control_set_enabled(1U);
    }
    g_app.control_enabled = control_get_status()->enabled;
}

void app_abort_profile(void)
{
    if (!profiles_get_status()->active || supervisor_stop()->cause != STOP_NONE)
    {
        return;
    }

    app_heat_off();
    profiles_abort();
    uint32_t now = HAL_GetTick();
    app_run_trace_finish(now, 0U);
    supervisor_end_run();
    control_set_enabled(0U);
    app_update_profile_display();
    g_app.control_enabled = control_get_status()->enabled;
    serial_log_mode_update(now);
}

settings_save_result_t app_factory_reset(void)
{
    if (supervisor_stop()->cause != STOP_NONE)
        return SETTINGS_SAVE_FAILED;
    profiles_abort();
    supervisor_end_run();
    control_set_enabled(0U);
    app_clear_bake();
    tune_cancel();
    g_app.tuning = 0U;
    g_app.fan_forced_on = 0U;
    app_run_trace_clear();

    settings_set_defaults();
    settings_save_result_t settings_result = settings_save();

    storage_save_result_t profile_result = profiles_restore_defaults();
    profiles_select_default();

    sensors_filter_reset();

    g_app.display_units_f = settings_get()->display_units_f;
    serial_log_mode_update(HAL_GetTick());
    if (settings_result == SETTINGS_SAVE_FAILED || profile_result == STORAGE_SAVE_FAILED)
        return SETTINGS_SAVE_FAILED;
    return profile_result == STORAGE_SAVE_WRITTEN ? SETTINGS_SAVE_WRITTEN : settings_result;
}
