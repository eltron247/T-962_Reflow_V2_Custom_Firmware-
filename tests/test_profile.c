#include "app.h"
#include "control.h"
#include "sensors.h"
#include "supervisor.h"
#include "test.h"
#include "screen.h"
#include "ui.h"

static bool heat(void) { return (GPIOC->ODR & HEAT_CTRL_Pin) != 0U; }
static bool fan(void) { return (GPIOC->ODR & FAN_CTRL_Pin) != 0U; }

static void readings(int temp)
{
    host_adc[0] = host_adc[2] = (uint16_t)(((temp - 250) * 1000 / 1814 * 4095 + 3299) / 3300);
    host_adc[6] = 1992;
    host_adc_flicker = 1;
}

static void advance(uint32_t ms)
{
    host_tick += ms;
    app_task(host_tick);
    CHECK(!heat() || !fan());
}

static void cycles(unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        advance(250);
}

static void tap(uint16_t pin)
{
    GPIOB->IDR &= ~pin;
    advance(10);
    advance(20);
    GPIOB->IDR |= pin;
    advance(10);
    advance(20);
}

/* Power-on, then past the start screen. */
static void power_on(void)
{
    app_init();
    leave_start_screen(tap);
}

static void taps(uint16_t pin, unsigned count)
{
    while (count--)
        tap(pin);
}

/* From MAIN MENU at power-on, with SAC305 selected: open the editor on custom slot 1. */
static void edit_first_slot(void)
{
    tap(OK_START_Pin);    /* SELECT PROFILE, at SAC305. */
    taps(DOWN_Pin, 3);    /* CUSTOM 1. */
    tap(OK_START_Pin);    /* USE, EDIT, BACK. */
    tap(DOWN_Pin);
    tap(OK_START_Pin);    /* EDIT. */
}

static void select_steps(const profile_step_t *steps, uint8_t count)
{
    profiles_select_slot(0U);
    while (profiles_get_profile()->count > count)
        CHECK(profiles_delete_step(profiles_get_profile()->count - 1U));
    while (profiles_get_profile()->count < count)
        CHECK(profiles_insert_step_after(profiles_get_profile()->count - 1U));
    for (uint8_t i = 0; i < count; ++i)
        CHECK(profiles_set_step(i, steps[i].target_c_x10, steps[i].duration_ms / 1000U));
}

/* Temperature in thousandths of a degree. Each pin changes the rate for the next interval. */
static void oven_step(int *temp, uint32_t ms, int heating_rate, int cooling_rate)
{
    host_model_lost_off = 1; /* This oven has no thermal lag. */
    int rate = heat() ? heating_rate : fan() ? -cooling_rate : -cooling_rate / 8;
    *temp += rate * (int)ms / 1000;
    if (*temp < 25000)
        *temp = 25000; /* Cooling approaches ambient. */
    readings(*temp / 100);
    advance(ms);
}

static void check_slow_peak(int initial, bool cannot_follow)
{
    static const profile_step_t steps[] = {{2150, 45000}, {1800, 60000}};
    readings(initial);
    power_on();
    select_steps(steps, 2);
    const int start = app_get_status()->temps.oven_avg_c_x10;
    const profile_status_t *profile = profiles_get_status();
    app_toggle_profile(host_tick);
    CHECK(profile->start_c_x10 == start && profile->current_target_c_x10 == start);

    int temp = initial * 100;
    char wire[8192] = {0};
    unsigned wire_len = 0;
    uint32_t end_ms = cannot_follow ? 45000 : 105000;
    for (uint32_t elapsed = 250; elapsed <= end_ms; elapsed += 250) {
        oven_step(&temp, 250, 100, 0);
        int byte;
        while ((byte = host_usart_step()) >= 0) {
            CHECK(wire_len < sizeof wire - 1);
            wire[wire_len++] = (char)byte;
        }
        CHECK(profile->elapsed_ms == elapsed);
        CHECK(app_get_status()->profile_target_display_x10 == profile->current_target_c_x10);
        if (elapsed < 45000) {
            int average = app_get_status()->temps.oven_avg_c_x10;
            CHECK(2150 - average > settings_get()->control_deadband_c_x10);
            CHECK(profile->aim_c_x10 - average > 10 && heat());
        } else {
            CHECK(!heat());
        }
        if (elapsed < end_ms || !cannot_follow)
            CHECK(supervisor_stop()->cause == STOP_NONE);
    }
    CHECK(!profile->active && !app_get_status()->control_enabled);
    if (cannot_follow) {
        static const uint8_t glyph_w[] = {0x3f, 0x40, 0x38, 0x40, 0x3f};
        CHECK(supervisor_stop()->cause == STOP_CANNOT_FOLLOW && fan());
        CHECK_BYTES(&host_lcd[2][72], glyph_w, sizeof glyph_w);
        CHECK(strstr(wire, "# stop CANNOT_FOLLOW BOTH\n"));
        app_toggle_profile(host_tick);
        CHECK(!profile->active && !heat());
        advance(10);
        advance(20);
        tap(OK_START_Pin);
        CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
    } else {
        CHECK(profile->completed && app_get_run_trace()->total_elapsed_ms == end_ms);
    }
}

static void slow_peak(void) { check_slow_peak(1850, false); }
static void missed_peak(void) { check_slow_peak(1600, true); }

static void check_missing_peak_sample(int temp, bool recover, stop_cause_t expected_stop)
{
    static const profile_step_t steps[] = {{2150, 5000}};
    readings(temp);
    power_on();
    select_steps(steps, 1);
    app_toggle_profile(host_tick);
    const profile_status_t *profile = profiles_get_status();
    while (profile->step_remaining_ms > 250 && profile->active)
        cycles(1);
    CHECK(profile->active && heat());

    host_adc_fail[0] = host_adc_fail[2] = 1;
    cycles(1);
    CHECK(!app_get_status()->temps.oven_avg_valid);
    CHECK(profile->active && !profile->completed && !profile->cannot_follow);
    CHECK(!profile->heat_allowed && !heat() && supervisor_stop()->cause == STOP_NONE);

    if (recover) {
        host_adc_fail[0] = host_adc_fail[2] = 0;
        while (!app_get_status()->temps.oven_avg_valid)
            cycles(1);
    } else {
        while (supervisor_stop()->cause == STOP_NONE) {
            CHECK(profile->active && !heat());
            cycles(1);
        }
    }
    CHECK(!heat() && !profile->active);
    CHECK(supervisor_stop()->cause == expected_stop);
    CHECK(profile->completed == (expected_stop == STOP_NONE));
}

static void peak_recovery_completes(void) { check_missing_peak_sample(1770, true, STOP_NONE); }
static void peak_recovery_stops(void) { check_missing_peak_sample(1700, true, STOP_CANNOT_FOLLOW); }
static void peak_probes_stay_bad(void) { check_missing_peak_sample(1770, false, STOP_PROBE); }

/* The profile module with its clock running: preheat is the application's to end. */
static void clock_start(uint32_t now, int16_t temp_c_x10)
{
    profiles_start(now, temp_c_x10);
    profiles_end_preheat(now);
}

static void curve_arithmetic(void)
{
    static const profile_step_t steps[] = {{1200, 20000}, {1800, 15000}, {1800, 5000}, {1300, 10000}};
    profiles_init();
    select_steps(steps, 4);
    const profile_t *curve = profiles_get_profile();
    const profile_status_t *profile = profiles_get_status();
    uint32_t start = UINT32_MAX - 2000U;
    clock_start(start, 800);
    CHECK(profile->current_target_c_x10 == 800 && profile->aim_c_x10 == 960);
    CHECK(profiles_get_curve_target_c_x10(curve, 0, 950) == 950);
    CHECK(profiles_get_curve_target_c_x10(curve, 10000, 800) == 1000);
    CHECK(profiles_get_curve_target_c_x10(curve, 50001, 800) == 1300);
    profiles_update(start + 15000, 1, 1150);
    CHECK(profile->current_target_c_x10 == 1100 && profile->aim_c_x10 == 1320);
    CHECK(profile->current_step == 0 && profile->step_elapsed_ms == 15000 && profile->step_remaining_ms == 5000);
    profiles_update(start + 20000, 1, 1200);
    CHECK(profile->current_step == 1 && profile->step_elapsed_ms == 0 && profile->step_remaining_ms == 15000);
    profiles_update(start + 34000, 1, 1760);
    CHECK(profile->current_target_c_x10 == 1760 && profile->aim_c_x10 == 1800 && profile->rising);
    profiles_update(start + 39000, 1, 1800);
    CHECK(profile->current_step == 2 && !profile->rising && profile->heat_allowed);
    CHECK(profile->current_target_c_x10 == 1800 && profile->aim_c_x10 == 1800);
    profiles_update(start + 40000, 1, 1800);
    CHECK(!profile->heat_allowed && profile->current_step == 3);
    profiles_update(start + 46000, 1, 1450);
    CHECK(profile->current_target_c_x10 == 1500 && profile->aim_c_x10 == 1500);
    profiles_update(start + 50000, 1, 1450);
    CHECK(profile->completed && profile->elapsed_ms == 50000 && profile->current_target_c_x10 == 1300);

    static const profile_step_t final_peak[] = {{1500, 5000}};
    select_steps(final_peak, 1);
    clock_start(0, 1000);
    profiles_update(5000, 1, 1100);
    CHECK(profile->completed && !profile->cannot_follow);
    clock_start(0, 1000);
    profiles_update(5000, 1, 1099);
    CHECK(!profile->completed && profile->cannot_follow && !profile->heat_allowed);
}

/* Heat is allowed to the end of the last step after the peak that holds or rises, and no further. */
static void a_step_held_after_the_peak_keeps_heat(void)
{
    static const profile_step_t steps[] = {{2000, 5000}, {2000, 5000}, {1500, 5000}, {1500, 10000},
                                           {1000, 5000}};
    profiles_init();
    select_steps(steps, 5);
    const profile_status_t *profile = profiles_get_status();
    clock_start(0, 1500);
    profiles_update(7000, 1, 2000); /* On the peak: the plan does not see the fall behind it. */
    CHECK(profile->heat_allowed && profiles_curve_ahead_c_x10(20000) == 2000);
    profiles_update(12000, 1, 1900); /* Falling to the held step. */
    CHECK(profile->heat_allowed && profile->current_target_c_x10 == 1800);
    profiles_update(18000, 1, 1500);
    CHECK(profile->heat_allowed && profile->current_target_c_x10 == 1500);
    CHECK(profiles_curve_ahead_c_x10(20000) == 1500); /* Nor past the last held step. */
    profiles_update(25000, 1, 1500);
    CHECK(!profile->heat_allowed);
}

