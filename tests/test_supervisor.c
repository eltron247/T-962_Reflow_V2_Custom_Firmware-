#include "app.h"
#include "main.h"
#include "profiles.h"
#include "settings.h"
#include "storage.h"
#include "supervisor.h"
#include "test.h"

static bool heat(void) { return (GPIOC->ODR & HEAT_CTRL_Pin) != 0; }
static bool fan(void) { return (GPIOC->ODR & FAN_CTRL_Pin) != 0; }

static uint16_t probe(int temp)
{
    return (uint16_t)(((temp - 250) * 1000 / 1814 * 4095 + 3299) / 3300);
}

static void readings(int left, int right)
{
    host_adc[0] = probe(left);
    host_adc[2] = probe(right);
    host_adc[6] = 1992;
}

static void step(uint32_t ms)
{
    host_tick += ms;
    app_task(host_tick);
    CHECK(!heat() || !fan());
}

static void cycles(unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        step(250);
}

static void button(uint16_t pin, bool down)
{
    if (down)
        GPIOB->IDR &= ~pin;
    else
        GPIOB->IDR |= pin;
    step(10);
    step(20);
}

static void ok(bool down)
{
    button(OK_START_Pin, down);
}

static void tap(uint16_t pin)
{
    button(pin, true);
    button(pin, false);
}

static void start(bool profile)
{
    if (profile)
        app_toggle_profile(host_tick);
    else {
        app_adjust_hold_target_c_x10(450);
        app_toggle_heat_force(host_tick);
    }
}

static const struct {
    const char *name;
    stop_cause_t cause;
    stop_side_t side;
    int initial, left, right;
    unsigned count;
} stops[] = {
    {"over-temperature", STOP_OVERTEMP, SIDE_RIGHT, 2750, 2750, 2850, 40},
    {"above setpoint", STOP_ABOVE_TARGET, SIDE_LEFT, 250, 1580, 1580, 48},
    {"no rise", STOP_NO_RISE, SIDE_BOTH, 250, 250, 250, 241},
    {"stuck heater", STOP_STUCK, SIDE_LEFT, 1350, 1580, 1350, 48},
    {"disagreement", STOP_DISAGREE, SIDE_BOTH, 250, 250, 800, 48},
    {"ADC failure", STOP_PROBE, SIDE_RIGHT, 250, 250, 250, 3},
    {"ADC out of range", STOP_PROBE, SIDE_RIGHT, 250, 250, 250, 3},
    {"CJ conversion", STOP_CJ, SIDE_CJ, 250, 250, 250, 3},
    {"CJ voltage", STOP_CJ, SIDE_CJ, 250, 250, 250, 3},
    {"CJ over-temperature", STOP_CJ, SIDE_CJ, 250, 250, 250, 3},
    {"time limit", STOP_TIME, SIDE_BOTH, 1350, 1350, 1350, 0},
};

static unsigned stop_index;
static bool profile_mode;

static void stop_case(void)
{
    const typeof(stops[0]) *spec = &stops[stop_index];
    readings(spec->initial, spec->initial);
    app_init();
    start(profile_mode);
    if (spec->cause == STOP_TIME && profile_mode)
        app_toggle_profile_pause(host_tick);
    if (spec->cause == STOP_STUCK)
        cycles(181);

    readings(spec->left, spec->right);
    switch (stop_index) {
    case 5: host_adc_fail[2] = 1; break;
    case 6: host_adc[2] = 4095; break;
    case 7: host_adc_fail[6] = 1; break;
    case 8: host_adc[6] = 40; break;
    case 9: host_adc[6] = 450; break;
    default: break;
    }
    unsigned count = spec->count ? spec->count : profile_mode ? 7200 : 14400;
    if (spec->cause == STOP_PROBE) {
        uint16_t before = app_get_status()->temps.right_filtered_raw;
        cycles(2);
        CHECK(supervisor_stop()->cause == STOP_NONE);
        CHECK(!heat());
        CHECK(app_get_status()->temps.right_filtered_raw == before);
        count -= 2;
    }
    if (spec->cause == STOP_CJ) {
        cycles(1);
        CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
        cycles(1);
        CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
        count -= 2;
    }
    cycles(count);
    CHECK(supervisor_stop()->cause == spec->cause);
    CHECK(supervisor_stop()->side == spec->side);
    CHECK(!heat() && fan());
    CHECK(!profiles_get_status()->active && !app_get_status()->control_enabled);
    if (spec->cause == STOP_ABOVE_TARGET || spec->cause == STOP_DISAGREE) {
        tap(OK_START_Pin);
        CHECK(supervisor_stop()->cause == spec->cause);
    }
}

