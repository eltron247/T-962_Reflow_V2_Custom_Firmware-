#include "app.h"
#include "board.h"
#include "control.h"
#include "faults.h"
#include "profiles.h"
#include "sensors.h"
#include "settings.h"
#include "temps.h"
#include "supervisor.h"
#include "serial_log.h"
#include "storage.h"
#include "ui.h"
#include <string.h>

#define APP_TEMP_UPDATE_MS 250U
#define APP_HEAT_PWM_WINDOW_MS 2000U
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
static uint32_t g_run_trace_last_sample_ms;
static uint32_t g_run_trace_sample_interval_ms;
static uint8_t g_run_trace_cross_valid;
static uint32_t g_run_trace_cross_last_ms;
static int16_t g_run_trace_cross_last_temp_c_x10;


static void app_run_trace_clear(void)
{
    memset(&g_run_trace, 0, sizeof(g_run_trace));
    g_run_trace_active = 0U;
    g_run_trace_start_ms = 0U;
    g_run_trace_last_sample_ms = 0U;
    g_run_trace_sample_interval_ms = 1000U;
    g_run_trace_cross_valid = 0U;
    g_run_trace_cross_last_ms = 0U;
    g_run_trace_cross_last_temp_c_x10 = 0;
}

static void app_run_trace_decimate(void)
{
    uint16_t src;
    uint16_t dst = 0U;

    for (src = 0U; src < g_run_trace.sample_count; src = (uint16_t)(src + 2U))
    {
        g_run_trace.elapsed_s[dst] = g_run_trace.elapsed_s[src];
        g_run_trace.temp_c_x10[dst] = g_run_trace.temp_c_x10[src];
        dst++;
    }

    g_run_trace.sample_count = dst;
    g_run_trace_sample_interval_ms *= 2U;
}

static void app_run_trace_add_sample(uint32_t now_ms, int16_t temp_c_x10)
{
    uint32_t elapsed_ms;
    uint16_t elapsed_s;

    if (g_run_trace_active == 0U)
    {
        return;
    }

    if ((g_run_trace.sample_count != 0U) &&
        ((now_ms - g_run_trace_last_sample_ms) < g_run_trace_sample_interval_ms))
    {
        return;
    }

    if (g_run_trace.sample_count >= APP_RUN_TRACE_MAX_SAMPLES)
    {
        app_run_trace_decimate();
    }

    elapsed_ms = now_ms - g_run_trace_start_ms;
    elapsed_s = (elapsed_ms > 65535000UL) ? 65535U : (uint16_t)(elapsed_ms / 1000U);

    g_run_trace.elapsed_s[g_run_trace.sample_count] = elapsed_s;
    g_run_trace.temp_c_x10[g_run_trace.sample_count] = temp_c_x10;
    g_run_trace.sample_count++;
    g_run_trace.total_elapsed_ms = elapsed_ms;
    g_run_trace_last_sample_ms = now_ms;
}