static void a_rise_after_the_peak_keeps_heat(void)
{
    static const profile_step_t steps[] = {{2000, 5000}, {1200, 5000}, {1500, 5000}, {1000, 5000}};
    profiles_init();
    select_steps(steps, 4);
    const profile_status_t *profile = profiles_get_status();
    clock_start(0, 1500);
    profiles_update(2000, 1, 1700);
    CHECK(profile->heat_allowed && profiles_curve_ahead_c_x10(20000) == 2000);
    profiles_update(7000, 1, 1700);
    CHECK(profile->heat_allowed && !profile->rising && profiles_curve_ahead_c_x10(20000) == 1500);
    profiles_update(12000, 1, 1300);
    CHECK(profile->heat_allowed && profile->rising && profile->current_target_c_x10 == 1320);
    CHECK(profile->aim_c_x10 == 1320); /* The aim looks ahead only up to the peak. */
    profiles_update(15000, 1, 1500);
    CHECK(!profile->heat_allowed);
}

/* Each later step that holds or rises moves the end of heating on, past the falls between them: here a held step
 * and, further on, a rise. */
static void heat_lasts_to_the_last_step_that_holds_or_rises(void)
{
    static const profile_step_t steps[] = {{2000, 5000}, {1500, 5000}, {1500, 5000}, {1200, 5000}, {1300, 5000},
                                           {1000, 5000}};
    profiles_init();
    select_steps(steps, 6);
    const profile_status_t *profile = profiles_get_status();
    clock_start(0, 1500);
    profiles_update(12000, 1, 1500); /* On the held step. */
    CHECK(profile->heat_allowed && profiles_curve_ahead_c_x10(20000) == 1300);
    profiles_update(17000, 1, 1400); /* Past it, falling towards the rise. */
    CHECK(profile->heat_allowed);
    profiles_update(22000, 1, 1200);
    CHECK(profile->heat_allowed && profile->rising);
    profiles_update(24999, 1, 1300);
    CHECK(profile->heat_allowed);
    profiles_update(25000, 1, 1300);
    CHECK(!profile->heat_allowed);
}

/* A tail that only falls gets no heat, also on an oven hotter than the peak, whose first step falls. */
static void a_falling_tail_gets_no_heat(void)
{
    static const profile_step_t steps[] = {{1500, 5000}, {1200, 5000}, {1000, 5000}};
    profiles_init();
    select_steps(steps, 3);
    const profile_status_t *profile = profiles_get_status();
    for (int16_t start = 1000; start <= 2200; start += 1200) {
        clock_start(0, start);
        profiles_update(4000, 1, 1500);
        CHECK(profile->heat_allowed && profiles_curve_ahead_c_x10(20000) == 1500);
        profiles_update(5000, 1, 1500);
        CHECK(!profile->heat_allowed);
        profiles_update(12000, 1, 1100);
        CHECK(!profile->heat_allowed);
    }
}

static void exact_peak_sample(void)
{
    static const profile_step_t steps[] = {{2150, 5000}, {1800, 5000}};
    profiles_init();
    select_steps(steps, 2);
    const profile_status_t *profile = profiles_get_status();
    clock_start(0, 1700);
    profiles_update(4750, 1, 1749);
    CHECK(!profile->cannot_follow);
    profiles_update(5000, 1, 1749);
    CHECK(profile->cannot_follow);
    profiles_update(5250, 1, 1750);
    CHECK(profile->cannot_follow);
}

static void lowtemp_clock(void)
{
    profiles_init();
    profiles_select_builtin(PROFILE_BUILTIN_LOWTEMP);
    clock_start(0, 1300);
    const profile_status_t *profile = profiles_get_status();
    profiles_update(0, 1, 1000);
    CHECK(!profiles_can_pause(0));
    profiles_update(56250, 1, 800); /* The setpoint falls from 130 C to 90 C in 90 s: here it is at 105 C. */
    CHECK(profile->elapsed_ms == 56250 && profile->current_target_c_x10 == 1050);
    CHECK(!profiles_can_pause(56250));
    profiles_update(56750, 1, 898);
    CHECK(profile->elapsed_ms == 56750 && profile->current_target_c_x10 == 1048);
    CHECK(profiles_can_pause(56750));
    profiles_update(57250, 1, 800);
    CHECK(profile->elapsed_ms == 57250); /* Exactly 15 C behind did not wait. */
    profiles_update(57551, 1, 800);
    CHECK(profile->elapsed_ms == 57250);
    profiles_update(177257, 1, 800);
    CHECK(profile->elapsed_ms == 57257); /* Cap within a non-aligned interval. */
    profiles_update(177759, 1, 800);
    CHECK(profile->elapsed_ms == 57759);
}

static void high_peak_wait_limit(void)
{
    profiles_init();
    clock_start(0, 1300); /* SAC305 starts by rising to 150 C in 100 s. */
    const profile_status_t *profile = profiles_get_status();
    profiles_update(99000, 1, 1300);
    CHECK(profile->elapsed_ms == 99000 && profile->current_target_c_x10 == 1498);
    CHECK(profiles_can_pause(99000));
    profiles_update(99500, 1, 1400); /* That sample waited: the clock stood still. */
    CHECK(profile->elapsed_ms == 99000);
    profiles_update(100500, 1, 1300);
    CHECK(profile->elapsed_ms == 100000 && profile->current_target_c_x10 == 1500);
    CHECK(!profiles_can_pause(100500));
    profiles_update(101000, 1, 1300);
    CHECK(profile->elapsed_ms == 100500); /* At 150 C, 20 C behind did not wait. */
}

static void pause_buttons(void)
{
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    static const profile_step_t steps[] = {{1550, 5000}, {2150, 30000}, {1400, 60000}};
    readings(1450);
    power_on();
    select_steps(steps, 3);
    int temp = 145000;
    app_toggle_profile(host_tick);
    cycles(1);
    CHECK(heat());
    CHECK(run_pause("PAUSE", true));
    CHECK(run_abort(false));
    tap(OK_START_Pin);
    CHECK(profiles_get_status()->paused && !heat());
    CHECK(run_pause("RESUME", true));
    uint32_t paused_at = profiles_get_status()->elapsed_ms;
    tap(OK_START_Pin);
    CHECK(profiles_get_status()->paused);
    cycles(5);
    CHECK(profiles_get_status()->elapsed_ms == paused_at);
    tap(OK_START_Pin);
    CHECK(!profiles_get_status()->paused);
    for (unsigned i = 0; i < 25; ++i)
        oven_step(&temp, 250, 1000, 2500);
    CHECK(heat() && !profiles_can_pause(host_tick));
    CHECK(run_pause(NULL, false));
    CHECK(run_abort(true));
    app_toggle_profile_pause(host_tick);
    CHECK(!profiles_get_status()->paused && heat());
    tap(UP_Pin);
    tap(DOWN_Pin);
    CHECK(run_pause(NULL, false));
    CHECK(run_abort(true));
    tap(OK_START_Pin);
    CHECK(!profiles_get_status()->active && !heat());

    /* PAUSE reappears late in the falling segment. Keep ABORT selected. */
    app_toggle_profile(host_tick);
    while (profiles_get_status()->elapsed_ms < 88500) {
        oven_step(&temp, 250, 3500, 2500);
        CHECK(supervisor_stop()->cause == STOP_NONE && profiles_get_status()->active);
    }
    CHECK(profiles_can_pause(host_tick));
    CHECK(run_pause("PAUSE", false));
    CHECK(run_abort(true));
    tap(OK_START_Pin);
    CHECK(!profiles_get_status()->active && !heat());
}

static void run_action_matrix(void)
{
    static const uint16_t buttons[] = {UP_Pin, DOWN_Pin, OK_START_Pin};
    for (unsigned state = 0; state < 5; ++state) {
        for (unsigned b = 0; b < sizeof buttons / sizeof buttons[0]; ++b) {
            bool paused = state == 2 || state == 3;
            bool abort_selected = state == 1 || state == 3 || state == 4;
            bool available = state != 4;
            static const profile_step_t step = {2150, 30000};
            readings(available ? 1450 : 1600);
            power_on();
            select_steps(&step, 1);
            app_toggle_profile(host_tick);
            cycles(1);
            if (paused)
                tap(OK_START_Pin);
            if (abort_selected && available)
                tap(DOWN_Pin);
            cycles(5); /* Clear the resume guard before testing the action. */
            CHECK(profiles_get_status()->paused == paused);

            tap(buttons[b]);
            if (b != 2) {
                if (available)
                    abort_selected = !abort_selected;
                CHECK(profiles_get_status()->active && profiles_get_status()->paused == paused);
                CHECK(!paused || !heat());
                CHECK(run_abort(abort_selected));
                if (available)
                    CHECK(run_pause(paused ? "RESUME" : "PAUSE", !abort_selected));
                tap(OK_START_Pin);
            }
            if (abort_selected) {
                CHECK(!profiles_get_status()->active && !heat());
                /* ABORT leaves the cursor on SELECT PROFILE, so the next OK opens that screen. */
                CHECK(main_menu(MENU_SELECT));
                tap(OK_START_Pin);
                CHECK(!profiles_get_status()->active && !heat());
                CHECK(lcd_text(0, 0, "SAC305", false));
                continue;
            }

            CHECK(profiles_get_status()->active && profiles_get_status()->paused != paused);
            CHECK(run_pause(paused ? "PAUSE" : "RESUME", true));
            if (paused) {
                cycles(1);
                CHECK(heat());
            }
            tap(OK_START_Pin);
            CHECK(profiles_get_status()->paused && !heat()); /* Pause again, or guarded resume. */
        }
    }
}

typedef enum { CHORD_RUN, CHORD_HOLD, CHORD_RESUME } chord_screen_t;
typedef enum { NAV_FIRST, SAME_POLL, OK_FIRST, NAV_RELEASED } chord_order_t;

static void prepare_heat_chord(chord_screen_t screen, bool heat_selected)
{
    static const profile_step_t step = {2150, 30000U};
    readings(1450);
    power_on();
    switch (screen) {
    case CHORD_RUN:
        tap(OK_START_Pin);
        tap(OK_START_Pin); /* SAC305 chosen: the cursor is on RUN. */
        if (!heat_selected)
            tap(UP_Pin); /* SELECT PROFILE, so that DOWN moves onto RUN. */
        break;
    case CHORD_HOLD:
        tap(UP_Pin);
        tap(OK_START_Pin);
        tap(DOWN_Pin); /* TIME */
        if (heat_selected)
            tap(DOWN_Pin);
        break;
    case CHORD_RESUME:
        select_steps(&step, 1);
        app_toggle_profile(host_tick);
        cycles(1);
        tap(OK_START_Pin);
        CHECK(profiles_get_status()->paused);
        if (!heat_selected)
            tap(DOWN_Pin); /* ABORT */
        break;
    }
    cycles(5); /* Clear the existing OK guard. */
}

static void check_heat_chord_blocked(chord_screen_t screen)
{
    const app_status_t *status = app_get_status();
    CHECK(!heat() && supervisor_stop()->cause == STOP_NONE);
    if (screen == CHORD_RESUME)
        CHECK(status->profile_active && status->profile_paused);
    else
        CHECK(!status->profile_active && !status->control_enabled);
}