static void profile_start_guard(void)
{
    readings(250, 250);
    app_init();
    tap(OK_START_Pin); /* Open the built-in menu. */
    tap(OK_START_Pin); /* Select the profile. */
    tap(OK_START_Pin);
    cycles(1);
    CHECK(!profiles_get_status()->active && !app_get_status()->control_enabled && !heat());

    step(400); /* A deliberate start soon after selecting must work. */
    tap(OK_START_Pin);
    cycles(1);
    CHECK(profiles_get_status()->active && heat());
}

static void hold_start_guard(void)
{
    readings(250, 250);
    app_init();
    tap(UP_Pin);
    tap(OK_START_Pin); /* Open Manual. */
    tap(DOWN_Pin); /* Highlight START HOLD. */
    tap(OK_START_Pin);
    cycles(1);
    CHECK(!app_get_status()->control_enabled && !heat());

    step(1000);
    tap(OK_START_Pin);
    cycles(1);
    CHECK(app_get_status()->control_enabled && heat());
    tap(OK_START_Pin); /* STOP HOLD is available inside the guard interval. */
    CHECK(!app_get_status()->control_enabled && !heat());
}

static void service_manual_start_guard(void)
{
    readings(250, 250);
    app_init();
    button(UP_Pin | DOWN_Pin, true);
    step(1200);
    button(UP_Pin | DOWN_Pin, false);
    tap(DOWN_Pin); /* CAL */
    tap(DOWN_Pin); /* MANUAL */
    tap(OK_START_Pin); /* Open MANUAL. */
    tap(OK_START_Pin);
    cycles(1);
    CHECK(!app_get_status()->control_enabled && !heat());

    step(1000);
    tap(OK_START_Pin);
    cycles(1);
    CHECK(app_get_status()->control_enabled && heat());

    ok(true); /* Stop on the debounced press, within the guard interval. */
    CHECK(!app_get_status()->control_enabled && !heat());
    ok(false);
}

static void profile_buttons(void)
{
    readings(250, 250);
    app_init();
    tap(OK_START_Pin);
    tap(OK_START_Pin);
    step(1000);
    tap(OK_START_Pin);
    cycles(1);
    CHECK(profiles_get_status()->active && heat());

    tap(OK_START_Pin);
    CHECK(profiles_get_status()->paused && !heat());
    cycles(2);
    tap(OK_START_Pin);
    cycles(3);
    CHECK(profiles_get_status()->paused && !heat());
    tap(OK_START_Pin); /* Over a second after PAUSE, but not after the last press. */
    cycles(3);
    CHECK(profiles_get_status()->paused && !heat());
    button(OK_START_Pin, true); /* The wait counts from letting go, however long OK is held. */
    cycles(6);
    button(OK_START_Pin, false);
    tap(OK_START_Pin);
    cycles(1);
    CHECK(profiles_get_status()->paused && !heat());
    cycles(5);
    tap(OK_START_Pin);
    cycles(1);
    CHECK(profiles_get_status()->active && !profiles_get_status()->paused && heat());

    tap(DOWN_Pin);
    tap(OK_START_Pin);
    CHECK(!profiles_get_status()->active && !heat());
    step(1000);
    CHECK(!app_get_status()->control_enabled && !heat());
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    cycles(1);
    CHECK(profiles_get_status()->active && heat());

    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(OK_START_Pin);
    cycles(3);
    CHECK(!profiles_get_status()->active && !app_get_status()->control_enabled && !heat());
}

static void hold_double_stop(void)
{
    readings(250, 250);
    app_init();
    start(false);
    cycles(1);
    CHECK(app_get_status()->control_enabled && heat());
    tap(OK_START_Pin);
    CHECK(!app_get_status()->control_enabled && !heat());
    tap(OK_START_Pin);
    cycles(3);
    CHECK(!app_get_status()->control_enabled && !heat());
}