static void app_run_trace_update_target_hits(uint32_t now_ms, const profile_status_t *profile, int16_t temp_c_x10)
{
    const profile_t *selected_profile;
    uint8_t step;
    int16_t target_c_x10;
    int16_t previous_target_c_x10;
    uint8_t rising_step;
    uint8_t hit_now = 0U;
    uint32_t hit_elapsed_ms;

    if ((g_run_trace_active == 0U) || (profile == 0) || (profile->active == 0U))
    {
        g_run_trace_cross_valid = 0U;
        return;
    }

    step = profile->current_step;
    if ((step >= PROFILE_MAX_STEPS) || (step >= profile->step_count))
    {
        return;
    }

    if (g_run_trace.target_hit_valid[step] != 0U)
    {
        g_run_trace_cross_last_ms = now_ms;
        g_run_trace_cross_last_temp_c_x10 = temp_c_x10;
        g_run_trace_cross_valid = 1U;
        return;
    }

    selected_profile = profiles_get_profile();
    target_c_x10 = profile->current_target_c_x10;
    if (step == 0U)
    {
        previous_target_c_x10 = (g_run_trace.sample_count != 0U) ? g_run_trace.temp_c_x10[0] : temp_c_x10;
    }
    else
    {
        previous_target_c_x10 = selected_profile->steps[step - 1U].target_c_x10;
    }

    rising_step = (target_c_x10 >= previous_target_c_x10) ? 1U : 0U;
    hit_elapsed_ms = now_ms - g_run_trace_start_ms;

    if (g_run_trace_cross_valid != 0U)
    {
        int16_t last_temp = g_run_trace_cross_last_temp_c_x10;
        int16_t curr_temp = temp_c_x10;

        if (rising_step != 0U)
        {
            hit_now = ((last_temp < target_c_x10) && (curr_temp >= target_c_x10)) ? 1U : 0U;
        }
        else
        {
            hit_now = ((last_temp > target_c_x10) && (curr_temp <= target_c_x10)) ? 1U : 0U;
        }

        if ((hit_now != 0U) && (curr_temp != last_temp))
        {
            int32_t dt_ms = (int32_t)(now_ms - g_run_trace_cross_last_ms);
            int32_t num = ((int32_t)target_c_x10 - (int32_t)last_temp) * dt_ms;
            int32_t den = (int32_t)curr_temp - (int32_t)last_temp;
            int32_t offset_ms = num / den;

            if (offset_ms < 0)
            {
                offset_ms = 0;
            }
            if (offset_ms > dt_ms)
            {
                offset_ms = dt_ms;
            }
            hit_elapsed_ms = (g_run_trace_cross_last_ms - g_run_trace_start_ms) + (uint32_t)offset_ms;
        }
    }
    else
    {
        if (rising_step != 0U)
        {
            hit_now = (temp_c_x10 >= target_c_x10) ? 1U : 0U;
        }
        else
        {
            hit_now = (temp_c_x10 <= target_c_x10) ? 1U : 0U;
        }
    }

    if (hit_now != 0U)
    {
        g_run_trace.target_hit_valid[step] = 1U;
        g_run_trace.target_hit_elapsed_ms[step] = hit_elapsed_ms;
        g_run_trace.target_hit_c_x10[step] = target_c_x10;
    }

    g_run_trace_cross_last_ms = now_ms;
    g_run_trace_cross_last_temp_c_x10 = temp_c_x10;
    g_run_trace_cross_valid = 1U;
}

static void app_run_trace_start(uint32_t now_ms, int16_t temp_c_x10)
{
    uint32_t nominal_ms = profiles_get_total_duration_ms(profiles_get_profile());

    app_run_trace_clear();
    g_run_trace.valid = 1U;
    g_run_trace.completed = 0U;
    g_run_trace.nominal_duration_ms = nominal_ms;
    g_run_trace.total_elapsed_ms = 0U;
    g_run_trace_active = 1U;
    g_run_trace_start_ms = now_ms;

    if (nominal_ms > 0U)
    {
        g_run_trace_sample_interval_ms = nominal_ms / (APP_RUN_TRACE_MAX_SAMPLES - 32U);
        if (g_run_trace_sample_interval_ms < 1000U)
        {
            g_run_trace_sample_interval_ms = 1000U;
        }
    }
    else
    {
        g_run_trace_sample_interval_ms = 1000U;
    }

    g_run_trace_cross_valid = 1U;
    g_run_trace_cross_last_ms = now_ms;
    g_run_trace_cross_last_temp_c_x10 = temp_c_x10;
    g_run_trace_last_sample_ms = now_ms - g_run_trace_sample_interval_ms;
    app_run_trace_add_sample(now_ms, temp_c_x10);
}