static void heat_start_chords(void)
{
    for (chord_screen_t screen = CHORD_RUN; screen <= CHORD_RESUME; ++screen) {
        for (chord_order_t order = NAV_FIRST; order <= NAV_RELEASED; ++order) {
            prepare_heat_chord(screen, order >= OK_FIRST);
            uint16_t nav = order == NAV_RELEASED ? UP_Pin : DOWN_Pin;
            if (order == NAV_FIRST) {
                GPIOB->IDR &= ~nav;
                advance(10);
            }
            GPIOB->IDR &= ~OK_START_Pin;
            if (order == SAME_POLL)
                GPIOB->IDR &= ~nav;
            advance(10);
            if (order == OK_FIRST || order == NAV_RELEASED) {
                GPIOB->IDR &= ~nav;
                advance(10);
                if (order == NAV_RELEASED)
                    GPIOB->IDR |= nav; /* An overlap that ends before OK debounces. */
            }
            advance(10);
            check_heat_chord_blocked(screen);
            advance(10);
            check_heat_chord_blocked(screen);
            GPIOB->IDR |= OK_START_Pin | nav;
            advance(10);
            advance(20);
            if (order == OK_FIRST)
                tap(UP_Pin); /* Restore the heat action that DOWN moved away from. */
            tap(OK_START_Pin);
            const app_status_t *status = app_get_status();
            if (screen == CHORD_RUN || screen == CHORD_RESUME)
                CHECK(status->profile_active && !status->profile_paused);
            else
                CHECK(status->control_enabled);

            if (screen == CHORD_HOLD) {
                /* STOP HOLD still acts on the first OK even with DOWN held. */
                tap(DOWN_Pin | OK_START_Pin);
                CHECK(!status->control_enabled && !heat());
            } else if (screen == CHORD_RESUME) {
                tap(OK_START_Pin); /* Pause again. */
                CHECK(status->profile_paused);
                tap(DOWN_Pin | OK_START_Pin);
                CHECK(!status->profile_active && !heat());
            }
        }
    }
}

static void profile_fan(void)
{
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    readings(1000);
    power_on();
    int16_t start = app_get_status()->temps.oven_avg_c_x10;
    const profile_step_t steps[] = {{start, 40000}, {1500, 60000}};
    select_steps(steps, 2);
    settings_set_profile_fan_duty_percent(100);
    app_toggle_profile(host_tick);
    readings(start + 43);
    cycles(32);
    CHECK(fan() && !heat());
    readings(start + 18);
    cycles(32);
    CHECK(fan() && !heat());
    settings_set_profile_fan_duty_percent(50);
    bool on = false, off = false;
    for (unsigned i = 0; i < 12; ++i) {
        cycles(1);
        CHECK(fan() == (host_tick % 3000 < 1500));
        on |= fan();
        off |= !fan();
    }
    CHECK(on && off);
    settings_set_profile_fan_duty_percent(0);
    cycles(1);
    CHECK(!fan());
    settings_set_profile_fan_duty_percent(100);
    readings(start - 3);
    cycles(32);
    CHECK(!fan());
    readings(start + 120);
    cycles(32);
    CHECK(fan());
    while (profiles_get_status()->current_step == 0) {
        cycles(1);
        CHECK(supervisor_stop()->cause == STOP_NONE && profiles_get_status()->active);
    }
    CHECK(!fan() && profiles_get_status()->rising);
}

static void falling_fan(void)
{
    profile_status_t profile = {.active = 1, .current_target_c_x10 = 1400, .aim_c_x10 = 1400};
    settings_init();
    control_init();
    control_set_enabled(1);
    control_update(1430, 1430, 250, 0, 0, &profile);
    CHECK(!control_get_status()->fan_request);
    control_update(1431, 1431, 250, 0, 0, &profile);
    CHECK(control_get_status()->fan_request);
    profile.current_target_c_x10 = profile.aim_c_x10 = 1399;
    control_update(1400, 1400, 250, 0, 0, &profile);
    CHECK(control_get_status()->fan_request);
    control_update(1399, 1399, 250, 0, 0, &profile);
    CHECK(!control_get_status()->fan_request);
}

static void forced_fan_before_profile(void)
{
    readings(250);
    power_on();
    open_setup(tap, SET_MANUAL_FAN);
    tap(OK_START_Pin);
    cycles(1);
    CHECK(app_get_status()->fan_forced_on && fan() && !heat());

    taps(DOWN_Pin, SET_BACK - SET_MANUAL_FAN);
    CHECK(setup_selected(SET_BACK));
    tap(OK_START_Pin);
    CHECK(main_menu(MENU_SETUP));
    taps(DOWN_Pin, 3); /* RUN REFLOW PROFILE. */
    cycles(2);
    CHECK(main_menu(MENU_RUN) && !heat());
    tap(OK_START_Pin);
    cycles(1);
    CHECK(profiles_get_status()->active && app_get_status()->fan_forced_on);
    CHECK(heat() && !fan() && supervisor_stop()->cause == STOP_NONE);
}

static void forced_fan_during_hold(void)
{
    readings(250);
    power_on();
    app_toggle_fan_force();
    cycles(1);
    CHECK(fan() && !heat());
    app_toggle_heat_force(host_tick);
    cycles(1);
    CHECK(app_get_status()->control_enabled && app_get_status()->fan_forced_on);
    CHECK(heat() && !fan() && supervisor_stop()->cause == STOP_NONE);

    app_toggle_heat_force(host_tick);
    cycles(1);
    CHECK(!app_get_status()->control_enabled && app_get_status()->fan_forced_on);
    CHECK(fan() && !heat());
}

static void acknowledge_stop(void)
{
    CHECK(supervisor_stop()->ready);
    advance(10);
    advance(20);
    tap(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
}

typedef enum { HOLD_STOP, FAULT_STOP, PROFILE_ABORT } run_end_t;

static void end_run(run_end_t end)
{
    static const profile_step_t steps[] = {{2150, 5000}};
    if (end == HOLD_STOP) {
        app_adjust_hold_target_c_x10(750);
        app_toggle_heat_force(host_tick);
    } else {
        select_steps(steps, 1);
        app_toggle_profile(host_tick);
    }
    cycles(1);
    CHECK(heat());
    if (end == HOLD_STOP) {
        app_toggle_heat_force(host_tick);
        app_adjust_hold_target_c_x10(-750);
    } else if (end == PROFILE_ABORT) {
        app_abort_profile();
    } else {
        host_adc_fail[0] = 1;
        while (supervisor_stop()->cause == STOP_NONE)
            cycles(1);
        CHECK(supervisor_stop()->cause == STOP_PROBE);
        host_adc_fail[0] = 0;
        while (!supervisor_stop()->ready)
            cycles(1);
        acknowledge_stop();
    }
    CHECK(!heat() && !app_get_status()->control_enabled && !profiles_get_status()->active);
}

static uint32_t start_hold_after(run_end_t end)
{
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    readings(650);
    power_on();
    end_run(end);
    cycles(8);
    uint32_t start = host_tick;
    app_toggle_heat_force(start);
    while (!heat()) {
        CHECK(supervisor_stop()->cause == STOP_NONE);
        cycles(1);
    }
    return start;
}

static void check_hold_after(run_end_t end)
{
    const uint32_t hour_ms = 60U * 60U * 1000U;
    uint32_t start = start_hold_after(end);
    readings(760);
    while (supervisor_stop()->cause == STOP_NONE) {
        CHECK(app_get_status()->control_enabled && host_tick - start < hour_ms);
        cycles(1);
    }
    CHECK(host_tick - start >= hour_ms && supervisor_stop()->cause == STOP_TIME && !heat());

    start_hold_after(end);
    int ceiling = settings_get()->hold_target_c_x10 + 300;
    readings(ceiling + 50);
    while (app_get_status()->temps.oven_avg_c_x10 <= ceiling) {
        CHECK(supervisor_stop()->cause == STOP_NONE);
        cycles(1);
    }
    CHECK(supervisor_stop()->cause == STOP_ABOVE_TARGET && !heat() && fan());
}

static void hold_after_hold_stop(void) { check_hold_after(HOLD_STOP); }
static void hold_after_fault(void) { check_hold_after(FAULT_STOP); }
static void hold_after_abort(void) { check_hold_after(PROFILE_ABORT); }

static void stop_ack_clears_profile_edit(void)
{
    readings(250);
    power_on();
    edit_first_slot();
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Enter TEMP. */
    int target = profiles_segment(profiles_get_profile(), 0).target_c_x10;
    tap(UP_Pin);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == target + 5);

    host_adc_fail[0] = 1;
    while (supervisor_stop()->cause == STOP_NONE)
        cycles(1);
    CHECK(supervisor_stop()->cause == STOP_PROBE);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == target);
    CHECK(host_flash_erases == 1); /* Only choosing the slot saved settings. */
    host_adc_fail[0] = 0;
    while (!supervisor_stop()->ready)
        cycles(1);
    acknowledge_stop();

    CHECK(main_menu(MENU_SELECT));
    tap(OK_START_Pin); /* A fresh OK opens SELECT PROFILE at the selected slot. */
    CHECK(!heat() && !control_get_status()->enabled && lcd_text(0, 0, "CUSTOM 1", false));
    tap(DOWN_Pin);
    CHECK(lcd_text(0, 0, "CUSTOM 2", false));
}

static void manual_hold(void)
{
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    readings(1000);
    power_on();
    app_adjust_hold_target_c_x10(250);
    app_adjust_deadband_c_x10(10);
    settings_set_profile_fan_duty_percent(0);
    app_toggle_heat_force(host_tick);
    readings(985);
    cycles(24);
    CHECK(heat() && !fan());
    readings(1100);
    cycles(24);
    CHECK(!fan() && !heat()); /* Below twice the configured 6 C band. */
    readings(1130);
    cycles(24);
    CHECK(fan() && !heat());
    readings(1080);
    cycles(24);
    CHECK(fan());
    readings(1055);
    cycles(24);
    CHECK(!fan() && !heat());
}

static void engine_cannot_raise_ceiling(void)
{
    static const profile_step_t steps[] = {{1900, 20000}, {2150, 20000}};
    readings(2000);
    power_on();
    select_steps(steps, 2);
    app_toggle_profile(host_tick);
    cycles(1);

    /* Inject a bad engine aim for one cycle, without starting a supervisor run. */
    profile_t *working = (profile_t *)profiles_get_profile();
    working->values[0] = 2600;
    working->values[1] = 5;
    cycles(1);
    CHECK(control_get_status()->target_c_x10 > 2450);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    working->values[0] = 1900;
    working->values[1] = 20;

    readings(2500);
    cycles(24);
    CHECK(supervisor_stop()->cause == STOP_ABOVE_TARGET && !heat());
}

