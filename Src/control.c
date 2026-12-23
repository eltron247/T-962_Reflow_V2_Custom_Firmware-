#include "control.h"
#include "faults.h"
#include "settings.h"

#define CONTROL_DEFAULT_TARGET_C_X10       750
#define CONTROL_DEFAULT_DEADBAND_C_X10      50
#define CONTROL_DEFAULT_COOL_MARGIN_C_X10  100
#define CONTROL_HEAT_RAMP_FULL_C_X10      200
#define CONTROL_HEAT_RAMP_MIN_DUTY_PCT     20

static control_status_t g_control;
static uint8_t g_profile_heat, g_profile_fan;
static uint8_t g_fan_overshoot_latch;
static int16_t g_last_target_c_x10;
static int16_t g_hold_override_c_x10;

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
    g_profile_heat = g_profile_fan = 0U;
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
    if (g_control.enabled == 0U)
    {
        if (g_hold_override_c_x10)
            g_control.target_c_x10 = settings_get()->hold_target_c_x10;
        g_hold_override_c_x10 = 0;
        g_control.heat_request = 0U;
        g_control.fan_request = 0U;
        g_control.heat_duty_percent = 0U;
        g_profile_heat = g_profile_fan = 0U;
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

void control_update(int16_t left_c_x10,
                    int16_t right_c_x10,
                    uint32_t fault_bits,
                    uint8_t fault_critical,
                    const profile_status_t *profile)
{
    const settings_data_t *settings = settings_get();
    uint8_t left_valid = ((fault_bits & FAULT_LEFT_SENSOR) == 0U) ? 1U : 0U;
    uint8_t right_valid = ((fault_bits & FAULT_RIGHT_SENSOR) == 0U) ? 1U : 0U;
    int16_t control_temp = 0;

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
        g_profile_heat = g_profile_fan = 0U;
        return;
    }

    g_control.control_temp_c_x10 = control_temp;

    if ((g_control.enabled == 0U) || (fault_critical != 0U) || profile->paused)
    {
        g_fan_overshoot_latch = 0U;
        return;
    }

    if (profile->active)
    {
        int16_t aim = profile->aim_c_x10;
        int16_t target = profile->current_target_c_x10;
        if (!profile->heat_allowed || control_temp >= aim)
            g_profile_heat = 0U;
        else if (control_temp < aim - 10)
            g_profile_heat = 1U;

        if (profile->rising || control_temp <= target)
            g_profile_fan = 0U;
        else if (control_temp > target + 30)
            g_profile_fan = 1U;

        g_control.heat_request = g_profile_heat;
        g_control.fan_request = g_profile_fan;
        g_control.heat_duty_percent = g_profile_heat ? 100U : 0U;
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

        if (control_temp < g_control.target_c_x10)
        {
            /* Manual hold requests heat whenever it is below the target. */
            g_control.heat_request = 1U;
            g_control.fan_request = 0U;
            g_control.heat_duty_percent = 100U;
            g_fan_overshoot_latch = 0U;
        }
        else if (control_temp <= fan_off_threshold_c_x10)
        {
            /* Heating deadband / coast zone: target through target + deadband.
             * Fan is never allowed here.
             */
            g_control.heat_request = 0U;
            g_control.fan_request = 0U;
            g_control.heat_duty_percent = 0U;
            g_fan_overshoot_latch = 0U;
        }
        else if (g_fan_overshoot_latch != 0U)
        {
            /* Overshoot control only: fan starts at target + 2x deadband and
             * remains requested only until it falls to target + 1x deadband.
             */
            g_control.heat_request = 0U;
            g_control.fan_request = 1U;
            g_control.heat_duty_percent = 0U;
        }
        else
        {
            g_control.heat_request = 0U;
            g_control.fan_request = 0U;
            g_control.heat_duty_percent = 0U;
        }
    }
}

const control_status_t *control_get_status(void)
{
    return &g_control;
}
