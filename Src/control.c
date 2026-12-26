#include "control.h"
#include "faults.h"
#include "heat_model.h"
#include "settings.h"
#include "temps.h"
#include "tune.h"
#include <string.h>

#define CONTROL_DEFAULT_TARGET_C_X10       750
#define CONTROL_DEFAULT_DEADBAND_C_X10      50
#define CONTROL_DEFAULT_COOL_MARGIN_C_X10  100
#define CONTROL_PLAN_CYCLES                  4U /* Plan once a second. */
/* The climb into the peak is planned as one only while both probes rise: one that is frozen, or only bounces, reads
 * as heat going missing, which that plan answers with more. A rise is a new high, this much over the last one, within
 * so many cycles: 2 s. A reading that bounces comes back to the same high, which is no rise. The highs are counted
 * afresh from the reading after a fall of CLIMB_FALL_C_X10, five times the 0.6 C bounce that kept the gate open when
 * a rise was counted from the low, and at the start of a run or a resume. Replayed on the climbs logged on the oven,
 * at one reading a second, no probe went 2 s without a new high. Otherwise the climb is planned as any rise, which
 * gives up height at the peak. The filtered reading goes on rising after a code freezes, so that is some seconds late
 * (simulated: 5 s at the median, 10.5 s at most). */
#define CLIMB_RISE_C_X10                     5
#define CLIMB_FALL_C_X10                    30
#define CLIMB_RISE_CYCLES                    8U
/* A profile's clock starts once the elements give this share of what its first rise needs. */
#define CONTROL_PREHEAT_SHARE              0.8f

static control_status_t g_control;
static uint8_t g_profile_fan;
static bool g_tuning;
static uint8_t g_fan_overshoot_latch;
static int16_t g_last_target_c_x10;
static int16_t g_hold_override_c_x10;
static bool g_hold_override_sensor; /* The override is AUTO TUNE's target: a sensor temperature as it stands. */

static uint32_t g_model_constants[HEAT_CONSTANTS]; /* As loaded into the model. */
static bool g_model_seeded;                        /* It has had one good reading to start from. */
static bool g_heat_applied, g_fan_applied;
static float g_power;
static int16_t g_planned_target_c_x10;
static uint8_t g_plan_in; /* Cycles until the next plan. */
static bool g_climb_planned; /* The last plan was one for the climb into the peak. */
static int16_t g_rise_from_c_x10[2]; /* Each probe's high at its last rise, or its reading since a fall. */
static uint8_t g_since_rise[2];      /* Cycles, no higher than CLIMB_RISE_CYCLES. */

static void control_load_model(void)
{
    const uint32_t *stored = settings_get_heat_model();

    if (memcmp(g_model_constants, stored, sizeof g_model_constants) == 0)
        return;
    memcpy(g_model_constants, stored, sizeof g_model_constants);
    union
    {
        float value[HEAT_CONSTANTS];
        heat_constants_t constants;
    } model;
    _Static_assert(sizeof model.value == sizeof model.constants, "heat constants are five floats");
    for (unsigned i = 0U; i < HEAT_CONSTANTS; ++i)
        model.value[i] = (float)stored[i] * 1e-6f;
    heat_model_configure(&model.constants);
}

/* No probe is rising until it has given a new high from where it is now. */
static void control_forget_rise(void)
{
    for (unsigned i = 0U; i < 2U; ++i)
    {
        g_rise_from_c_x10[i] = INT16_MAX;
        g_since_rise[i] = CLIMB_RISE_CYCLES;
    }
}

static void control_watch_rise(int16_t left_c_x10, int16_t right_c_x10)
{
    const int16_t side[2] = {left_c_x10, right_c_x10};

    for (unsigned i = 0U; i < 2U; ++i)
    {
        if (side[i] >= g_rise_from_c_x10[i] + CLIMB_RISE_C_X10)
        {
            g_rise_from_c_x10[i] = side[i];
            g_since_rise[i] = 0U;
            continue;
        }
        if (side[i] <= g_rise_from_c_x10[i] - CLIMB_FALL_C_X10)
            g_rise_from_c_x10[i] = side[i];
        if (g_since_rise[i] < CLIMB_RISE_CYCLES)
            ++g_since_rise[i];
    }
}

/* Ends this run's planning. The model itself keeps following the oven. */
static void control_heat_stopped(void)
{
    heat_model_run(false);
    heat_modulate_reset();
    g_plan_in = 0U;
    g_power = 0.0f;
}