static void profile_ceiling_tracks_targets_above_start_floor(void)
{
    supervisor_cycle_t cycle = {
        .valid = {true, true}, .cj_valid = true, .control_complete = true,
        .calibrated = {2000, 2000}
    };
    supervisor_init(0);
    supervisor_step(0, &cycle);
    supervisor_begin_profile(0, 1950, 30000, 2150);

    cycle.heating = true;
    cycle.target = 1900;
    cycle.calibrated[0] = cycle.calibrated[1] = 2250;
    supervisor_step(250, &cycle);
    CHECK(supervisor_stop()->cause == STOP_NONE); /* Start reading is the floor. */

    cycle.target = 2100;
    cycle.calibrated[0] = cycle.calibrated[1] = 2390;
    supervisor_step(500, &cycle);
    CHECK(supervisor_stop()->cause == STOP_NONE); /* The legitimate aim raised the ceiling. */

    cycle.target = 1900;
    supervisor_step(750, &cycle);
    CHECK(supervisor_stop()->cause == STOP_NONE); /* A lower aim does not lower the ceiling. */
    cycle.calibrated[0] = cycle.calibrated[1] = 2410;
    supervisor_step(1000, &cycle);
    CHECK(supervisor_stop()->cause == STOP_ABOVE_TARGET); /* The ceiling has yet to reach 215 C. */
}

static void supervisor_ignores_paused_heat_request(void)
{
    const supervisor_cycle_t cycle = {
        .valid = {true, true}, .cj_valid = true, .heating = true,
        .heat_request = true, .control_complete = true
    };
    supervisor_init(host_tick);
    supervisor_begin_profile(host_tick, 1000, 30000, 1000);
    supervisor_set_profile_paused(host_tick, true);
    host_tick += 250U;
    CHECK(!supervisor_step(host_tick, &cycle));
    CHECK(!heat() && supervisor_stop()->cause == STOP_NONE);

    supervisor_set_profile_paused(host_tick, false);
    host_tick += 250U;
    CHECK(supervisor_step(host_tick, &cycle) && heat());
}

static void independent_deadline(void)
{
    supervisor_cycle_t cycle = {.valid = {true, true}, .cj_valid = true, .control_complete = true};
    supervisor_init(0);
    supervisor_begin_profile(0, 1000, 30000, 1000);
    supervisor_set_profile_paused(10, true);
    supervisor_set_profile_paused(1033, false);
    /* Repeated starts and an engine claiming heat is disabled cannot extend the bound. */
    supervisor_begin_profile(5000, 1100, 3000000, 1100);
    supervisor_begin_run(7000, 1100, 0);
    CHECK(!supervisor_step(181022, &cycle) && supervisor_stop()->cause == STOP_NONE);
    CHECK(!supervisor_step(181023, &cycle) && supervisor_stop()->cause == STOP_TIME);

    supervisor_init(0);
    supervisor_begin_profile(0, 1000, UINT32_MAX, 1000);
    CHECK(!supervisor_step(4949999, &cycle) && supervisor_stop()->cause == STOP_NONE);
    CHECK(!supervisor_step(4950000, &cycle) && supervisor_stop()->cause == STOP_TIME);
}

static void engine_cannot_extend_deadline(void)
{
    static const profile_step_t short_curve[] = {{1800, 5000}};
    readings(1000);
    power_on();
    select_steps(short_curve, 1);
    app_toggle_profile(host_tick);
    cycles(8);
    int16_t temp = app_get_status()->temps.oven_avg_c_x10;
    ((profile_t *)profiles_get_profile())->values[1] = 600U; /* Corrupt the engine duration. */
    clock_start(host_tick, temp);
    profiles_toggle_pause(host_tick); /* No button action reached the supervisor. */
    CHECK(profiles_get_status()->paused);
    cycles(491 + PROFILE_PREHEAT_MAX_MS / 250);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    cycles(1);
    CHECK(supervisor_stop()->cause == STOP_TIME);
    CHECK(!heat() && fan() && !profiles_get_status()->active);
}

static void healthy_deadline(void)
{
    static const profile_step_t steps[] = {{1000, 60000}, {1800, 100000}, {1000, 60000}};
    readings(250);
    power_on();
    select_steps(steps, 3);
    app_toggle_profile(host_tick);
    const profile_status_t *profile = profiles_get_status();
    int temp = 25000;
    uint32_t paused_ms = 0, start = host_tick;
    unsigned pauses = 0;
    while (profile->active) {
        uint32_t waited_ms = host_tick - start - paused_ms - profile->elapsed_ms;
        oven_step(&temp, 250 + host_tick % 13, waited_ms < 120000 ? 100 : 2800, 2000);
        CHECK(supervisor_stop()->cause == STOP_NONE && host_tick - start < 345000);
        if (pauses < 3 && host_tick - start > 17081 + 19371 * pauses) {
            advance(7);
            app_toggle_profile_pause(host_tick);
            CHECK(profile->paused && !heat());
            cycles(4 + pauses);
            advance(17);
            paused_ms += 1017 + 250 * pauses;
            app_toggle_profile_pause(host_tick);
            CHECK(!profile->paused);
            ++pauses;
        }
    }
    CHECK(pauses == 3 && profile->completed && !heat());
    CHECK(host_tick - start >= 340000 + paused_ms && host_tick - start < 340000 + paused_ms + 263);
}

static void long_pause(void)
{
    readings(250);
    power_on();
    app_toggle_profile(host_tick);
    app_toggle_profile_pause(host_tick);
    cycles(2400);
    CHECK(profiles_get_status()->paused && supervisor_stop()->cause == STOP_NONE);
    cycles(1);
    CHECK(supervisor_stop()->cause == STOP_TIME && !heat() && fan());
    CHECK(!profiles_get_status()->active && !app_get_status()->control_enabled);
}

static void simulate_profile(uint32_t duration_ms, bool expect_markers)
{
    const profile_t *selected = profiles_get_profile();
    const profile_status_t *profile = profiles_get_status();
    int peak = 0, temp = 25000;
    uint32_t elapsed = 0, peak_ms = 0, start = host_tick;
    for (unsigned i = 0; i < profiles_segment_count(selected); ++i) {
        profile_step_t segment = profiles_segment(selected, i);
        elapsed += segment.duration_ms;
        if (segment.target_c_x10 >= peak) {
            peak = segment.target_c_x10;
            peak_ms = elapsed;
        }
    }
    CHECK(elapsed == duration_ms);
    app_toggle_profile(host_tick);
    CHECK(profile->active);
    uint32_t heat_cycles = 0;
    while (profile->active) {
        oven_step(&temp, 250, 2800, 2400);
        heat_cycles += heat();
        CHECK(host_tick - start <= elapsed + PROFILE_WAIT_MAX_MS);
        if (supervisor_stop()->cause != STOP_NONE)
            fprintf(stderr, "stop %u at %lu ms, temp %d, set %d, aim %d\n",
                    (unsigned)supervisor_stop()->cause, (unsigned long)(host_tick - start),
                    temp, profile->current_target_c_x10, profile->aim_c_x10);
        CHECK(supervisor_stop()->cause == STOP_NONE);
        if (profile->elapsed_ms >= peak_ms)
            CHECK(!heat() && !profile->heat_allowed);
        else
            CHECK(profile->heat_allowed);
    }
    CHECK(heat_cycles > 0 && profile->completed && profile->elapsed_ms == elapsed);
    const app_run_trace_t *trace = app_get_run_trace();
    CHECK(trace->completed && trace->nominal_duration_ms == elapsed);
    bool marked = false;
    for (unsigned i = 0; i < PROFILE_MAX_STEPS; ++i)
        marked |= trace->target_hit_valid[i] != 0U;
    CHECK(marked == expect_markers);
}

static void built_in_profiles(void)
{
    static const uint32_t durations[] = {255000U, 220000U, 265000U, 270000U, 230000U};
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        readings(250);
        power_on();
        profiles_select_builtin(id);
        simulate_profile(durations[id], true);
    }
}

static void seed_curve(const profile_t *curve)
{
    static profile_t slots[PROFILE_CUSTOM_SLOTS];
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        profiles_select_slot(i);
        slots[i] = *profiles_get_profile();
    }
    slots[0] = *curve;
    CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, slots, NULL) == STORAGE_SAVE_WRITTEN);
    profiles_init();
    CHECK_BYTES(profiles_get_profile(), curve, sizeof *curve);
}

static void curve_matches_steps(void)
{
    static const profile_t curve = {
        .name = "MATCH", .kind = PROFILE_CURVE, .count = 4U, .values = {260, 65, 135, 85}
    };
    static const profile_step_t steps[] = {{650, 10000U}, {1350, 10000U}, {850, 10000U}};
    static profile_status_t expected[201];
    readings(250);
    power_on();
    select_steps(steps, 3U);
    clock_start(0U, 250);
    for (unsigned i = 0; i < sizeof expected / sizeof expected[0]; ++i) {
        /* A low sample below the wait threshold stalls both clocks.
         * At the peak, the 60 C readings trigger CANNOT FOLLOW. */
        if (i == 8U || i == 12U)
            profiles_toggle_pause(i * 250U);
        profiles_update(i * 250U, 1U, i == 40U ? 300 : 600);
        expected[i] = *profiles_get_status();
    }
    profiles_abort();
    seed_curve(&curve);
    CHECK(profiles_get_highest_target_c_x10(profiles_get_profile()) == 1350);
    CHECK(profiles_get_total_duration_ms(profiles_get_profile()) == 30000U);
    CHECK(profiles_segment_count(profiles_get_profile()) == 3U);
    CHECK(profiles_segment(profiles_get_profile(), 3U).duration_ms == 0U);
    clock_start(0U, 250);
    bool paused = false, waited = false;
    for (unsigned i = 0; i < sizeof expected / sizeof expected[0]; ++i) {
        if (i == 8U || i == 12U)
            profiles_toggle_pause(i * 250U);
        profiles_update(i * 250U, 1U, i == 40U ? 300 : 600);
        const profile_status_t *actual = profiles_get_status();
        CHECK(actual->current_target_c_x10 == expected[i].current_target_c_x10);
        CHECK(actual->aim_c_x10 == expected[i].aim_c_x10);
        CHECK(actual->elapsed_ms == expected[i].elapsed_ms && actual->paused == expected[i].paused);
        CHECK(actual->heat_allowed == expected[i].heat_allowed);
        CHECK(actual->cannot_follow == expected[i].cannot_follow);
        paused |= actual->paused;
        if (i > 0U && !actual->paused && !expected[i - 1U].paused)
            waited |= actual->elapsed_ms == expected[i - 1U].elapsed_ms;
    }
    CHECK(paused && waited && profiles_get_status()->cannot_follow);
}

static bool graph_pixel(unsigned x, unsigned y)
{
    return (host_lcd[y / 8][x] & (1U << (y % 8))) != 0;
}