static void cj_noise(void)
{
    readings(250, 250);
    app_init();
    start(false);
    cycles(1);
    CHECK(heat());
    host_adc_fail[6] = 1;
    cycles(1);
    CHECK(!heat() && supervisor_stop()->cause == STOP_NONE);
    host_adc_fail[6] = 0;
    cycles(1);
    CHECK(heat());
    host_adc_fail[6] = 1;
    cycles(2);
    CHECK(!heat() && supervisor_stop()->cause == STOP_NONE);
    cycles(1);
    CHECK(supervisor_stop()->cause == STOP_CJ);
}

static void stuck_after_hot_cj(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .cj_hot = true};
    supervisor_init(0);
    for (uint32_t now = 250; now <= 45000; now += 250)
        CHECK(!supervisor_step(now, &c));
    CHECK(supervisor_stop()->cause == STOP_CJ && !supervisor_acknowledge());
    c.uncalibrated[0] = 200;
    CHECK(!supervisor_step(45250, &c));
    CHECK(supervisor_stop()->cause == STOP_STUCK);
}

static void hot_cj_through_sensing(void)
{
    readings(250, 250);
    host_adc[6] = 450;
    app_init();
    cycles(181);
    CHECK(supervisor_stop()->cause == STOP_CJ && !heat() && fan());
    host_adc[0] = probe(600);
    cycles(40);
    CHECK(supervisor_stop()->cause == STOP_STUCK && supervisor_stop()->side == SIDE_LEFT);
}

static void cj_outlier(void)
{
    readings(1000, 1000);
    app_init();
    cycles(8);
    int before = app_get_status()->temps.left_c_x10;
    static const uint16_t bad[] = {40, 4090};
    for (unsigned i = 0; i < 2; ++i) {
        host_adc[6] = bad[i];
        cycles(1);
        CHECK(app_get_status()->temps.left_c_x10 == before);
        host_adc[6] = 1992;
        cycles(1);
        CHECK(app_get_status()->temps.left_c_x10 == before);
    }
}

static void stop_keeps_stuck_reference(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .cj_hot = true};
    supervisor_init(0);
    for (uint32_t now = 1000; now <= 1500000; now += 1000) {
        c.uncalibrated[0] = c.uncalibrated[1] = 250 + 10 * (now / 60000);
        CHECK(!supervisor_step(now, &c));
    }
    CHECK(supervisor_stop()->cause == STOP_STUCK);
}

static void hold_limits(void)
{
    readings(250, 250);
    app_init();
    app_adjust_hold_target_c_x10(5000);
    CHECK(settings_get()->hold_target_c_x10 == 2600);
    app_adjust_hold_target_c_x10(-5000);
    CHECK(settings_get()->hold_target_c_x10 == 300);
}

static void idle_warming(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true};
    supervisor_init(0);
    for (uint32_t now = 1000; now <= 10800000; now += 1000) {
        c.uncalibrated[0] = c.uncalibrated[1] = 250 + 10 * (now / 300000);
        CHECK(!supervisor_step(now, &c));
        CHECK(supervisor_stop()->cause == STOP_NONE);
    }
}

static void idle_stuck(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true};
    supervisor_init(0);
    for (uint32_t seconds = 1; seconds <= 145; ++seconds) {
        c.uncalibrated[0] = 250 + 2 * seconds;
        CHECK(!supervisor_step(seconds * 1000, &c));
    }
    CHECK(supervisor_stop()->cause == STOP_STUCK);
}

static void rise_after_dip(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true, .target = 1500};
    supervisor_init(0);
    for (uint32_t seconds = 1; seconds <= 65; ++seconds) {
        int temperature = seconds <= 20 ? 1000 - 5 * (int)seconds :
                          900 + 3 * ((int)seconds - 20);
        c.calibrated[0] = c.calibrated[1] = temperature;
        CHECK(supervisor_step(seconds * 1000, &c));
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
}

static void cooling_with_dead_heater(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true, .target = 1500};
    supervisor_init(0);
    for (uint32_t seconds = 1; seconds <= 61; ++seconds) {
        c.calibrated[0] = c.calibrated[1] = 1000 - seconds;
        CHECK(supervisor_step(seconds * 1000, &c) == (seconds < 61));
    }
    CHECK(supervisor_stop()->cause == STOP_NO_RISE);
}