/* Heat for this cycle of a run that may heat: a new plan when one is due, then the on/off answer. */
static void control_heat(bool allowed, const profile_status_t *profile, int16_t cj_c_x10)
{
    if (profile->active && profile->preheating)
    {
        g_power = 1.0f;
        g_plan_in = 1U; /* The first plan follows at once when the clock starts. */
    }
    /* A plan made for the climb is not held past it: its power would start a pulse after the peak. */
    else if (g_plan_in == 0U || (!profile->active && g_control.target_c_x10 != g_planned_target_c_x10) ||
             (g_climb_planned && profiles_coast_cap_c_x10() == 0))
    {
        int16_t targets[HEAT_PLAN_POINTS];
        bool rising = g_since_rise[0] < CLIMB_RISE_CYCLES && g_since_rise[1] < CLIMB_RISE_CYCLES;
        int16_t cap = profile->active && rising ? profiles_coast_cap_c_x10() : 0;

        /* Two powers only on a tuned oven, whose constants are not the built-in ones, and only while both probes rise,
         * as for the climb: see CLIMB_RISE_C_X10. */
        bool tuned = memcmp(g_model_constants, settings_default_heat_model(), sizeof g_model_constants) != 0;
        bool bend = profile->active && rising && tuned && profiles_flattens_ahead();

        for (unsigned i = 0U; i < HEAT_PLAN_POINTS; ++i)
        {
            uint32_t ahead_ms = (i + 1U) * HEAT_PLAN_STEP_MS;

            targets[i] = cap != 0 ? profiles_plan_ahead_c_x10(ahead_ms)
                : profile->active ? profiles_curve_ahead_c_x10(ahead_ms) : g_control.target_c_x10;
        }
        g_power = heat_model_plan((float)cj_c_x10 * 0.1f, targets, cap, bend);
        g_climb_planned = cap != 0;
        g_planned_target_c_x10 = g_control.target_c_x10;
        g_plan_in = CONTROL_PLAN_CYCLES;
    }
    --g_plan_in;

    g_control.heat_duty_percent = (uint8_t)(g_power * 100.0f + 0.5f);
    /* The fan wins: heat and fan are never on together. */
    if (allowed && g_control.fan_request == 0U)
        g_control.heat_request = heat_modulate(g_power) ? 1U : 0U;
    else
        heat_modulate_reset();
}

void control_init(void)
{
    const settings_data_t *settings = settings_get();

    g_control.enabled = 0U;
    g_hold_override_c_x10 = 0;
    g_hold_override_sensor = false;
    g_control.target_c_x10 = control_hold_target();
    g_control.deadband_c_x10 = settings->control_deadband_c_x10;
    g_control.cool_margin_c_x10 = settings->control_cool_margin_c_x10;
    g_control.control_temp_c_x10 = 0;
    g_control.heat_request = 0U;
    g_control.fan_request = 0U;
    g_control.heat_duty_percent = 0U;
    g_control.model_lost = 0U;
    g_profile_fan = 0U;
    g_tuning = false;
    g_fan_overshoot_latch = 0U;
    g_model_seeded = false;
    control_forget_rise();
    g_heat_applied = g_fan_applied = false;
    memset(g_model_constants, 0xff, sizeof g_model_constants);
    control_load_model();
    control_heat_stopped();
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
    g_tuning = false;
    if (g_control.enabled != 0U)
        control_forget_rise();
    /* A stop, pause or restart ends the run's planning, even between two control cycles. */
    if (g_control.enabled == 0U)
    {
        if (g_hold_override_c_x10)
        {
            g_hold_override_c_x10 = 0;
            g_hold_override_sensor = false;
            g_control.target_c_x10 = control_hold_target();
        }
        g_control.heat_request = 0U;
        g_control.fan_request = 0U;
        g_control.heat_duty_percent = 0U;
        g_control.model_lost = 0U;
        g_profile_fan = 0U;
        g_fan_overshoot_latch = 0U;
        control_heat_stopped();
    }
}

void control_start_hold(int16_t target_override_c_x10)
{
    g_hold_override_c_x10 = target_override_c_x10;
    g_hold_override_sensor = false;
    g_control.target_c_x10 = control_hold_target();
    control_set_enabled(1U);
}