static void live_wait_pause(void)
{
    static const profile_step_t steps[] = {{1500, 20000}, {1500, 20000}, {2150, 30000}};
    readings(250);
    power_on();
    select_steps(steps, 3U);
    settings_set_graph_temp_scale_extra_percent(0);
    app_toggle_profile(host_tick);
    cycles(1);

    const profile_status_t *profile = profiles_get_status();
    const app_run_trace_t *trace = app_get_run_trace();
    int16_t held_aim = profile->aim_c_x10;
    CHECK(trace->live_latest.aim_c_x10 == held_aim && held_aim != profile->current_target_c_x10);
    advance(100);
    app_toggle_profile_pause(host_tick);
    CHECK(profile->paused && profile->aim_c_x10 != held_aim);
    cycles(20);
    CHECK(trace->live_latest.aim_c_x10 == held_aim);
    unsigned aim_y = 55U - held_aim * 46U / 2150U;
    unsigned measured_y = 55U - (unsigned)app_get_status()->temps.oven_avg_c_x10 * 46U / 2150U;
    CHECK(graph_pixel(14, aim_y) && !graph_pixel(15, aim_y) && graph_pixel(16, aim_y));
    for (unsigned x = 14; x <= 18; ++x)
        CHECK(graph_pixel(x, measured_y));
    unsigned flat_y = 55U - 1500U * 46U / 2150U;
    CHECK(graph_pixel(56, flat_y) && !graph_pixel(57, flat_y) && graph_pixel(58, flat_y));
    unsigned writes = host_lcd_writes;
    host_tick += 250U;
    ui_task(host_tick); /* Refresh UI without taking another control sample. */
    CHECK(host_lcd_writes == writes);

    app_toggle_profile_pause(host_tick);
    for (unsigned i = 0; i < 30U; ++i) {
        uint32_t before = profile->elapsed_ms;
        cycles(1);
        CHECK(trace->live_latest.aim_c_x10 == profile->aim_c_x10);
        CHECK(trace->live_latest.measured_c_x10 == app_get_status()->temps.oven_avg_c_x10);
        if (profile->elapsed_ms == before) {
            app_live_sample_t sample = trace->live[trace->live_count - 1U];
            CHECK(sample.aim_c_x10 == profile->aim_c_x10);
            CHECK(sample.elapsed_ds == trace->live_latest.elapsed_ds);
            CHECK(profile->elapsed_ms > 350 && heat());
            return;
        }
    }
    CHECK(false);
}

/* ASCII glyph columns for the expected summary and status strings. */
static void check_lcd_line(unsigned page, const char *expected)
{
    static const uint8_t glyph[128][5] = {
        ['0']={0x3e,0x51,0x49,0x45,0x3e}, ['1']={0,0x42,0x7f,0x40,0},
        ['2']={0x42,0x61,0x51,0x49,0x46}, ['3']={0x21,0x41,0x45,0x4b,0x31},
        ['4']={0x18,0x14,0x12,0x7f,0x10}, ['5']={0x27,0x45,0x45,0x45,0x39},
        ['6']={0x3c,0x4a,0x49,0x49,0x30}, ['7']={1,0x71,9,5,3},
        ['8']={0x36,0x49,0x49,0x49,0x36}, ['9']={6,0x49,0x49,0x29,0x1e},
        ['P']={0x7f,9,9,9,6}, ['K']={0x7f,8,0x14,0x22,0x41},
        ['C']={0x3e,0x41,0x41,0x41,0x22}, ['F']={0x7f,9,9,9,1},
        ['S']={0x46,0x49,0x49,0x49,0x31}, ['>']={0,0x41,0x22,0x14,8},
        [':']={0,0x24,0,0x24,0}, ['/']={0x20,0x10,8,4,2}
    };
    unsigned x = 0;
    for (; *expected; ++expected, x += 6) {
        unsigned char c = (unsigned char)*expected;
        if (memcmp(&host_lcd[page][x], glyph[c], 5))
            fprintf(stderr, "LCD page %u col %u: expected %c, got %02x %02x %02x %02x %02x\n",
                    page, x, c, host_lcd[page][x], host_lcd[page][x+1], host_lcd[page][x+2],
                    host_lcd[page][x+3], host_lcd[page][x+4]);
        CHECK_BYTES(&host_lcd[page][x], glyph[c], 5);
        CHECK(host_lcd[page][x + 5] == 0);
    }
    for (; x < 128; ++x)
        CHECK(host_lcd[page][x] == 0);
}

static void set_average(int16_t target)
{
    const app_temps_t *temps = &app_get_status()->temps;
    app_adjust_left_cal_offset_c_x10(target - temps->left_c_x10);
    app_adjust_right_cal_offset_c_x10(target - temps->right_c_x10);
}

/* A five-minute profile keeps its 5 at the end of the time axis while nothing has added to the run. */
static void live_last_time_label(void)
{
    static const profile_step_t steps[] = {{1500, 150000}, {1500, 150000}};
    readings(1500);
    power_on();
    select_steps(steps, 2U);
    app_toggle_profile(host_tick);
    for (unsigned i = 0; i < 40U; ++i) {
        cycles(1);
        CHECK(small_text(104, 59, "5", false));
    }
}

static void steep_live_pixels(void)
{
    static profile_t curve = {.name = "STEEP", .kind = PROFILE_CURVE, .count = 48};
    readings(250);
    power_on();
    curve.values[0] = 25;
    for (unsigned i = 1; i < curve.count; ++i)
        curve.values[i] = 260;
    seed_curve(&curve);
    settings_set_graph_temp_scale_extra_percent(0);
    app_toggle_profile(host_tick);
    app_adjust_left_cal_offset_c_x10(200);
    app_adjust_right_cal_offset_c_x10(200);
    cycles(1);
    CHECK(graph_pixel(14, 16) && !graph_pixel(14, 17)); /* Steep nominal target. */
    CHECK(graph_pixel(13, 49) && graph_pixel(13, 50));  /* Solid measured jump. */
}

static void measured_graph_gaps(void)
{
    static const profile_step_t steps[] = {{1700, 5000}};
    readings(1400);
    power_on();
    select_steps(steps, 1);
    settings_set_graph_temp_scale_extra_percent(20);
    settings_set_graph_time_scale_extra_percent(0);
    app_toggle_profile(host_tick);
    cycles(1);
    const app_run_trace_t *trace = app_get_run_trace();
    unsigned measured = trace->live_latest.measured_c_x10;
    unsigned live_y = 55U - measured * 46U / 2040U;
    host_adc_fail[0] = host_adc_fail[2] = 1;
    cycles(2);
    CHECK(trace->live_latest.measured_c_x10 == INT16_MIN);
    host_adc_fail[0] = host_adc_fail[2] = 0;
    cycles(1);
    CHECK(graph_pixel(16, live_y) && graph_pixel(31, live_y));
    CHECK(!graph_pixel(27, live_y)); /* No bridge over the invalid samples. */
    CHECK(!graph_pixel(22, 55) && !graph_pixel(25, 55)); /* No sentinel points. */

    while (profiles_get_status()->active) {
        CHECK(trace->live_latest.elapsed_ds <= 50U);
        cycles(1);
    }
    CHECK(trace->completed && lcd_text(0, 0, "PK", false));
    CHECK(graph_pixel(16, live_y) && graph_pixel(31, live_y)); /* The result screen leaves the same gap. */
    CHECK(!graph_pixel(27, live_y));
    CHECK(!graph_pixel(22, 55) && !graph_pixel(25, 55));
}

/* The result screen keeps the pause: it runs over the run's real length, on the run screen's frame. */
static void result_after_pause(void)
{
    static const profile_step_t steps[] = {{1500, 5000}, {2080, 5000}};
    readings(1510);
    power_on();
    select_steps(steps, 2);
    settings_set_graph_temp_scale_extra_percent(20);
    set_average(1450);
    cycles(1);
    app_toggle_profile(host_tick);
    const app_run_trace_t *trace = app_get_run_trace();
    unsigned start = trace->live_latest.measured_c_x10;
    app_toggle_profile_pause(host_tick);
    CHECK(profiles_get_status()->paused);
    cycles(1200);
    set_average(1700);
    cycles(1200);
    CHECK(supervisor_stop()->cause == STOP_NONE && profiles_get_status()->paused);

    app_toggle_profile_pause(host_tick);
    while (profiles_get_status()->active) {
        CHECK(trace->live_latest.elapsed_ds <= 6100U);
        cycles(1);
    }
    CHECK(trace->completed && trace->total_elapsed_ms == 610000U);
    CHECK(trace->target_hit_valid[0] && !trace->target_hit_valid[1]);
    unsigned final = trace->live_latest.measured_c_x10;
    CHECK(lcd_text(0, 0, "PK", false));
    CHECK(graph_pixel(13, 55U - start * 46U / 2496U));
    CHECK(graph_pixel(35, 55U - start * 46U / 2496U));
    CHECK(graph_pixel(80, 55U - final * 46U / 2496U));
    CHECK(graph_pixel(105, 55U - final * 46U / 2496U));
}

/* The time axis ends where the run ended, whatever the planned time scale says. */
static void result_spans_the_run(void)
{
    static const profile_step_t steps[] = {{1700, 60000}};
    readings(1650);
    power_on();
    select_steps(steps, 1);
    settings_set_graph_temp_scale_extra_percent(20);
    settings_set_graph_time_scale_extra_percent(100);
    app_toggle_profile(host_tick);
    const app_run_trace_t *trace = app_get_run_trace();
    while (profiles_get_status()->active) {
        CHECK(trace->live_latest.elapsed_ds <= 600U);
        cycles(1);
    }
    CHECK(trace->completed && trace->total_elapsed_ms == 60000);
    unsigned y = 55U - trace->live_latest.measured_c_x10 * 46U / 2040U;
    CHECK(graph_pixel(106, y) && graph_pixel(105, y));
    CHECK(small_text(104, 59, "1", false)); /* One minute, at the right end. */
}

/* A finished five-second run, its result screen up. */
static void finish_for_result(void)
{
    static const profile_step_t steps[] = {{1800, 5000}};
    readings(1800);
    power_on();
    select_steps(steps, 1);
    app_toggle_profile(host_tick);
    while (profiles_get_status()->active)
        cycles(1);
    CHECK(profiles_get_status()->completed && lcd_text(0, 0, "PK", false));
    CHECK(side_box(49, 63, true));
    CHECK(small_text(115, 51, "OK", true) && small_text(111, 57, "MENU", true));
}