static void stuck_after_over_temperature(void)
{
    readings(2750, 2750);
    app_init();
    start(profile_mode);
    readings(1000, 1000);
    cycles(40);
    CHECK(heat());

    readings(2900, 2900);
    cycles(40);
    CHECK(supervisor_stop()->cause == STOP_OVERTEMP);
    CHECK(!heat());
    cycles(181);
    CHECK(supervisor_stop()->cause == STOP_OVERTEMP);

    readings(2900, 3200);
    cycles(40);
    CHECK(supervisor_stop()->cause == STOP_STUCK);
    CHECK(supervisor_stop()->side == SIDE_RIGHT);
    CHECK(!supervisor_stop()->ready);
    ok(false);
    ok(true);
    CHECK(supervisor_stop()->cause == STOP_STUCK);
    CHECK(!heat() && fan());
}

static void acknowledge(void)
{
    readings(2750, 2750);
    app_init();
    start(false);
    readings(1000, 1000);
    cycles(40);
    CHECK(heat());

    GPIOB->IDR &= ~OK_START_Pin;
    readings(3100, 3100);
    cycles(1);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    readings(1000, 1000);
    cycles(1);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    readings(3100, 3100);
    cycles(40);
    CHECK(supervisor_stop()->cause == STOP_OVERTEMP);
    CHECK(!supervisor_stop()->ready);
    ok(false);
    ok(true);
    CHECK(supervisor_stop()->cause == STOP_OVERTEMP);
    readings(1000, 1000);
    cycles(40);
    CHECK(supervisor_stop()->ready);
    CHECK(supervisor_stop()->cause == STOP_OVERTEMP);
    app_toggle_heat_force(host_tick);
    app_toggle_profile(host_tick);
    app_toggle_profile_pause(host_tick);
    app_factory_reset();
    cycles(1);
    CHECK(!heat() && fan() && !profiles_get_status()->active);
    ok(false);
    ok(true);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    cycles(2);
    CHECK(!heat());
    app_toggle_heat_force(host_tick);
    cycles(1);
    CHECK(heat());
}

static void normal_hold(void)
{
    readings(250, 250);
    app_init();
    start(false);
    cycles(1);
    CHECK(heat());
    for (int temp = 250; temp < 1200; temp += 5) {
        readings(temp, temp);
        cycles(1);
    }
    readings(1210, 1210);
    cycles(480);
    CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
    CHECK(app_get_status()->control_enabled);
}

static void normal_profile(void)
{
    readings(250, 250);
    app_init();
    start(true);
    const profile_t *profile = profiles_get_profile();
    unsigned i = 0;
    int temp = 250;
    while (i < profile->step_count) {
        int target = profile->steps[i].target_c_x10 + 10;
        if (temp != target) {
            int delta = target - temp;
            temp += delta > 5 ? 5 : delta < -5 ? -5 : delta;
        }
        readings(temp, temp);
        cycles(1);
        if (supervisor_stop()->cause != STOP_NONE)
            fprintf(stderr, "profile stop=%d step=%u temp=%d tick=%lu\n",
                    supervisor_stop()->cause, i, temp, (unsigned long)host_tick);
        CHECK(supervisor_stop()->cause == STOP_NONE);
        if (profiles_get_status()->completed)
            break;
        CHECK(profiles_get_status()->active);
        i = profiles_get_status()->current_step;
        CHECK(host_tick < 450000);
    }
    CHECK(profiles_get_status()->completed && !heat() && fan());
}

static void cooldown(void)
{
    readings(900, 900);
    app_init();
    CHECK(fan() && !heat() && supervisor_stop()->cause == STOP_NONE);
    cycles(181);
    readings(440, 440);
    cycles(48);
    CHECK(!fan());
    readings(610, 610);
    cycles(48);
    CHECK(fan() && supervisor_stop()->cause == STOP_NONE);
    readings(500, 500);
    cycles(80);
    CHECK(!fan() && !heat());
    host_adc_fail[0] = 1;
    cycles(1);
    CHECK(fan() && !heat());
}

