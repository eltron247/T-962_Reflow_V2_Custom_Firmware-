#include "app.h"
#include "control.h"
#include "main.h"
#include "profiles.h"
#include "sensors.h"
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
    host_adc_flicker = 1;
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
    {"disagreement", STOP_DISAGREE, SIDE_BOTH, 950, 250, 900, 48}, /* Warm start: 900 stays under the ceiling. */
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
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    const typeof(stops[0]) *spec = &stops[stop_index];
    readings(spec->initial, spec->initial);
    app_init();
    if (profile_mode && spec->cause == STOP_STUCK)
        profiles_select_builtin(PROFILE_BUILTIN_LOWTEMP); /* It falls from 135 C, so it asks for no heat. */
    start(profile_mode);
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
    unsigned count = spec->count ? spec->count : 14400;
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
    tap(DOWN_Pin); /* TIME */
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

static void heat_requires_timed_run(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true, .target = 1500};
    supervisor_init(0);
    CHECK(!supervisor_step(250, &c) && !heat());

    supervisor_begin_run(250, c.target, 0);
    CHECK(supervisor_step(500, &c) && heat());

    supervisor_end_run();
    CHECK(!supervisor_step(750, &c) && !heat());
}

/* Sides disagree: more than 60 C apart for 3 cycles in a row, with or without calibration. */
static void disagreement_limit(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true, .target = 2000};
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    uint32_t now = 0;
    static const int apart[] = {450, 600}; /* A normal gap and the limit itself. */
    for (unsigned i = 0; i < sizeof apart / sizeof apart[0]; ++i) {
        c.calibrated[0] = c.uncalibrated[0] = 800;
        c.calibrated[1] = c.uncalibrated[1] = (int16_t)(800 + apart[i]);
        for (unsigned cycle = 0; cycle < 20U; ++cycle)
            CHECK(supervisor_step(now += 250, &c) && supervisor_stop()->cause == STOP_NONE);
    }
    supervisor_cycle_t wide = c;
    wide.calibrated[1] = wide.uncalibrated[1] = 1410; /* 61 C */
    CHECK(supervisor_step(now += 250, &wide));
    CHECK(supervisor_step(now += 250, &wide));
    CHECK(supervisor_step(now += 250, &c)); /* One good cycle starts the count again. */
    CHECK(supervisor_step(now += 250, &wide));
    CHECK(supervisor_step(now += 250, &wide) && supervisor_stop()->cause == STOP_NONE);
    CHECK(!supervisor_step(now += 250, &wide) && !heat());
    CHECK(supervisor_stop()->cause == STOP_DISAGREE && !supervisor_stop()->ready);
    CHECK(!supervisor_step(now += 250, &c) && supervisor_stop()->ready);
}

static void disagreement_uncalibrated(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true, .target = 2000,
        .calibrated = {800, 800}, .uncalibrated = {800, 1410}};
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    CHECK(supervisor_step(250, &c) && supervisor_step(500, &c));
    CHECK(!supervisor_step(750, &c) && supervisor_stop()->cause == STOP_DISAGREE);
}

static void rise_after_dip(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true, .target = 1500};
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    for (uint32_t seconds = 1; seconds <= 65; ++seconds) {
        int temperature = seconds <= 20 ? 1000 - 5 * (int)seconds :
                          900 + 3 * ((int)seconds - 20);
        c.calibrated[0] = c.calibrated[1] = temperature;
        c.code[0] = seconds & 1U; /* Working probes flicker. */
        CHECK(supervisor_step(seconds * 1000, &c));
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
}

static void cooling_with_dead_heater(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true, .target = 1500};
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    for (uint32_t seconds = 1; seconds <= 61; ++seconds) {
        c.calibrated[0] = c.calibrated[1] = 1000 - seconds;
        c.code[0] = seconds & 1U;
        CHECK(supervisor_step(seconds * 1000, &c) == (seconds < 61));
    }
    CHECK(supervisor_stop()->cause == STOP_NO_RISE);
}