static void result_screen_keys(void)
{
    static const uint16_t pins[] = {UP_Pin, DOWN_Pin, OK_START_Pin};
    for (unsigned i = 0; i < 3U; ++i) {
        finish_for_result();
        unsigned on = host_heat_on_writes;
        tap(pins[i]);
        CHECK(main_menu(MENU_SELECT));
        cycles(8);
        CHECK(main_menu(MENU_SELECT) && host_heat_on_writes == on && !profiles_get_status()->active);
    }
    /* A key already held when the screen appears is ignored, held or let go; its next press is not. It goes down
     * either in the run's last quarter second or, for UP and DOWN, long before and stays down while it repeats. */
    for (unsigned i = 0; i < 5U; ++i) {
        static const profile_step_t steps[] = {{1800, 5000}};
        uint16_t pin = i < 3U ? pins[i] : pins[i - 3U];
        readings(1800);
        power_on();
        select_steps(steps, 1);
        app_toggle_profile(host_tick);
        cycles(i < 3U ? 19U : 2U);
        GPIOB->IDR &= ~pin;
        advance(230);
        CHECK(profiles_get_status()->active);
        while (profiles_get_status()->active)
            advance(20);
        cycles(8);
        CHECK(lcd_text(0, 0, "PK", false));
        GPIOB->IDR |= pin;
        advance(10);
        advance(20);
        CHECK(lcd_text(0, 0, "PK", false));
        tap(pin);
        CHECK(main_menu(MENU_SELECT));
    }
}

static void check_summary_samples(int16_t melt, uint32_t duration,
                                  const char *header, const char *other_units)
{
    const app_run_trace_t *trace = app_get_run_trace();
    host_adc_flicker = 0; /* Exact 0.1 C steps; far shorter than the unchanged-code limits. */
    set_average(melt - 1);
    cycles(1);
    app_toggle_profile(host_tick);
    CHECK(trace->melting_c_x10 == melt && trace->peak_c_x10 == INT16_MIN);
    cycles(1);
    CHECK(trace->above_melt_ms == 0 && trace->peak_c_x10 == melt - 1);
    set_average(melt);
    cycles(1);
    CHECK(trace->above_melt_ms == 250 && trace->peak_c_x10 == melt);

    host_adc_fail[0] = host_adc_fail[2] = 1;
    cycles(1);
    CHECK(!app_get_status()->temps.oven_avg_valid && trace->above_melt_ms == 250);
    host_adc_fail[0] = host_adc_fail[2] = 0;
    set_average(melt + 10);
    host_adc_fail[6] = 1;
    cycles(1);
    CHECK(trace->above_melt_ms == 250 && trace->peak_c_x10 == melt);
    host_adc_fail[6] = 0;
    host_adc_fail[2] = 1;
    cycles(1);
    CHECK(trace->above_melt_ms == 500 && trace->peak_c_x10 == melt + 10);
    host_adc_fail[2] = 0;
    set_average(melt);

    if (header) {
        cycles(1);
        if (melt == 1830 && duration == 5000U) {
            CHECK(small_text(109, 1, "SET C", false) && lcd_text(1, 110, "190", false));
            CHECK(small_text(109, 17, "ACT C", false) && lcd_text(3, 110, "183", false));
            CHECK(small_text(111, 33, "0:04", false));
        } else if (melt == 1830) {
            CHECK(small_text(109, 1, "SET F", false) && lcd_text(1, 110, "373", false));
            CHECK(small_text(109, 17, "ACT F", false) && lcd_text(3, 110, "361", false));
            CHECK(small_text(111, 33, "0:09", false));
        }
        while (profiles_get_status()->active) {
            CHECK(trace->live_latest.elapsed_ds <= duration / 100U);
            cycles(1);
        }
        CHECK(trace->completed && trace->above_melt_ms == duration - 750U && !heat());
        check_lcd_line(0, header);
        app_toggle_display_units();
        cycles(1);
        check_lcd_line(0, other_units);
    } else {
        app_abort_profile();
        cycles(2);
        CHECK(trace->above_melt_ms == 500 && trace->peak_c_x10 == melt + 10 && !heat());
    }
}

static void builtin_run_summary(void)
{
    static const int16_t melt[] = {1830, 1830, 2170, 1380, 2170};
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        readings(melt[id]);
        power_on();
        profiles_select_builtin(id);
        check_summary_samples(melt[id], 0, NULL, NULL);
    }
}

static void jittered_run_summary(void)
{
    readings(1380);
    power_on();
    profiles_select_builtin(PROFILE_BUILTIN_LOWTEMP);
    set_average(1380);
    cycles(1);
    app_toggle_profile(host_tick);

    const app_run_trace_t *trace = app_get_run_trace();
    advance(260);
    CHECK(trace->above_melt_ms == 260);
    advance(275);
    CHECK(trace->above_melt_ms == 535);
}

static void hot_cj_run_summary(void)
{
    readings(1450);
    power_on();
    profiles_select_builtin(PROFILE_BUILTIN_LOWTEMP);
    app_toggle_profile(host_tick);
    const app_run_trace_t *trace = app_get_run_trace();
    cycles(1);
    int16_t peak = trace->peak_c_x10;
    CHECK(peak >= trace->melting_c_x10 && trace->above_melt_ms == 250U);

    host_adc[6] = 450; /* The raw CJ alone is hot. */
    cycles(1);
    const app_temps_t *temps = &app_get_status()->temps;
    CHECK(temps->cj_c_x10 < 700 && temps->oven_avg_valid && temps->oven_avg_c_x10 > peak);
    CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
    CHECK(trace->peak_c_x10 == peak && trace->above_melt_ms == 250U);

    host_adc[6] = 1992;
    cycles(1);
    CHECK(trace->above_melt_ms == 500U);
}

static void custom_run_summary(void)
{
    static const struct {
        uint16_t highest;
        int16_t melt;
        const char *steps_c, *steps_f, *curve_c, *curve_f;
    } cases[] = {
        {170, 1380, "PK 139C >138C 4S", "PK 282F >280F 4S",
                    "PK 139C >138C 9S", "PK 282F >280F 9S"},
        {189, 1380, NULL, NULL, NULL, NULL},
        {190, 1830, "PK 184C >183C 4S", "PK 363F >361F 4S",
                    "PK 184C >183C 9S", "PK 363F >361F 9S"},
        {229, 1830, NULL, NULL, NULL, NULL},
        {230, 2170, "PK 218C >217C 4S", "PK 424F >423F 4S",
                    "PK 218C >217C 9S", "PK 424F >423F 9S"},
    };
    for (unsigned kind = PROFILE_STEPS; kind <= PROFILE_CURVE; ++kind) {
        for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            readings(cases[i].melt);
            power_on();
            if (kind == PROFILE_STEPS) {
                profile_step_t step = {cases[i].highest * 10, 5000};
                select_steps(&step, 1);
                check_summary_samples(cases[i].melt, 5000U, cases[i].steps_c, cases[i].steps_f);
            } else {
                profile_t curve = {.name = "SUMMARY", .kind = PROFILE_CURVE, .count = 2,
                                   .values = {260, cases[i].highest}};
                seed_curve(&curve);
                app_toggle_display_units();
                check_summary_samples(cases[i].melt, 10000U, cases[i].curve_f, cases[i].curve_c);
            }
        }
    }
}

static void finish_short_summary(void)
{
    static const profile_step_t step = {1700, 5000};
    readings(1380);
    power_on();
    select_steps(&step, 1);
    set_average(1380);
    cycles(1);
    app_toggle_profile(host_tick);
    const app_run_trace_t *trace = app_get_run_trace();
    while (profiles_get_status()->active) {
        CHECK(trace->live_latest.elapsed_ds <= 50U);
        cycles(1);
    }
    CHECK(trace->completed && trace->peak_c_x10 == 1380 && trace->above_melt_ms == 5000);
}

static void cooling_summary(void)
{
    finish_short_summary();
    const app_run_trace_t *trace = app_get_run_trace();
    unsigned last_ds = trace->live_latest.elapsed_ds;
    unsigned count = trace->live_count;
    uint8_t graph[7][128];
    memcpy(graph, &host_lcd[1], sizeof graph);
    check_lcd_line(0, "PK 138C >138C 5S");

    set_average(1360); /* Exactly 2 C from peak, below melting. */
    cycles(1);
    CHECK(trace->above_melt_ms == 5000);
    set_average(1350); /* Would terminate the count if this sample were valid. */
    host_adc_fail[0] = host_adc_fail[2] = 1;
    advance(320);
    host_adc_fail[0] = host_adc_fail[2] = 0;
    host_adc_fail[6] = 1;
    advance(305);
    host_adc_fail[6] = 0;
    set_average(1360);
    host_adc[6] = 450; /* Raw cold junction is too hot even while filtered CJ is cool. */
    advance(275);
    CHECK(trace->peak_c_x10 == 1380 && trace->above_melt_ms == 5000);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    host_adc[6] = 1992;
    sensors_filter_reset();
    cycles(1); /* Recover at the old near-peak boundary. */
    set_average(1410);
    host_adc_fail[6] = 1;
    advance(320);
    CHECK(trace->peak_c_x10 == 1380 && trace->above_melt_ms == 5000);
    host_adc_fail[6] = 0;
    cycles(1);
    CHECK(trace->peak_c_x10 == 1410 && trace->above_melt_ms == 5250);
    set_average(1380); /* At melting but more than 2 C below peak. */
    cycles(3);
    CHECK(trace->above_melt_ms == 6000);
    check_lcd_line(0, "PK 141C >138C 6S");
    CHECK(trace->live_count == count && trace->live_latest.elapsed_ds == last_ds);
    CHECK_BYTES(&host_lcd[1], graph, sizeof graph);

    uint32_t last_sample = host_tick;
    tap(OK_START_Pin); /* Leaving the result screen does not end the summary. */
    CHECK(main_menu(MENU_SELECT));
    cycles(1);
    uint32_t final_ms = 6000 + host_tick - last_sample;
    CHECK(trace->above_melt_ms == final_ms);
    set_average(1379);
    cycles(1); /* Below both thresholds. */
    set_average(1420);
    cycles(1);
    CHECK(trace->peak_c_x10 == 1410 && trace->above_melt_ms == final_ms);
}

static void cooling_summary_ends_on_hold(void)
{
    finish_short_summary();
    const app_run_trace_t *trace = app_get_run_trace();
    app_toggle_heat_force(host_tick);
    CHECK(app_get_status()->control_enabled);
    app_toggle_heat_force(host_tick);
    cycles(1);
    CHECK(trace->above_melt_ms == 5000);
}

static void cooling_summary_ends_on_run_or_abort(void)
{
    finish_short_summary();
    const app_run_trace_t *trace = app_get_run_trace();
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active && !trace->completed);
    CHECK(trace->above_melt_ms == 0 && trace->peak_c_x10 == INT16_MIN);
    cycles(1);
    app_abort_profile();
    cycles(1);
    CHECK(!trace->completed && trace->above_melt_ms == 250);
}