static void watchdog(void)
{
    readings(250, 250);
    app_init();
    CHECK(IWDG->PR == 4 && IWDG->RLR == 1249);
    CHECK(IWDG->KR == 0xaaaa);
    host_adc_fail[0] = 1;
    IWDG->KR = 0;
    DBGMCU->CR = DBGMCU_CR_DBG_IWDG_STOP;
    cycles(1);
    CHECK(IWDG->KR == 0xaaaa && !(DBGMCU->CR & DBGMCU_CR_DBG_IWDG_STOP));

    IWDG->KR = 0;
    step(1001);
    CHECK(IWDG->KR == 0);
    supervisor_cycle_t incomplete = {.valid = {true, true}, .cj_valid = true,
        .heating = true, .heat_request = true};
    CHECK(!supervisor_step(host_tick + 250, &incomplete));
    CHECK(IWDG->KR == 0 && !heat());
}

static void reset_reporting(void)
{
    readings(250, 250);
    app_init();
    start(false);
    cycles(1);
    CHECK(heat());
    safety_crash(STOP_HARDFAULT);
    CHECK(!heat() && host_resets == 1);
    app_init();
    CHECK(supervisor_stop()->cause == STOP_HARDFAULT && fan() && !heat());
    ok(false);
    ok(true);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    RCC->CSR = RCC_CSR_IWDGRSTF;
    app_init();
    CHECK(supervisor_stop()->cause == STOP_WATCHDOG && fan() && !heat());
}

static void eeprom(void)
{
    readings(250, 250);
    app_init();
    CHECK(app_save_settings() == SETTINGS_SAVE_WRITTEN);
    profiles_set_edit_step(0);
    profiles_adjust_edit_target_c_x10(10);
    int target = profiles_get_profile()->steps[0].target_c_x10;
    profiles_save();
    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    profiles_select_saved();
    CHECK(profiles_get_profile()->steps[0].target_c_x10 == target);
    storage_diag_reset();
    for (unsigned i = 0; i < 5; ++i)
        CHECK(storage_diag_test() == 0);
    CHECK(storage_write_bytes(0, host_eeprom, 1) != 0);
    app_factory_reset();
    safety_factory_reset();
    app_init();
    CHECK(supervisor_stop()->cause == STOP_NONE);
    CHECK(host_eeprom_writes == 0);
}

int main(void)
{
    int failed = 0;
    for (stop_index = 0; stop_index < sizeof stops / sizeof *stops; ++stop_index) {
        char name[64];
        profile_mode = false;
        snprintf(name, sizeof name, "%s in hold", stops[stop_index].name);
        failed |= test_case(name, stop_case);
        profile_mode = true;
        snprintf(name, sizeof name, "%s in profile", stops[stop_index].name);
        failed |= test_case(name, stop_case);
    }
    profile_mode = false;
    failed |= test_case("stuck heater overrides over-temperature in hold", stuck_after_over_temperature);
    profile_mode = true;
    failed |= test_case("stuck heater overrides over-temperature in profile", stuck_after_over_temperature);
    failed |= test_case("built-in profile start guard", profile_start_guard);
    failed |= test_case("manual start guard and immediate stop", hold_start_guard);
    failed |= test_case("service manual start guard and immediate stop", service_manual_start_guard);
    failed |= test_case("profile pause, abort, and double tap", profile_buttons);
    failed |= test_case("double tap on stop hold", hold_double_stop);
    failed |= test_case("isolated cold junction failure", cj_noise);
    failed |= test_case("stuck heater overrides hot cold junction", stuck_after_hot_cj);
    failed |= test_case("stuck heater with a hot cold junction, through sensing", hot_cj_through_sensing);
    failed |= test_case("cold junction outlier stays out of the filter", cj_outlier);
    failed |= test_case("a latched stop keeps the stuck reference", stop_keeps_stuck_reference);
    failed |= test_case("hold target limits", hold_limits);
    failed |= test_case("slow idle warming", idle_warming);
    failed |= test_case("stuck heater warming from idle", idle_stuck);
    failed |= test_case("heater recovery after a dip", rise_after_dip);
    failed |= test_case("dead heater in cooling oven", cooling_with_dead_heater);
    failed |= test_case("fresh OK, clear cause, and deliberate restart", acknowledge);
    failed |= test_case("normal hold", normal_hold);
    failed |= test_case("normal profile", normal_profile);
    failed |= test_case("warm boot, drawer rebound, fan to 50 C", cooldown);
    failed |= test_case("watchdog feed gating", watchdog);
    failed |= test_case("crash and watchdog reset reporting", reset_reporting);
    failed |= test_case("EEPROM stays read-only and profile saves in RAM", eeprom);
    return failed;
}