static void stuck_after_over_temperature(void)
{
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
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
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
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
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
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

static bool buzzer_on(void) { return TIM4->CCR4 != 0U; }

static void check_sound(unsigned count, unsigned on_ms, unsigned elapsed_ms)
{
    for (unsigned ms = elapsed_ms; ms < count * (on_ms + 90U); ms += 10U) {
        CHECK(buzzer_on() == (ms % (on_ms + 90U) < on_ms));
        step(10);
    }
    CHECK(!buzzer_on());
}

static void bake_warmup_timeout(void)
{
    readings(790, 790); /* Out of band, with no continuous heat to trip STOP_NO_RISE. */
    app_init();
    const app_status_t *status = app_get_status();
    settings_set_bake_minutes(2);
    app_toggle_heat_force(host_tick);
    const uint32_t limit = host_tick + 62U * 60000U;
    settings_set_bake_minutes(720);
    while (host_tick + 250U < limit && supervisor_stop()->cause == STOP_NONE)
        cycles(1);
    CHECK(host_tick == limit - 250U && supervisor_stop()->cause == STOP_NONE);
    CHECK(status->control_enabled && status->bake_warming_up && !status->bake_remaining_s);
    cycles(1);
    CHECK(host_tick == limit && supervisor_stop()->cause == STOP_TIME);
    CHECK(!heat() && !status->control_enabled);
    check_sound(3, 70, 0);
}

static void bake_exact_end(void)
{
    static const uint8_t digit_one[] = {0x00, 0x42, 0x7f, 0x40, 0x00};
    readings(790, 790);
    app_init();
    const app_status_t *status = app_get_status();
    settings_set_bake_minutes(1);
    tap(UP_Pin);
    tap(OK_START_Pin); /* MAN HOLD */
    tap(DOWN_Pin);
    tap(DOWN_Pin);
    step(400);
    tap(OK_START_Pin);
    CHECK(status->control_enabled && status->bake_warming_up);
    CHECK(host_lcd[6][0] == 0x3f); /* WARMING UP */
    cycles(8);
    CHECK(status->bake_warming_up && !status->bake_remaining_s && !heat());

    readings(737, 737);
    sensors_filter_reset();
    cycles(1);
    uint32_t start = host_tick;
    /* 1.3 C under the target the heater is modulated, so this cycle may be an off one: check the planned power. */
    CHECK(!status->bake_warming_up && status->bake_remaining_s == 60 && control_get_status()->heat_duty_percent > 0);
    CHECK(host_lcd[6][0] == 0x7f && host_lcd[6][6] == 0x7f); /* LEFT */
    CHECK_BYTES(&host_lcd[6][9 * 6], digit_one, sizeof digit_one); /* 00:01:00 */

    settings_set_bake_minutes(720);
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    readings(850, 850);
    cycles(12);
    CHECK(status->temps.oven_avg_c_x10 > 770 && !heat());
    CHECK(!status->bake_warming_up && status->bake_remaining_s == 57);
    readings(736, 736);
    cycles(4);
    uint32_t before_buttons = host_tick;
    tap(UP_Pin);
    tap(DOWN_Pin);
    CHECK(host_lcd[4][127] == 0xff && status->control_enabled); /* STOP HOLD */
    step(before_buttons + 250U - host_tick);
    readings(250, 250); /* A jump far under the target, to have the heater fully on up to the deadline. */
    while (host_tick + 250U < start + 60000U && status->control_enabled)
        cycles(1);
    CHECK(host_tick == start + 59750U && status->bake_remaining_s == 1 && heat());
    CHECK_BYTES(&host_lcd[6][12 * 6], digit_one, sizeof digit_one); /* 00:00:01 */
    cycles(1);
    CHECK(host_tick == start + 60000U && !status->control_enabled && !heat());
    CHECK(supervisor_stop()->cause == STOP_NONE && status->bake_remaining_s == 0);
    CHECK(host_lcd[6][127] == 0xff); /* BACK, on idle MAN HOLD. */
    tap(OK_START_Pin);
    CHECK(host_lcd[3][0] == 0); /* Home. */
    CHECK(!status->control_enabled && !heat());
    check_sound(3, 300, host_tick - (start + 60000U));
}

static void active_hold_buttons(void)
{
    static const uint16_t keys[] = {UP_Pin, DOWN_Pin, OK_START_Pin};
    for (unsigned state = 0; state < 3; ++state) {
        for (unsigned key = 0; key < 3; ++key) {
            int temp = state == 2 ? 735 : 250;
            readings(temp, temp);
            app_init();
            settings_set_bake_minutes(state == 0 ? 0 : 1);
            app_toggle_heat_force(host_tick);
            cycles(1);
            const app_status_t *status = app_get_status();
            if (state == 2) {
                /* In the band the heater is modulated. Cool the oven so it is surely on when the key lands. */
                host_model_lost_off = 1;
                readings(250, 250);
                cycles(8);
            }
            CHECK(heat() && host_lcd[4][127] == 0xff);
            CHECK(status->bake_warming_up == (state == 1));
            CHECK((status->bake_remaining_s != 0U) == (state == 2));
            tap(keys[key]);
            if (keys[key] != OK_START_Pin) {
                CHECK(heat() && status->control_enabled && host_lcd[4][127] == 0xff);
                tap(OK_START_Pin);
            }
            CHECK(!heat() && !status->control_enabled && host_lcd[6][127] == 0xff);
            tap(OK_START_Pin); /* BACK after STOP HOLD. */
            CHECK(!heat() && !status->control_enabled && host_lcd[3][0] == 0);
        }
    }
}

static void bake_band_edges(void)
{
    static const int errors[] = {-21, -20, 20, 21};
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        int error = errors[i];
        readings(750, 750);
        app_init();
        const app_status_t *status = app_get_status();
        settings_set_hold_target_c_x10(status->temps.oven_avg_c_x10 - error);
        settings_set_bake_minutes(1);
        app_toggle_heat_force(host_tick);
        cycles(1);
        CHECK(status->bake_warming_up == (error == -21 || error == 21));
    }

    app_init();
    settings_set_hold_target_c_x10(0); /* Exercise the validity guard in isolation. */
    settings_set_bake_minutes(1);
    host_adc_fail[0] = host_adc_fail[2] = 1;
    app_toggle_heat_force(host_tick);
    cycles(1);
    CHECK(!app_get_status()->temps.oven_avg_valid && app_get_status()->bake_warming_up);
}