static void cooling_summary_ends_on_stop(void)
{
    finish_short_summary();
    const app_run_trace_t *trace = app_get_run_trace();
    host_adc_fail[6] = 1;
    cycles(3);
    CHECK(supervisor_stop()->cause == STOP_CJ && trace->completed);
    host_adc_fail[6] = 0;
    cycles(1);
    CHECK(supervisor_stop()->ready);
    tap(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    cycles(1);
    CHECK(trace->above_melt_ms == 5000);
}

static void cooling_summary_ends_on_factory_reset(void)
{
    finish_short_summary();
    const app_run_trace_t *trace = app_get_run_trace();
    CHECK(app_factory_reset() != SETTINGS_SAVE_FAILED);
    cycles(1);
    CHECK(!trace->completed && trace->above_melt_ms == 0);
}

static void full_curve(void)
{
    static profile_t curve = {.name = "FULL CURVE", .kind = PROFILE_CURVE, .count = PROFILE_MAX_VALUES};
    readings(250);
    power_on();
    curve.values[0] = 260;
    for (unsigned i = 1; i <= 35; ++i)
        curve.values[i] = 25U + 5U * i;
    for (unsigned i = 36; i <= 38; ++i)
        curve.values[i] = 200U;
    for (unsigned i = 39; i < PROFILE_MAX_VALUES; ++i)
        curve.values[i] = 200U - 5U * (i - 38U);
    seed_curve(&curve);
    settings_set_graph_temp_scale_extra_percent(20);
    settings_set_graph_time_scale_extra_percent(0);
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* CUSTOM. */
    tap(OK_START_Pin); /* Select slot 1. */
    tap(OK_START_Pin); /* RUN, previewing slot 1. */
    CHECK(graph_pixel(0, 47 - 250 * 39 / 2400));
    simulate_profile(470000U, false);
    CHECK(lcd_text(0, 0, "PK", false));
    unsigned end_y = 55U - 1550U * 46U / 2400U;
    CHECK(graph_pixel(106U, end_y));       /* What was asked reaches the right end at the last point, */
    CHECK(!graph_pixel(106U, end_y - 2U)); /* with no marker on it. */
}

static void longest_steps(void)
{
    static const profile_step_t steps[] = {
        {600, 600000U}, {850, 600000U}, {1100, 600000U}, {1350, 600000U},
        {1600, 600000U}, {1850, 600000U}, {2050, 600000U}, {1800, 600000U}
    };
    readings(250);
    power_on();
    select_steps(steps, 8U);
    simulate_profile(4800000U, true);
}

static void long_summary(void)
{
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    static const profile_step_t steps[8] = {
        {1800,600000}, {1800,600000}, {1800,600000}, {1800,600000},
        {1800,600000}, {1800,600000}, {1800,600000}, {1800,600000}
    };
    readings(1800);
    power_on();
    set_average(1800);
    cycles(1);
    select_steps(steps, 8);
    app_toggle_display_units();
    app_toggle_profile(host_tick);
    const app_run_trace_t *trace = app_get_run_trace();
    while (profiles_get_status()->active) {
        cycles(1);
        CHECK(trace->live_count <= APP_RUN_TRACE_MAX_SAMPLES);
        CHECK(trace->live[0].elapsed_ds == 0 && trace->live[0].measured_c_x10 == 1800);
        CHECK(trace->live_latest.elapsed_ds <= 48000U);
    }
    CHECK(trace->completed && trace->live_latest.elapsed_ds == 48000U);
    CHECK(!app_get_status()->profile_active && !app_get_status()->control_enabled && !heat());
    CHECK(supervisor_stop()->cause == STOP_NONE && trace->above_melt_ms == 4800000U);
    cycles(1);
    check_lcd_line(0, "PK 356F >280F 4800S");
}

static void evenly_sampled_live_history(void)
{
    static const profile_step_t step = {1800, 600000U};
    readings(1800);
    power_on();
    select_steps(&step, 1);
    app_toggle_profile(host_tick);
    const app_run_trace_t *trace = app_get_run_trace();
    unsigned overflows = 0;
    while (profiles_get_status()->active) {
        unsigned previous_count = trace->live_count;
        cycles(1);
        CHECK(trace->live_latest.elapsed_ds <= 6000U);
        if (trace->live_count < previous_count)
            ++overflows;
    }
    CHECK(trace->completed && overflows >= 3U);
    CHECK(trace->live[0].elapsed_ds == 0U);
    /* The minimum interval doubles on each overflow. The maximum comes
     * from doubling the initial 250 ms cadence, with decisecond timestamps. */
    unsigned shortest = 2U << overflows;
    unsigned longest = 5U << (overflows - 1U);
    for (unsigned i = 1; i < trace->live_count; ++i) {
        unsigned gap = trace->live[i].elapsed_ds - trace->live[i - 1U].elapsed_ds;
        CHECK(gap >= shortest && gap <= longest);
    }
    CHECK(trace->live_latest.elapsed_ds == 6000U);
    CHECK(trace->live_latest.elapsed_ds < trace->live[trace->live_count - 1U].elapsed_ds + shortest);
}

static void supervisor_target_clamp(void)
{
    /* Keep the independent absolute-peak input low so only the ceiling
     * comparison can stop these synthetic cycles. Check start and updates. */
    for (unsigned profile = 0; profile < 2; ++profile) {
        for (unsigned during = 0; during < 2; ++during) {
            const int16_t initial = during ? 2500 : 3100;
            supervisor_cycle_t cycle = {
                .valid = {true, true}, .cj_valid = true, .control_complete = true,
                .heating = true, .target = during ? 3100 : 2500,
                .calibrated = {2900, 2900}
            };
            supervisor_init(0);
            if (profile)
                supervisor_begin_profile(0, initial, 30000U, 3100);
            else
                supervisor_begin_run(0, initial, 0);
            supervisor_step(250, &cycle);
            CHECK(supervisor_stop()->cause == STOP_NONE);
            cycle.calibrated[0] = cycle.calibrated[1] = 2901;
            supervisor_step(500, &cycle);
            CHECK(supervisor_stop()->cause == STOP_ABOVE_TARGET);
        }
    }
}

static void curve_point_edits(void)
{
    static const profile_t curve = {
        .name = "12345678901234567~", .kind = PROFILE_CURVE, .count = 3U, .values = {1, 80, 120}
    };
    readings(250);
    power_on();
    seed_curve(&curve);
    CHECK(strcmp(profiles_get_slot_name(0), curve.name) == 0);
    static const profile_t too_many = {.kind = PROFILE_CURVE, .count = PROFILE_MAX_VALUES + 1U};
    CHECK(profiles_segment_count(&too_many) == 0U);
    CHECK(!profiles_set_step(0, 1000, 10));
    CHECK(!profiles_insert_step_after(0) && !profiles_delete_step(0));
    CHECK(!profiles_set_curve_point(3, 90) && !profiles_set_curve_point(1, 0) &&
          !profiles_set_curve_point(1, 261));
    CHECK(profiles_set_curve_point(0, 260) && profiles_set_curve_point(1, 260));
    CHECK(profiles_get_profile()->values[0] == 260);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 2600);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    profiles_init();
    CHECK(profiles_get_profile()->values[0] == 260);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 2600);
}

static void graph_start(void)
{
    readings(1000);
    power_on();
    tap(OK_START_Pin); /* SELECT PROFILE, at SAC305. */
    CHECK(lcd_text(0, 0, "SAC305", false));
    const profile_t *curve = profiles_get_profile();
    int start_temp = app_get_status()->temps.oven_avg_c_x10;
    int scale = 0;
    for (unsigned i = 0; i < profiles_segment_count(curve); ++i) {
        if (profiles_segment(curve, i).target_c_x10 > scale)
            scale = profiles_segment(curve, i).target_c_x10;
    }
    scale = scale * (100 + settings_get_graph_temp_scale_extra_percent()) / 100;
    /* The curve leaves the graph's left edge at the oven's own temperature, not at the ambient default. */
    CHECK(graph_pixel(13, 55 - start_temp * 46 / scale));
    CHECK(!graph_pixel(13, 55 - 250 * 46 / scale));
    tap(OK_START_Pin); /* Choose it: MAIN MENU, cursor on RUN. */
    CHECK(main_menu(MENU_RUN));
    advance(500);
    tap(OK_START_Pin);
    CHECK(profiles_get_status()->start_c_x10 == start_temp);
    uint32_t start = host_tick;
    int temp = 100000;
    while (profiles_get_status()->active) {
        oven_step(&temp, 250, 2800, 2400);
        CHECK(host_tick - start < 450000 && supervisor_stop()->cause == STOP_NONE);
    }
    int current_temp = app_get_status()->temps.oven_avg_c_x10;
    CHECK(current_temp > start_temp + 300);
    /* The result screen's measured line begins at the first sample, on the scale the preview used. */
    const app_run_trace_t *trace = app_get_run_trace();
    if (trace->peak_c_x10 > scale)
        scale = trace->peak_c_x10;
    CHECK(graph_pixel(13, 55 - trace->live[0].measured_c_x10 * 46 / scale));
    CHECK(!graph_pixel(13, 55 - current_temp * 46 / scale));
}

/* SELECT PROFILE draws one line for each segment, from the oven's temperature through every segment end. */
static void preview_passes_every_segment_end(void)
{
    static profile_t curve = {.name = "SAW", .kind = PROFILE_CURVE, .count = PROFILE_MAX_VALUES};
    readings(250);
    power_on();
    for (unsigned i = 0; i < curve.count; ++i)
        curve.values[i] = i % 2U ? 240U : 40U + i;
    seed_curve(&curve);
    tap(OK_START_Pin);
    for (unsigned shown = 0; shown < PROFILE_ID_COUNT; ++shown) {
        unsigned id = (settings_get_last_profile_id() + shown) % PROFILE_ID_COUNT;
        const profile_t *profile = profiles_get_by_id(id);
        CHECK(lcd_text(0, 0, profile->name, false));
        int start = app_get_status()->temps.oven_avg_c_x10;
        int peak = profiles_get_highest_target_c_x10(profile);
        int scale = (peak > 1000 ? peak : 1000) * (100 + settings_get_graph_temp_scale_extra_percent()) / 100;
        uint32_t total = profiles_get_total_duration_ms(profile), end = 0;
        CHECK(graph_pixel(13, 55 - start * 46 / scale));
        for (unsigned i = 0; i < profiles_segment_count(profile); ++i) {
            profile_step_t segment = profiles_segment(profile, i);
            end += segment.duration_ms;
            unsigned x = 13U + end * 93U / total;
            unsigned y = 55U - (unsigned)(segment.target_c_x10 * 46 / scale);
            if (!profiles_marked_untested(id) || x > 45U || y > 14U) /* Not behind the UNTESTED mark. */
                CHECK(graph_pixel(x, y));
        }
        tap(DOWN_Pin);
    }
}

