#include "control.h"
#include "faults.h"
#include "settings.h"

#define CONTROL_DEFAULT_TARGET_C_X10       750
#define CONTROL_DEFAULT_DEADBAND_C_X10      50
#define CONTROL_DEFAULT_COOL_MARGIN_C_X10  100
#define CONTROL_HEAT_RAMP_FULL_C_X10      200
#define CONTROL_HEAT_RAMP_MIN_DUTY_PCT     20
#define CONTROL_HEAT_HYSTERESIS_C_X10      10
/* The rise is measured over this long, so one ADC count of noise moves the prediction by less than the
 * hysteresis. A shorter history counts as at least the minimum span, so noise cannot look like a steep rise. */
#define CONTROL_RATE_WINDOW_MS           4000U
#define CONTROL_RATE_MIN_SPAN_MS         2000U
#define CONTROL_HISTORY_SAMPLES            20U /* More than the window holds at one sample per 250 ms. */

static control_status_t g_control;
static struct
{
    uint32_t ms;
    int16_t c_x10;
} g_history[CONTROL_HISTORY_SAMPLES];
static uint8_t g_history_next, g_history_count;
static uint8_t g_heat, g_profile_fan;
static uint8_t g_fan_overshoot_latch;
static int16_t g_last_target_c_x10;
static int16_t g_hold_override_c_x10;

/* The average HEAT_LEAD_MS from now if it keeps rising as it has. Falling counts as level, so the result is
 * never below the average. With no history it is the average. */
static int32_t control_predict(uint32_t now_ms, int16_t average_c_x10)
{
    int32_t predicted = average_c_x10;

    /* Compare with the newest sample a whole window old, or the oldest while the history is shorter. */
    for (uint8_t back = 1U; back <= g_history_count; ++back)
    {
        unsigned at = (g_history_next + CONTROL_HISTORY_SAMPLES - back) % CONTROL_HISTORY_SAMPLES;
        uint32_t span_ms = now_ms - g_history[at].ms;
        if (span_ms >= CONTROL_RATE_WINDOW_MS || back == g_history_count)
        {
            int32_t rise = average_c_x10 - g_history[at].c_x10;
            if (span_ms < CONTROL_RATE_MIN_SPAN_MS)
                span_ms = CONTROL_RATE_MIN_SPAN_MS;
            if (rise > 0)
                predicted += rise * (int32_t)HEAT_LEAD_MS / (int32_t)span_ms;
            break;
        }
    }

    g_history[g_history_next].ms = now_ms;
    g_history[g_history_next].c_x10 = average_c_x10;
    g_history_next = (uint8_t)((g_history_next + 1U) % CONTROL_HISTORY_SAMPLES);
    if (g_history_count < CONTROL_HISTORY_SAMPLES)
        ++g_history_count;
    return predicted;
}

/* Off when the prediction reaches the target. On again only more than the hysteresis below it; the
 * prediction is never below the average, so the average is then below that too. */
static uint8_t control_heat(uint8_t on, int32_t predicted_c_x10, int16_t target_c_x10)
{
    if (predicted_c_x10 >= target_c_x10)
        return 0U;
    if (predicted_c_x10 < target_c_x10 - CONTROL_HEAT_HYSTERESIS_C_X10)
        return 1U;
    return on;
}

void control_init(void)
{
    const settings_data_t *settings = settings_get();

    g_control.enabled = 0U;
    g_hold_override_c_x10 = 0;
    g_control.target_c_x10 = settings->hold_target_c_x10;
    g_control.deadband_c_x10 = settings->control_deadband_c_x10;
    g_control.cool_margin_c_x10 = settings->control_cool_margin_c_x10;
    g_control.control_temp_c_x10 = 0;
    g_control.heat_request = 0U;
    g_control.fan_request = 0U;
    g_control.heat_duty_percent = 0U;
    g_heat = g_profile_fan = 0U;
    g_history_count = 0U;
    g_fan_overshoot_latch = 0U;
    g_last_target_c_x10 = g_control.target_c_x10;

    if (g_control.target_c_x10 <= 0)
    {
        g_control.target_c_x10 = CONTROL_DEFAULT_TARGET_C_X10;
    }
    if (g_control.deadband_c_x10 <= 0)
    {
        g_control.deadband_c_x10 = CONTROL_DEFAULT_DEADBAND_C_X10;
    }
    if (g_control.cool_margin_c_x10 <= 0)
    {
        g_control.cool_margin_c_x10 = CONTROL_DEFAULT_COOL_MARGIN_C_X10;
    }
}

void control_set_enabled(uint8_t enabled)
{
    g_control.enabled = (enabled != 0U) ? 1U : 0U;
    /* Every run start, resume and stop begins without a rise rate. */
    g_history_count = 0U;
    g_heat = 0U;
    if (g_control.enabled == 0U)
    {
        if (g_hold_override_c_x10)
            g_control.target_c_x10 = settings_get()->hold_target_c_x10;
        g_hold_override_c_x10 = 0;
        g_control.heat_request = 0U;
        g_control.fan_request = 0U;
        g_control.heat_duty_percent = 0U;
        g_profile_fan = 0U;
        g_fan_overshoot_latch = 0U;
    }
}