static void bake_cold_junction(void)
{
    for (unsigned hot = 0; hot <= 1; ++hot) {
        readings(750, 750);
        if (hot)
            host_adc[6] = 600; /* Warm enough that a hot raw sample stays in band. */
        app_init();
        const app_status_t *status = app_get_status();
        int16_t target = status->temps.oven_avg_c_x10;
        uint16_t cj_before = status->temps.cj_filtered_raw;
        settings_set_hold_target_c_x10(target);
        settings_set_bake_minutes(1);
        app_toggle_heat_force(host_tick);

        if (hot)
            host_adc[6] = 450;
        else
            host_adc_fail[6] = 1;
        cycles(1);
        CHECK(status->temps.left_raw <= 4094U && status->temps.right_raw <= 4094U);
        CHECK(status->temps.oven_avg_valid);
        CHECK(abs(status->temps.oven_avg_c_x10 - target) <= 20);
        if (!hot)
            CHECK(status->temps.cj_filtered_raw == cj_before && status->temps.oven_avg_c_x10 == target);
        CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
        CHECK(status->bake_warming_up && !status->bake_remaining_s);

        host_adc[6] = hot ? 600 : 1992;
        host_adc_fail[6] = 0;
        cycles(1);
        CHECK(!status->bake_warming_up && status->bake_remaining_s == 60);
    }
}

static void bake_twelve_hours(void)
{
    readings(790, 790);
    app_init();
    const app_status_t *status = app_get_status();
    settings_set_bake_minutes(720);
    app_toggle_heat_force(host_tick);
    uint32_t band = host_tick + 3600000U;
    uint32_t end = band + 43200000U;
    while (host_tick + 250U < band && status->control_enabled)
        cycles(1);
    CHECK(host_tick == band - 250U && status->control_enabled && status->bake_warming_up);
    readings(755, 755);
    sensors_filter_reset();
    cycles(1);
    CHECK(host_tick == band && status->bake_remaining_s == 43200U);
    while (host_tick + 250U < end && status->control_enabled)
        cycles(1);
    CHECK(host_tick == end - 250U && status->control_enabled && status->bake_remaining_s == 1);
    cycles(1);
    CHECK(host_tick == end && !heat() && !status->control_enabled);
    CHECK(supervisor_stop()->cause == STOP_NONE && buzzer_on());
}

static void supervisor_bake_limit(void)
{
    static const uint32_t durations[] = {0, 43200000U, UINT32_MAX};
    supervisor_cycle_t c = {
        .valid = {true, true}, .cj_valid = true, .heating = true,
        .target = 750, .control_complete = true,
    };
    for (unsigned i = 0; i < sizeof durations / sizeof durations[0]; ++i) {
        uint32_t start = UINT32_MAX - 2500U; /* Also cross tick wrap. */
        const uint32_t limit = durations[i] == 0 ? 3600000U : 46800000U;
        supervisor_init(start);
        supervisor_begin_run(start, c.target, durations[i]);
        for (uint32_t elapsed = 1000U; elapsed < limit; elapsed += 1000U) {
            c.code[0] = elapsed / 1000U & 1U; /* Working probes flicker. */
            supervisor_step(start + elapsed, &c);
            CHECK(supervisor_stop()->cause == STOP_NONE);
            if (elapsed == 2000U)
                supervisor_begin_run(start + elapsed, c.target, UINT32_MAX);
        }
        supervisor_cycle_t last_cycle = c;
        last_cycle.heat_request = true;
        CHECK(supervisor_step(start + limit - 1U, &last_cycle) && heat());
        CHECK(!supervisor_step(start + limit, &last_cycle) && !heat());
        CHECK(supervisor_stop()->cause == STOP_TIME);
    }
}