static void app_run_trace_finish(uint32_t now_ms, int16_t temp_c_x10, uint8_t completed)
{
    if (g_run_trace_active != 0U)
    {
        g_run_trace_last_sample_ms = now_ms - g_run_trace_sample_interval_ms;
        app_run_trace_add_sample(now_ms, temp_c_x10);
        g_run_trace.total_elapsed_ms = now_ms - g_run_trace_start_ms;
        g_run_trace.completed = completed;

        /* If the profile completed by time rather than by the oven crossing the
         * final cooldown target, still record the final profile setpoint so the
         * post-run graph annotates all configured profile steps. This prevents
         * the previous step from being treated as the final marker.
         */
        if (completed != 0U)
        {
            const profile_t *profile = profiles_get_profile();
            if ((profile != 0) &&
                (profile->step_count >= 1U) &&
                (profile->step_count <= PROFILE_MAX_STEPS))
            {
                uint8_t final_step = (uint8_t)(profile->step_count - 1U);
                if (g_run_trace.target_hit_valid[final_step] == 0U)
                {
                    g_run_trace.target_hit_valid[final_step] = 1U;
                    g_run_trace.target_hit_elapsed_ms[final_step] = g_run_trace.total_elapsed_ms;
                    g_run_trace.target_hit_c_x10[final_step] = profile->steps[final_step].target_c_x10;
                }
            }
        }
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

    if (g_app.fault_critical != 0U)
    {
        heat_on = 0U;
        fan_on = 1U;
    }
    else if (g_app.fan_forced_on != 0U)
    {
        heat_on = 0U;
        fan_on = 1U;
    }
    else
    {
        if (control->heat_request != 0U)
        {
            if (control->heat_duty_percent >= 100U)
            {
                heat_on = 1U;
            }
            else if (control->heat_duty_percent > 0U)
            {
                uint32_t window_pos_ms = now_ms % APP_HEAT_PWM_WINDOW_MS;
                uint32_t on_time_ms = ((uint32_t)control->heat_duty_percent * APP_HEAT_PWM_WINDOW_MS) / 100U;

                if (on_time_ms == 0U)
                {
                    on_time_ms = 1U;
                }
                if (window_pos_ms < on_time_ms)
                {
                    heat_on = 1U;
                }
            }
        }
        fan_on = control->fan_request;

        if (fan_on != 0U)
        {
            int16_t fan_forbidden_ceiling_c_x10 = (int16_t)(control->target_c_x10 + control->deadband_c_x10);

            if (control->control_temp_c_x10 <= fan_forbidden_ceiling_c_x10)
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
                    }
                }
            }
        }
    }

    cycle->heat_request = heat_on;
    cycle->fan_request = fan_on;
    g_app.heat_output_on = supervisor_step(now_ms, cycle);
    g_app.fault_bits = faults_display_bits(cycle, supervisor_stop()->cause);
    g_app.fault_critical = supervisor_stop()->cause != STOP_NONE;
    if (g_app.fault_critical)
    {
        profiles_abort();
        control_set_target_override(0U, 0);
        control_set_enabled(0U);
        app_run_trace_finish(now_ms, g_app.temps.oven_avg_c_x10, 0U);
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
    g_app.fault_bits = faults_display_bits(&cycle, supervisor_stop()->cause);
    g_app.fault_critical = supervisor_stop()->cause != STOP_NONE;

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

    {
        uint32_t now_ms = HAL_GetTick();
        int16_t profile_current_c_x10 = g_app.temps.oven_avg_valid != 0U
            ? g_app.temps.oven_avg_c_x10
            : (int16_t)((g_app.temps.left_c_x10 + g_app.temps.right_c_x10) / 2);
        const profile_status_t *profile = profiles_get_status();

        was_active = profile->active;
        if (was_active != 0U)
        {
            app_run_trace_update_target_hits(now_ms, profile, profile_current_c_x10);
            app_run_trace_add_sample(now_ms, profile_current_c_x10);
        }

        profiles_update(now_ms, g_app.fault_critical, profile_current_c_x10);
        profile = profiles_get_status();
        control_set_target_override(profile->active, profile->current_target_c_x10);

        if ((was_active != 0U) && (profile->active == 0U))
            control_set_enabled(0U);
    }

    control_update(g_app.temps.left_c_x10,
                   g_app.temps.right_c_x10,
                   g_app.fault_bits,
                   g_app.fault_critical);
    {
        const control_status_t *control = control_get_status();
        cycle.profile = profiles_get_status()->active;
        cycle.heating = cycle.profile || control->enabled;
        cycle.control_complete = true;
        cycle.target = control->target_c_x10;
        g_app.control_enabled = control->enabled;
        g_app.control_heat_request = control->heat_request;
        g_app.control_fan_request = control->fan_request;
        if (g_app.display_units_f != 0U)
        {
            g_app.control_target_display_x10 = temps_c_to_f_x10(control->target_c_x10);
            g_app.control_temp_display_x10 = temps_c_to_f_x10(control->control_temp_c_x10);
            g_app.control_deadband_display_x10 = temps_c_to_f_x10(control->deadband_c_x10) - temps_c_to_f_x10(0);
            g_app.control_cool_margin_display_x10 = temps_c_to_f_x10(control->cool_margin_c_x10) - temps_c_to_f_x10(0);
            g_app.profile_fan_duty_percent = settings_get()->profile_fan_duty_percent;
            g_app.case_fan_cj_setpoint_display_x10 = temps_c_to_f_x10(settings_get()->case_fan_cj_setpoint_c_x10);
        }
        else
        {
            g_app.control_target_display_x10 = control->target_c_x10;
            g_app.control_temp_display_x10 = control->control_temp_c_x10;
            g_app.control_deadband_display_x10 = control->deadband_c_x10;
            g_app.control_cool_margin_display_x10 = control->cool_margin_c_x10;
            g_app.profile_fan_duty_percent = settings_get()->profile_fan_duty_percent;
            g_app.case_fan_cj_setpoint_display_x10 = settings_get()->case_fan_cj_setpoint_c_x10;
        }
    }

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
        if (g_app.display_units_f != 0U)
        {
            g_app.profile_target_display_x10 = temps_c_to_f_x10(profile->current_target_c_x10);
            g_app.profile_current_display_x10 = temps_c_to_f_x10(profile_current_c_x10);
        }
        else
        {
            g_app.profile_target_display_x10 = profile->current_target_c_x10;
            g_app.profile_current_display_x10 = profile_current_c_x10;
        }
    }

    if (g_app.display_units_f != 0U)
    {
        g_app.temps.left_display_x10 = temps_c_to_f_x10(g_app.temps.left_c_x10);
        g_app.temps.right_display_x10 = temps_c_to_f_x10(g_app.temps.right_c_x10);
        g_app.temps.cj_display_x10 = temps_c_to_f_x10(g_app.temps.cj_c_x10);
        g_app.temps.oven_avg_display_x10 = temps_c_to_f_x10(g_app.temps.oven_avg_c_x10);
    }
    else
    {
        g_app.temps.left_display_x10 = g_app.temps.left_c_x10;
        g_app.temps.right_display_x10 = g_app.temps.right_c_x10;
        g_app.temps.cj_display_x10 = g_app.temps.cj_c_x10;
        g_app.temps.oven_avg_display_x10 = g_app.temps.oven_avg_c_x10;
    }

    uint32_t now_ms = HAL_GetTick();
    app_apply_outputs(now_ms, &cycle);
    serial_log_mode_update(now_ms);
    if (was_active && !g_app.profile_active && !g_app.fault_critical)
        app_run_trace_finish(now_ms, g_app.temps.oven_avg_c_x10, g_app.profile_completed);
}