void control_start_hold(int16_t target_override_c_x10)
{
    g_hold_override_c_x10 = target_override_c_x10;
    g_control.target_c_x10 = control_hold_target();
    control_set_enabled(1U);
}

int16_t control_hold_target(void)
{
    return g_hold_override_c_x10 ? g_hold_override_c_x10 : settings_get()->hold_target_c_x10;
}

void control_update(uint32_t now_ms,
                    int16_t left_c_x10,
                    int16_t right_c_x10,
                    uint32_t fault_bits,
                    uint8_t fault_critical,
                    const profile_status_t *profile)
{
    const settings_data_t *settings = settings_get();
    uint8_t left_valid = ((fault_bits & FAULT_LEFT_SENSOR) == 0U) ? 1U : 0U;
    uint8_t right_valid = ((fault_bits & FAULT_RIGHT_SENSOR) == 0U) ? 1U : 0U;
    uint8_t readable = left_valid != 0U && right_valid != 0U && (fault_bits & FAULT_CJ_SENSOR) == 0U;
    int16_t control_temp = 0;

    /* A rise measured across a bad reading would mean nothing. */
    if (readable == 0U)
        g_history_count = 0U;

    g_control.target_c_x10 = control_hold_target();
    g_control.deadband_c_x10 = settings->control_deadband_c_x10;
    g_control.cool_margin_c_x10 = settings->control_cool_margin_c_x10;

    if (g_control.target_c_x10 <= 0)
    {
        g_control.target_c_x10 = CONTROL_DEFAULT_TARGET_C_X10;
    }
    if (g_control.deadband_c_x10 <= 0)
    {
        g_control.deadband_c_x10 = CONTROL_DEFAULT_DEADBAND_C_X10;
    }
    if (g_control.cool_margin_c_x10 <= 0)
    {
        g_control.cool_margin_c_x10 = CONTROL_DEFAULT_COOL_MARGIN_C_X10;
    }
    if (profile->active)
        g_control.target_c_x10 = profile->aim_c_x10;
    else if (g_control.target_c_x10 != g_last_target_c_x10)
    {
        g_fan_overshoot_latch = 0U;
        g_last_target_c_x10 = g_control.target_c_x10;
    }

    g_control.heat_request = 0U;
    g_control.fan_request = 0U;
    g_control.heat_duty_percent = 0U;

    if (left_valid != 0U && right_valid != 0U)
    {
        /* Use the chamber average for profile tracking control.
         *
         * Earlier builds used the hotter probe as the control temperature. That
         * was conservative for overshoot detection, but it let the fan keep
         * pulsing while the displayed/profile chamber temperature had already
         * fallen into or below the heating deadband.
         */
        control_temp = (int16_t)((left_c_x10 + right_c_x10) / 2);
    }
    else if (left_valid != 0U)
    {
        control_temp = left_c_x10;
    }
    else if (right_valid != 0U)
    {
        control_temp = right_c_x10;
    }
    else
    {
        g_control.control_temp_c_x10 = 0;
        g_heat = g_profile_fan = 0U;
        return;
    }

    g_control.control_temp_c_x10 = control_temp;

    if ((g_control.enabled == 0U) || (fault_critical != 0U) || profile->paused)
    {
        g_fan_overshoot_latch = 0U;
        return;
    }

    /* Heat follows the prediction. The fan rules below use the plain average. */
    int32_t predicted = readable != 0U ? control_predict(now_ms, control_temp) : control_temp;

    if (profile->active)
    {
        int16_t target = profile->current_target_c_x10;
        g_heat = profile->heat_allowed ? control_heat(g_heat, predicted, profile->aim_c_x10) : 0U;

        if (profile->rising || control_temp <= target)
            g_profile_fan = 0U;
        else if (control_temp > target + 30)
            g_profile_fan = 1U;

        g_control.heat_request = g_heat;
        g_control.fan_request = g_profile_fan;
        g_control.heat_duty_percent = g_heat ? 100U : 0U;
        return;
    }

    {
        int16_t fan_on_threshold_c_x10 = (int16_t)(g_control.target_c_x10 + (2 * g_control.deadband_c_x10));
        int16_t fan_off_threshold_c_x10 = (int16_t)(g_control.target_c_x10 + g_control.deadband_c_x10);

        if (g_fan_overshoot_latch != 0U)
        {
            if (control_temp <= fan_off_threshold_c_x10)
            {
                g_fan_overshoot_latch = 0U;
            }
        }
        else if (control_temp >= fan_on_threshold_c_x10)
        {
            g_fan_overshoot_latch = 1U;
        }

        g_heat = control_heat(g_heat, predicted, g_control.target_c_x10);
        g_control.heat_request = g_heat;
        g_control.heat_duty_percent = g_heat ? 100U : 0U;

        if (control_temp <= fan_off_threshold_c_x10)
        {
            /* Coast zone and below: fan is never allowed here. Heat needs a prediction below the target,
             * so an average in the fan range never has both.
             */
            g_fan_overshoot_latch = 0U;
        }
        else if (g_fan_overshoot_latch != 0U)
        {
            /* Overshoot control only: fan starts at target + 2x deadband and
             * remains requested only until it falls to target + 1x deadband.
             */
            g_control.fan_request = 1U;
        }
    }
}

const control_status_t *control_get_status(void)
{
    return &g_control;
}