static void service_bake(void)
{
    readings(755, 755);
    app_init();
    const app_status_t *status = app_get_status();
    settings_set_bake_minutes(1);
    button(UP_Pin | DOWN_Pin, true);
    step(1200);
    button(UP_Pin | DOWN_Pin, false);
    tap(DOWN_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Service MANUAL. */
    step(400);
    tap(OK_START_Pin);
    for (unsigned i = 0; i < 240 && status->control_enabled; ++i)
        cycles(1);
    CHECK(status->control_enabled && status->bake_remaining_s == 1);
    cycles(1);
    CHECK(!status->control_enabled && !heat() && supervisor_stop()->cause == STOP_NONE);
    CHECK(buzzer_on() && host_lcd[6][127] == 0xff);
}

static void profile_finish_sound(void)
{
    readings(1000, 1000);
    app_init();
    profiles_select_slot(0);
    while (profiles_get_profile()->count > 1U)
        CHECK(profiles_delete_step(profiles_get_profile()->count - 1U));
    CHECK(profiles_set_step(0, 1000, 5));
    app_toggle_profile(host_tick);
    for (unsigned i = 0; i < 24 && profiles_get_status()->active; ++i)
        cycles(1);
    CHECK(profiles_get_status()->completed && !heat());
    CHECK(supervisor_stop()->cause == STOP_NONE);
    check_sound(3, 300, 0);
}

static void interrupted_runs_sound(void)
{
    readings(250, 250);
    app_init();
    app_toggle_profile(host_tick);
    cycles(4);
    CHECK(profiles_get_status()->active && !buzzer_on());
    app_abort_profile();
    for (unsigned i = 0; i < 130; ++i) {
        CHECK(!buzzer_on());
        step(10);
    }
    CHECK(!heat() && !profiles_get_status()->active);

    readings(735, 735);
    sensors_filter_reset();
    settings_set_bake_minutes(1);
    app_toggle_heat_force(host_tick);
    cycles(1);
    CHECK(heat() && app_get_status()->bake_remaining_s == 60);
    ok(true);
    CHECK(!heat() && !app_get_status()->control_enabled);
    check_sound(2, 70, 0);
    ok(false);
    for (unsigned i = 0; i < 240; ++i) {
        cycles(1);
        CHECK(!buzzer_on() && !heat());
    }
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
    supervisor_begin_run(host_tick, 1500, 0);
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
    profiles_select_slot(0U);
    profiles_set_edit_step(0);
    profiles_adjust_edit_target_c_x10(10);
    int target = profiles_segment(profiles_get_profile(), 0).target_c_x10;
    profiles_save();
    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    profiles_select_slot(0U);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == target);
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
        if (stops[stop_index].cause == STOP_TIME)
            continue;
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
    failed |= test_case("heat requires an active timed run", heat_requires_timed_run);
    failed |= test_case("heater recovery after a dip", rise_after_dip);
    failed |= test_case("sides may be 60 C apart, 61 C for 3 cycles stops", disagreement_limit);
    failed |= test_case("the uncalibrated sides are held to 60 C too", disagreement_uncalibrated);
    failed |= test_case("dead heater in cooling oven", cooling_with_dead_heater);
    failed |= test_case("fresh OK, clear cause, and deliberate restart", acknowledge);
    failed |= test_case("normal hold", normal_hold);
    failed |= test_case("bake warmup times out at duration plus 60 minutes", bake_warmup_timeout);
    failed |= test_case("bake keeps its first in-band time and shuts off on the exact cycle", bake_exact_end);
    failed |= test_case("active MAN HOLD buttons and next OK for OFF, warming and counting", active_hold_buttons);
    failed |= test_case("bake starts on either 2 C boundary with a valid average", bake_band_edges);
    failed |= test_case("bake waits for a valid and cool CJ with the probes in band", bake_cold_junction);
    failed |= test_case("12-hour bake completes on the supervisor deadline without a stop", bake_twelve_hours);
    failed |= test_case("supervisor alone enforces OFF and capped bake deadlines through tick wrap", supervisor_bake_limit);
    failed |= test_case("service manual uses the same bake timer and idle page", service_bake);
    failed |= test_case("normal profile completion plays three long beeps", profile_finish_sound);
    failed |= test_case("profile abort and manual stop skip the finished sound", interrupted_runs_sound);
    failed |= test_case("warm boot, drawer rebound, fan to 50 C", cooldown);
    failed |= test_case("watchdog feed gating", watchdog);
    failed |= test_case("crash and watchdog reset reporting", reset_reporting);
    failed |= test_case("EEPROM stays read-only during profile saves and factory reset", eeprom);
    return failed;
}