void control_start_tune(void)
{
    control_start_hold(TUNE_TARGET_C_X10);
    g_hold_override_sensor = true;
    g_control.target_c_x10 = control_hold_target();
    g_tuning = true;
}

bool control_preheated(float rise_c_s)
{
    return heat_model_element_rise() >= CONTROL_PREHEAT_SHARE * rise_c_s;
}

/* What the hold was asked for, board temperature: a serial bake's own target, else the saved setpoint. */
static int16_t control_hold_asked(void)
{
    return g_hold_override_c_x10 ? g_hold_override_c_x10 : settings_get()->hold_target_c_x10;
}

int16_t control_hold_target(void)
{
    return g_hold_override_sensor ? g_hold_override_c_x10 : temps_setpoint_c_x10(control_hold_asked());
}

bool control_hold_limited(void)
{
    return !g_hold_override_sensor && temps_setpoint_limited(control_hold_asked());
}

int16_t control_hold_shown_c_x10(void)
{
    if (g_hold_override_sensor)
        return temps_board_c_x10(g_hold_override_c_x10);
    return control_hold_limited() ? temps_board_max_c_x10() : control_hold_asked();
}

void control_outputs_applied(bool heat_on, bool fan_on)
{
    g_heat_applied = heat_on;
    g_fan_applied = fan_on;
}

void control_update(int16_t left_c_x10,
                    int16_t right_c_x10,
                    int16_t cj_c_x10,
                    uint32_t fault_bits,
                    uint8_t fault_critical,
                    const profile_status_t *profile)
{
    const settings_data_t *settings = settings_get();
    uint8_t left_valid = ((fault_bits & FAULT_LEFT_SENSOR) == 0U) ? 1U : 0U;
    uint8_t right_valid = ((fault_bits & FAULT_RIGHT_SENSOR) == 0U) ? 1U : 0U;
    uint8_t readable = left_valid != 0U && right_valid != 0U && (fault_bits & FAULT_CJ_SENSOR) == 0U;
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
        g_profile_fan = 0U;
    }

    g_control.control_temp_c_x10 = control_temp;
    control_watch_rise(left_c_x10, right_c_x10);

    /* The model follows the oven on every cycle, run or no run, so that a warm restart begins from the right
     * state. It starts from the first good reading. */
    bool running = g_control.enabled != 0U && fault_critical == 0U && !profile->paused &&
                   (!profile->active || profile->heat_allowed);
    control_load_model();
    if (!g_model_seeded && readable != 0U)
    {
        heat_model_reset((float)control_temp * 0.1f);
        g_model_seeded = true;
    }
    if (!running)
        control_heat_stopped();
    if (g_model_seeded)
    {
        heat_model_run(running);
        heat_model_observe(g_heat_applied, g_fan_applied, (float)cj_c_x10 * 0.1f, readable != 0U,
                           (float)control_temp * 0.1f);
    }
    g_control.model_lost = running && heat_model_lost() ? 1U : 0U;

    if (g_tuning && running)
    {
        const int16_t side[2] = {left_c_x10, right_c_x10};
        bool heat, fan;

        tune_cycle(side, g_heat_applied, g_fan_applied, &heat, &fan);
        g_control.heat_request = heat && readable != 0U ? 1U : 0U;
        g_control.heat_duty_percent = g_control.heat_request ? 100U : 0U;
        g_control.fan_request = fan ? 1U : 0U;
        return;
    }

    if (left_valid == 0U && right_valid == 0U)
    {
        heat_modulate_reset();
        return;
    }

    if ((g_control.enabled == 0U) || (fault_critical != 0U) || profile->paused)
    {
        g_fan_overshoot_latch = 0U;
        return;
    }

    if (profile->active)
    {
        int16_t target = profile->current_target_c_x10;

        if (profile->rising || control_temp <= target)
            g_profile_fan = 0U;
        else if (control_temp > target + 30)
            g_profile_fan = 1U;

        g_control.fan_request = g_profile_fan;
        if (running && g_model_seeded)
            control_heat(readable != 0U, profile, cj_c_x10);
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

        if (control_temp <= fan_off_threshold_c_x10)
        {
            /* Coast zone and below: fan is never allowed here.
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

    if (running && g_model_seeded)
        control_heat(readable != 0U, profile, cj_c_x10);
}

const control_status_t *control_get_status(void)
{
    return &g_control;
}