static void ok_on_completion(void)
{
    static const profile_step_t steps[] = {{1800, 5000}};
    static const uint8_t actual[] = {0x7f,0x09,0x09,0x09,0x06,0, 0x7f,0x08,0x14,0x22,0x41,0};
    uint8_t home_item[sizeof host_lcd[2]];
    readings(1800);
    power_on();
    cycles(2); /* Render Home before saving its menu row. */
    memcpy(home_item, host_lcd[2], sizeof home_item);
    select_steps(steps, 1);
    app_toggle_profile(host_tick);
    cycles(19);
    GPIOB->IDR &= ~OK_START_Pin;
    advance(230);
    CHECK(profiles_get_status()->active);
    advance(20); /* The final temperature sample and debounced press share this cycle. */
    CHECK(profiles_get_status()->completed && app_get_run_trace()->completed);
    CHECK_BYTES(host_lcd[0], actual, sizeof actual);

    advance(250); /* A held OK must leave the graph visible. */
    GPIOB->IDR |= OK_START_Pin;
    advance(10);
    advance(20);
    CHECK_BYTES(host_lcd[0], actual, sizeof actual);
    tap(OK_START_Pin);
    CHECK_BYTES(host_lcd[2], home_item, sizeof home_item);
}

static void invalid_start(void)
{
    readings(250);
    host_adc_fail[0] = host_adc_fail[2] = 1;
    power_on();
    CHECK(!app_get_status()->temps.oven_avg_valid);
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active && profiles_get_status()->start_c_x10 == 250);
    CHECK(profiles_get_status()->current_target_c_x10 == 250);
}

static void late_graph_marker(void)
{
    static const profile_step_t steps[] = {{2000, 5000}, {2150, 30000}, {1800, 30000}};
    readings(1850);
    power_on();
    select_steps(steps, 3);
    app_toggle_profile(host_tick);
    int temp = 185000;
    uint32_t start = host_tick;
    while (profiles_get_status()->active) {
        oven_step(&temp, 250, 1500, 2200); /* Fast enough that the model-based heater, which eases off
                                              ahead of the curve, still passes 200 C well inside the run. */
        CHECK(host_tick - start <= 65000 && supervisor_stop()->cause == STOP_NONE);
    }
    const app_run_trace_t *trace = app_get_run_trace();
    CHECK(trace->completed && trace->target_hit_valid[0]);
    CHECK(trace->target_hit_elapsed_ms[0] > 5000 && trace->target_hit_elapsed_ms[0] < 35000);
    CHECK(trace->target_hit_c_x10[0] == 2000);
}

static void missed_single_step_marker(void)
{
    static const profile_step_t steps[] = {{2150, 10000}};
    readings(1660);
    power_on();
    select_steps(steps, 1);
    app_toggle_profile(host_tick);
    int temp = 166000;
    while (profiles_get_status()->active) {
        oven_step(&temp, 250, temp < 177000 ? 2000 : 0, 0);
        CHECK(supervisor_stop()->cause == STOP_NONE);
    }
    const app_run_trace_t *trace = app_get_run_trace();
    int average = app_get_status()->temps.oven_avg_c_x10;
    CHECK(average >= 1750 && average <= 1780);
    CHECK(trace->completed && !trace->target_hit_valid[0]);
}

static void invalid_cj_target_marker(void)
{
    static const profile_step_t steps[] = {{1450, 5000}};
    readings(1400);
    power_on();
    select_steps(steps, 1);
    app_toggle_profile(host_tick);
    const app_run_trace_t *trace = app_get_run_trace();
    app_adjust_left_cal_offset_c_x10(200);
    app_adjust_right_cal_offset_c_x10(200);
    host_adc_fail[6] = 1;
    cycles(1);
    CHECK(!app_get_status()->temps.cj_valid && app_get_status()->temps.oven_avg_valid);
    CHECK(trace->live_latest.measured_c_x10 == INT16_MIN && !trace->target_hit_valid[0]);
    host_adc_fail[6] = 0;
    cycles(1);
    CHECK(trace->target_hit_valid[0] && trace->target_hit_elapsed_ms[0] == 500U);
}

static void check_cooldown_marker(bool reached)
{
    static const profile_step_t steps[] = {{1900, 10000}, {1600, 10000}};
    readings(1850);
    power_on();
    select_steps(steps, 2);
    settings_set_graph_temp_scale_extra_percent(20);
    settings_set_graph_time_scale_extra_percent(0);
    app_toggle_profile(host_tick);
    const profile_status_t *profile = profiles_get_status();
    const app_run_trace_t *trace = app_get_run_trace();
    readings(1950);
    while (profile->active && profile->current_step == 0)
        cycles(1);
    CHECK(profile->active && trace->target_hit_valid[0] && trace->target_hit_c_x10[0] == 1900);
    if (reached)
        readings(1500);
    while (profile->active) {
        cycles(1);
        CHECK(supervisor_stop()->cause == STOP_NONE);
    }
    CHECK(trace->completed && trace->target_hit_valid[1] == reached);

}

static void cooldown_markers(void)
{
    check_cooldown_marker(true);
    check_cooldown_marker(false);
}

int main(void)
{
    host_preheat_off = 1; /* These cases time things from the profile's clock; preheat has its own. */
    int failed = test_case("P-1 slow oven stays on schedule and cuts heat at the peak", slow_peak);
    failed |= test_case("P-1 missed peak latches, displays, logs and acknowledges cannot follow", missed_peak);
    failed |= test_case("warm start, interpolation, boundaries, look-ahead and peak hold", curve_arithmetic);
    failed |= test_case("the exact peak sample decides even if the next sample warms", exact_peak_sample);
    failed |= test_case("LOWTEMP waits only below peak minus 60, with a 120 s budget", lowtemp_clock);
    failed |= test_case("higher peaks cap the wait limit at 150 C", high_peak_wait_limit);
    failed |= test_case("pause, resume guard, LCD actions, and abort across the wait limit", pause_buttons);
    failed |= test_case("profile fan thresholds, output duty, and rising inhibit", profile_fan);
    failed |= test_case("fan hysteresis follows the falling setpoint", falling_fan);
    failed |= test_case("manual fan override does not block profile heat", forced_fan_before_profile);
    failed |= test_case("manual heat and the configured fan deadband are preserved", manual_hold);
    failed |= test_case("a single bad profile aim cannot raise the supervisor ceiling", engine_cannot_raise_ceiling);
    failed |= test_case("profile ceiling starts warm and tracks the highest aim so far", profile_ceiling_tracks_targets_above_start_floor);
    failed |= test_case("supervisor blocks a heat request while paused", supervisor_ignores_paused_heat_request);
    failed |= test_case("supervisor deadline survives restart requests and clamps length", independent_deadline);
    failed |= test_case("engine restart, longer curve and false pause cannot extend a live run", engine_cannot_extend_deadline);
    failed |= test_case("full clock waits and short pauses finish inside the supervisor deadline", healthy_deadline);
    failed |= test_case("more than ten minutes paused stops the run", long_pause);
    failed |= test_case("all built-ins finish on a pin-driven oven with heat off after peak", built_in_profiles);
    failed |= test_case("matching steps and curve share setpoint, aim, wait, pause and stop", curve_matches_steps);
    failed |= test_case("48-point curve finishes without heat after its last peak or markers", full_curve);
    failed |= test_case("eight 600-second steps finish under the supervisor", longest_steps);
    failed |= test_case("supervisor clamps profile and hold ceilings at start and during runs", supervisor_target_clamp);
    failed |= test_case("curve point editing validates and saves the working slot", curve_point_edits);
    failed |= test_case("preview and result graphs start at the oven's temperature", graph_start);
    failed |= test_case("OK on completion preserves the result until the next press", ok_on_completion);
    failed |= test_case("the preview passes through every segment end", preview_passes_every_segment_end);
    failed |= test_case("25 C is used at start when neither probe is valid", invalid_start);
    failed |= test_case("post-run trace marks a target reached after its segment", late_graph_marker);
    failed |= test_case("missing final peak sample can recover and complete", peak_recovery_completes);
    failed |= test_case("missing final peak sample can recover and stop for lag", peak_recovery_stops);
    failed |= test_case("persistent probe loss at the final peak stops for probes", peak_probes_stay_bad);
    failed |= test_case("manual fan resumes after a hold without blocking heat", forced_fan_during_hold);
    failed |= test_case("hold after hold stop has fresh heat, deadline and ceiling", hold_after_hold_stop);
    failed |= test_case("hold after fault has fresh heat, deadline and ceiling", hold_after_fault);
    failed |= test_case("hold after profile abort has fresh heat, deadline and ceiling", hold_after_abort);
    failed |= test_case("stop acknowledgement clears custom profile edit mode", stop_ack_clears_profile_edit);
    failed |= test_case("a 177 C oven completes with no 215 C marker", missed_single_step_marker);
    failed |= test_case("the trace records targets reached in cool-down, and missed ones", cooldown_markers);
    failed |= test_case("all run buttons, selections and next OK", run_action_matrix);
    failed |= test_case("navigation chords block heat starts and preserve stops", heat_start_chords);
    failed |= test_case("live pixels and sampled aims through pause and wait", live_wait_pause);
    failed |= test_case("the running graph keeps its last time label", live_last_time_label);
    failed |= test_case("steep target and measured jumps span LCD pages", steep_live_pixels);
    failed |= test_case("live and result graphs leave invalid samples blank", measured_graph_gaps);
    failed |= test_case("invalid cold junction leaves a gap and no target hit", invalid_cj_target_marker);
    failed |= test_case("the result screen keeps a ten-minute pause", result_after_pause);
    failed |= test_case("the result screen spans the run's real length", result_spans_the_run);
    failed |= test_case("any fresh key leaves the result screen, a held one does not", result_screen_keys);
    failed |= test_case("cooling summary follows valid samples and updates only the header", cooling_summary);
    failed |= test_case("starting a hold ends the cooling summary", cooling_summary_ends_on_hold);
    failed |= test_case("new runs replace the cooling summary and aborts leave none", cooling_summary_ends_on_run_or_abort);
    failed |= test_case("a stop ends the cooling summary and preserves the completed run", cooling_summary_ends_on_stop);
    failed |= test_case("factory reset clears the cooling summary", cooling_summary_ends_on_factory_reset);
    failed |= test_case("all built-in melt points and valid control samples", builtin_run_summary);
    failed |= test_case("a step held after the peak keeps heat allowed", a_step_held_after_the_peak_keeps_heat);
    failed |= test_case("a rise after the peak keeps heat allowed", a_rise_after_the_peak_keeps_heat);
    failed |= test_case("heat lasts to the last of two steps after the peak that hold or rise",
                        heat_lasts_to_the_last_step_that_holds_or_rises);
    failed |= test_case("a falling tail gets no heat, from a cold or a hot start", a_falling_tail_gets_no_heat);
    failed |= test_case("run summary credits full late control intervals", jittered_run_summary);
    failed |= test_case("hot CJ contributes neither peak nor time to run summary", hot_cj_run_summary);
    failed |= test_case("custom threshold boundaries and C/F run summaries", custom_run_summary);
    failed |= test_case("long run keeps its first point and fits the Fahrenheit header", long_summary);
    failed |= test_case("live history stays even across repeated overflows", evenly_sampled_live_history);
    return failed;
}