void app_init(void)
{
    const settings_data_t *settings;

    memset(&g_app, 0, sizeof(g_app));
    app_run_trace_clear();
    board_all_outputs_off();
    settings_init();
    profiles_init();
    control_init();
    sensors_analog_pins_init();
    sensors_filter_reset();
    g_last_temp_update_ms = HAL_GetTick();
    serial_log_init(g_last_temp_update_ms);
    bool factory_reset = supervisor_init(g_last_temp_update_ms);
    settings_save_result_t reset_result = factory_reset ? app_factory_reset() : SETTINGS_SAVE_UNCHANGED;
    settings = settings_get();
    g_app.display_units_f = settings->display_units_f;
    app_update_temperature_snapshot();
    ui_init(factory_reset, reset_result);
}

void app_task(uint32_t now_ms)
{
    if ((now_ms - g_last_temp_update_ms) >= APP_TEMP_UPDATE_MS)
    {
        g_last_temp_update_ms = now_ms;
        app_update_temperature_snapshot();
    }

    ui_task(now_ms);

    uint32_t now = HAL_GetTick();
    /* Leave time for the EEPROM read and main's next 10 ms poll. */
    serial_log_task(now, now - g_last_temp_update_ms < APP_TEMP_UPDATE_MS - STORAGE_DUMP_BUDGET_MS - 10U);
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
    if (!profiles_get_status()->active && supervisor_stop()->cause == STOP_NONE)
    {
        control_toggle_enabled();
        g_app.control_enabled = control_get_status()->enabled;
        if (g_app.control_enabled)
            supervisor_begin_run(now_ms, settings_get()->hold_target_c_x10);
        else
            app_heat_off();
        serial_log_mode_update(now_ms);
    }
}

void app_adjust_hold_target_c_x10(int16_t delta_c_x10)
{
    const settings_data_t *settings = settings_get();
    int16_t value = (int16_t)(settings->hold_target_c_x10 + delta_c_x10);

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


void app_toggle_profile(uint32_t now_ms)
{
    if (supervisor_stop()->cause != STOP_NONE)
        return;
    if (profiles_get_status()->active)
    {
        app_heat_off();
        profiles_abort();
        app_run_trace_finish(now_ms, g_app.temps.oven_avg_c_x10, 0U);
        control_set_target_override(0U, 0);
        control_set_enabled(0U);
    }
    else
    {
        profiles_start(now_ms);
        app_run_trace_start(now_ms, g_app.temps.oven_avg_c_x10);
        {
            const profile_status_t *profile = profiles_get_status();
            control_set_target_override(profile->active, profile->current_target_c_x10);
            supervisor_begin_run(now_ms, profile->current_target_c_x10);
        }
        control_set_enabled(1U);
        serial_log_profile_start(now_ms, profiles_get_profile()->name);
    }
    g_app.profile_active = profiles_get_status()->active;
    g_app.profile_paused = profiles_get_status()->paused;
    g_app.control_enabled = control_get_status()->enabled;
    serial_log_mode_update(now_ms);
}

void app_toggle_profile_pause(uint32_t now_ms)
{
    if (!profiles_get_status()->active || supervisor_stop()->cause != STOP_NONE)
    {
        return;
    }

    profiles_toggle_pause(now_ms);
    g_app.profile_paused = profiles_get_status()->paused;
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
    app_run_trace_finish(now, g_app.temps.oven_avg_c_x10, 0U);
    control_set_target_override(0U, 0);
    control_set_enabled(0U);
    g_app.profile_active = profiles_get_status()->active;
    g_app.profile_paused = profiles_get_status()->paused;
    g_app.control_enabled = control_get_status()->enabled;
    serial_log_mode_update(now);
}

settings_save_result_t app_factory_reset(void)
{
    if (supervisor_stop()->cause != STOP_NONE)
        return SETTINGS_SAVE_FAILED;
    profiles_abort();
    control_set_target_override(0U, 0);
    control_set_enabled(0U);
    g_app.fan_forced_on = 0U;

    settings_set_defaults();
    settings_save_result_t result = settings_save();

    profiles_restore_defaults();
    profiles_select_saved();

    sensors_filter_reset();

    g_app.display_units_f = settings_get()->display_units_f;
    serial_log_mode_update(HAL_GetTick());
    return result;
}
