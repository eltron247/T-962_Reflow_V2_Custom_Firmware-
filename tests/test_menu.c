/* MAIN MENU and SELECT PROFILE: what starts heat, where the cursor rests and which profile is loaded. Written for
 * any number of built-ins; tests/test_builtin_count.py also builds it with one more. */
#include "app.h"
#include "control.h"
#include "supervisor.h"
#include "test.h"
#include "screen.h"

static bool active(void) { return profiles_get_status()->active; }
static bool heat(void) { return (GPIOC->ODR & HEAT_CTRL_Pin) != 0U; }

static void advance(uint32_t ms)
{
    host_tick += ms;
    app_task(host_tick);
}

static void cycles(unsigned count)
{
    while (count--)
        advance(250U);
}

/* Both probes at this temperature, with the cold junction at 25 C. */
static void readings(int c_x10)
{
    host_adc[0] = host_adc[2] = (uint16_t)(((c_x10 - 250) * 1000 / 1814 * 4095 + 3299) / 3300);
    host_adc[6] = 1992;
}

static void press(uint16_t pins)
{
    GPIOB->IDR &= ~pins;
    advance(10U);
    advance(20U);
}

static void release(uint16_t pins)
{
    GPIOB->IDR |= pins;
    advance(10U);
    advance(20U);
}

static void tap(uint16_t pin)
{
    press(pin);
    release(pin);
}

static void taps(uint16_t pin, unsigned count)
{
    while (count--)
        tap(pin);
}

static void boot(void)
{
    host_adc_flicker = 1;
    readings(250);
    app_init();
    leave_start_screen(tap);
    cycles(2U);
}

static void chord(void)
{
    press(UP_Pin | DOWN_Pin);
    cycles(6U);
    release(UP_Pin | DOWN_Pin);
}

static const char *name_of(unsigned id) { return profiles_get_by_id(id)->name; }

static bool menu_names(unsigned id)
{
    return menu_profile_row(name_of(id), profiles_marked_untested(id));
}

/* The profile RUN and a serial reflow would start is the one the settings name. */
static void check_loaded(unsigned id)
{
    CHECK(settings_get_last_profile_id() == id);
    CHECK_BYTES(profiles_get_profile(), profiles_get_by_id(id), sizeof(profile_t));
}

/* On SELECT PROFILE, showing the selected profile: browse to id. */
static void browse_to(unsigned id)
{
    unsigned from = settings_get_last_profile_id();
    taps(DOWN_Pin, (id + PROFILE_ID_COUNT - from) % PROFILE_ID_COUNT);
}

/* From MAIN MENU with the cursor on SELECT PROFILE, to MAIN MENU with id selected and the cursor on RUN. */
static void choose(unsigned id)
{
    CHECK(main_menu(MENU_SELECT));
    tap(OK_START_Pin);
    browse_to(id);
    tap(OK_START_Pin);
    if (id >= PROFILE_BUILTIN_COUNT) {
        CHECK(boxes(BOX_USE));
        tap(OK_START_Pin);
    }
    CHECK(main_menu(MENU_RUN));
}

/* On the running page: choose ABORT and take it. */
static void abort_run(void)
{
    if (!run_abort(true))
        tap(DOWN_Pin);
    CHECK(run_abort(true));
    tap(OK_START_Pin);
    CHECK(!active() && !heat());
}

static void browsing_selects_nothing(void)
{
    boot();
    unsigned selected = settings_get_last_profile_id();
    unsigned erases = host_flash_erases, programs = host_flash_programs, on = host_heat_on_writes;
    tap(OK_START_Pin);
    for (unsigned dir = 0; dir < 2U; ++dir) {
        unsigned shown = selected;
        for (unsigned i = 0; i < PROFILE_ID_COUNT; ++i) {
            CHECK(lcd_text(0, 0, name_of(shown), false) && browsing());
            /* A built-in not yet tested is marked inside the graph; a custom profile never is. */
            CHECK(small_text(14, 9, "UNTESTED", false) == profiles_marked_untested(shown));
            CHECK(shown < PROFILE_BUILTIN_COUNT || !profiles_marked_untested(shown));
            check_loaded(selected);
            tap(dir ? UP_Pin : DOWN_Pin);
            shown = (shown + (dir ? PROFILE_ID_COUNT - 1U : 1U)) % PROFILE_ID_COUNT;
        }
        CHECK(shown == selected && lcd_text(0, 0, name_of(selected), false)); /* All the way round. */
    }
    press(DOWN_Pin); /* A held key repeats. */
    cycles(8U);
    release(DOWN_Pin);
    CHECK(!lcd_text(0, 0, name_of(selected), false));
    while (!lcd_text(0, 0, "CUSTOM 1", false))
        tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(boxes(BOX_BACK));
    tap(OK_START_Pin);
    CHECK(browsing() && lcd_text(0, 0, "CUSTOM 1", false));
    check_loaded(selected);
    CHECK(host_flash_erases == erases && host_flash_programs == programs);
    CHECK(host_heat_on_writes == on);
}

static void run_starts_the_named_profile(void)
{
    boot();
    for (unsigned id = 0; id < PROFILE_ID_COUNT; ++id) {
        choose(id);
        check_loaded(id);
        CHECK(menu_names(id));
        CHECK(lcd_text(0, 80, "        ", false)); /* Nothing else in the title row. */
        cycles(2U);
        CHECK(!active());
        tap(OK_START_Pin);
        CHECK(active() && !strcmp(profiles_get_profile()->name, name_of(id)));
        abort_run();
        CHECK(main_menu(MENU_SELECT));
        check_loaded(id);
    }
}

/* The two straight ramps are stored under numbers past the custom slots', not under their places in the list. */
static void a_chosen_ramp_survives_a_restart(void)
{
    static const struct { unsigned id; uint8_t stored; } ramps[] = {
        {PROFILE_BUILTIN_SN63PB37_RAMP, 13U}, {PROFILE_BUILTIN_SAC305_RAMP, 14U}
    };
    for (unsigned i = 0; i < sizeof ramps / sizeof ramps[0]; ++i) {
        boot();
        unsigned programs = host_flash_programs;
        choose(ramps[i].id);
        CHECK(settings_get()->last_profile_id == ramps[i].stored);
        CHECK(host_flash_programs > programs);
        boot(); /* Reads the settings back from flash. */
        CHECK(settings_get()->last_profile_id == ramps[i].stored);
        check_loaded(ramps[i].id);
        CHECK(main_menu(MENU_SELECT) && menu_names(ramps[i].id));
        tap(DOWN_Pin);
        cycles(2U);
        tap(OK_START_Pin);
        CHECK(active() && !strcmp(profiles_get_profile()->name, name_of(ramps[i].id)));
        abort_run();
    }
}

static void a_quick_second_tap_does_not_start(void)
{
    boot();
    unsigned on = host_heat_on_writes;
    choose(PROFILE_BUILTIN_SAC305);
    tap(OK_START_Pin);
    CHECK(!active() && !heat() && host_heat_on_writes == on);
    cycles(2U);
    tap(OK_START_Pin);
    CHECK(active());
}

static void ok_just_let_go_elsewhere_does_not_start(void)
{
    boot();
    taps(UP_Pin, 3U);
    CHECK(main_menu(MENU_ABOUT));
    tap(OK_START_Pin); /* Opens ABOUT. */
    cycles(2U);
    tap(OK_START_Pin); /* And leaves it, onto MAIN MENU. */
    CHECK(main_menu(MENU_ABOUT));
    tap(UP_Pin); /* Round to RUN. */
    CHECK(main_menu(MENU_RUN));
    tap(OK_START_Pin);
    CHECK(!active() && !heat());
    cycles(2U);
    tap(OK_START_Pin);
    CHECK(active());
}

static void a_held_ok_does_not_start(void)
{
    boot();
    tap(OK_START_Pin);
    press(OK_START_Pin); /* Chooses, and stays down. */
    CHECK(main_menu(MENU_RUN));
    cycles(12U);
    CHECK(!active() && !heat());
    release(OK_START_Pin);
    CHECK(!active());
    cycles(2U);
    tap(OK_START_Pin);
    CHECK(active());
}

/* A key repeat runs the cursor over RUN again and again. OK never starts while the key is down. */
static void ok_while_a_key_repeats_does_not_start(void)
{
    for (unsigned dir = 0; dir < 2U; ++dir) {
        boot();
        uint16_t pin = dir ? UP_Pin : DOWN_Pin;
        press(pin);
        unsigned passes_over_run = 0;
        bool was_run = main_menu(MENU_RUN);
        for (unsigned i = 0; i < 200U && passes_over_run < 3U; ++i) {
            if (main_menu(MENU_RUN)) {
                press(OK_START_Pin);
                release(OK_START_Pin);
                CHECK(!active() && !heat());
                passes_over_run += !was_run || i == 0U;
                was_run = true;
            } else if (lcd_text(3U, 0U, "LAST RESET:", false)) {
                /* The cursor had gone on to ABOUT before that OK registered, so OK opened it. */
                release(pin);
                cycles(2U);
                tap(OK_START_Pin);
                CHECK(main_menu(MENU_ABOUT));
                press(pin);
                was_run = false;
            } else {
                was_run = false;
                advance(20U);
            }
        }
        CHECK(passes_over_run == 3U);
        release(pin);
    }
}

static void a_key_held_while_choosing_does_not_move_the_cursor(void)
{
    boot();
    tap(OK_START_Pin);
    press(DOWN_Pin); /* Browses one on, and stays down. */
    press(OK_START_Pin);
    release(OK_START_Pin);
    CHECK(main_menu(MENU_RUN));
    cycles(12U);
    CHECK(main_menu(MENU_RUN) && !active());
    release(DOWN_Pin);
}

static void short_first_slot(void)
{
    profiles_select_slot(0U);
    while (profiles_get_profile()->count > 1U)
        CHECK(profiles_delete_step(profiles_get_profile()->count - 1U));
    CHECK(profiles_set_step(0U, 1700U, 5U));
    CHECK(profiles_save() != STORAGE_SAVE_FAILED);
    profiles_select_id(settings_get_last_profile_id());
}

static void cursor_leaves_run_after_power_on_and_results(void)
{
    boot();
    CHECK(main_menu(MENU_SELECT));
    choose(PROFILE_BUILTIN_LOWTEMP);
    boot();
    CHECK(main_menu(MENU_SELECT) && menu_names(PROFILE_BUILTIN_LOWTEMP));
    check_loaded(PROFILE_BUILTIN_LOWTEMP);

    short_first_slot();
    readings(1380);
    cycles(8U);
    choose(PROFILE_BUILTIN_COUNT);
    cycles(2U);
    tap(OK_START_Pin);
    CHECK(active());
    for (unsigned i = 0; active(); ++i) {
        CHECK(i < 1000U);
        cycles(1U);
    }
    CHECK(profiles_get_status()->completed && lcd_text(0, 0, "PK", false));
    press(DOWN_Pin); /* A fresh key leaves the result screen; held on, it moves nothing and opens nothing. */
    CHECK(main_menu(MENU_SELECT));
    press(OK_START_Pin);
    release(OK_START_Pin);
    CHECK(lcd_text(0, 0, name_of(PROFILE_BUILTIN_COUNT), false)); /* A fresh OK then opens SELECT PROFILE. */
    cycles(12U);
    CHECK(lcd_text(0, 0, name_of(PROFILE_BUILTIN_COUNT), false));
    release(DOWN_Pin);
}

/* The result screen's side column: ACT and its unit where the run screen has them, the value under it, and the OK
 * MENU box whole. */
static bool result_shows(const char *unit, const char *value)
{
    return lcd_text(0, 0, "PK", false) && small_text(109, 17, unit, false) && lcd_text(3, 110, value, false) &&
           side_box(49, 63, true);
}

/* Cycles until the screen shows this, the readings' filter having to catch up. */
static void until_result_shows(const char *unit, const char *value)
{
    for (unsigned i = 0; !result_shows(unit, value); ++i) {
        if (i >= 200U) /* Stops a hang: the simulated clock runs on whether or not the screen ever comes to it. */
            fprintf(stderr, "waiting for the result screen to show %s \"%s\"\n", unit, value);
        CHECK(i < 200U && supervisor_stop()->cause == STOP_NONE);
        cycles(1U);
    }
}

/* The graph's columns, without the name row. */
static void copy_graph(uint8_t graph[7][107])
{
    for (unsigned page = 1; page < 8U; ++page)
        memcpy(graph[page - 1U], host_lcd[page], 107U);
}

static void the_result_screen_follows_the_oven(void)
{
    static uint8_t before[7][107], after[7][107];
    boot();
    short_first_slot();
    readings(1380);
    cycles(8U);
    choose(PROFILE_BUILTIN_COUNT);
    cycles(2U);
    tap(OK_START_Pin);
    for (unsigned i = 0; active(); ++i) {
        CHECK(i < 1000U);
        cycles(1U);
    }
    CHECK(profiles_get_status()->completed);
    until_result_shows("ACT C", "138");
    copy_graph(before);
    readings(900);
    until_result_shows("ACT C", " 90");
    readings(450);
    until_result_shows("ACT C", " 45");
    copy_graph(after);
    CHECK_BYTES(after, before, sizeof before);

    /* One sample that cannot be read, of either probe or of the cold junction. */
    static const unsigned channels[] = {0U, 2U, 6U};
    for (unsigned i = 0; i < 3U; ++i) {
        host_adc_fail[channels[i]] = 1;
        cycles(1U);
        CHECK(supervisor_stop()->cause == STOP_NONE && result_shows("ACT C", " --"));
        host_adc_fail[channels[i]] = 0;
        until_result_shows("ACT C", " 45");
    }

    settings_set_display_units_f(1);
    app_refresh_settings_display();
    until_result_shows("ACT F", "113");
    readings(300);
    until_result_shows("ACT F", " 86");
}

static void cursor_leaves_run_after_abort(void)
{
    boot();
    choose(PROFILE_BUILTIN_SAC305);
    cycles(2U);
    tap(OK_START_Pin);
    CHECK(active() && run_pause("PAUSE", true));
    press(UP_Pin); /* Chooses ABORT, and stays down through the OK that takes it. */
    CHECK(run_abort(true));
    press(OK_START_Pin);
    CHECK(!active() && !heat() && main_menu(MENU_SELECT));
    release(OK_START_Pin);
    cycles(12U);
    CHECK(main_menu(MENU_SELECT));
    release(UP_Pin);
}

static void cursor_leaves_run_after_a_latched_stop(void)
{
    boot();
    choose(PROFILE_BUILTIN_SAC305);
    host_adc_fail[6] = 1;
    for (unsigned i = 0; supervisor_stop()->cause == STOP_NONE; ++i) {
        CHECK(i < 100U);
        cycles(1U);
    }
    host_adc_fail[6] = 0;
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        CHECK(i < 100U);
        cycles(1U);
    }
    press(DOWN_Pin);
    press(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE && main_menu(MENU_SELECT));
    release(OK_START_Pin);
    cycles(12U);
    CHECK(main_menu(MENU_SELECT) && !active() && !heat());
    release(DOWN_Pin);
}

static void cursor_leaves_run_after_a_hold_and_setup(void)
{
    boot();
    choose(PROFILE_BUILTIN_SAC305);
    tap(UP_Pin);
    tap(UP_Pin); /* BAKE. */
    tap(OK_START_Pin);
    taps(DOWN_Pin, 2U);
    cycles(2U);
    tap(OK_START_Pin); /* START HOLD. */
    CHECK(app_get_status()->control_enabled);
    tap(OK_START_Pin); /* STOP HOLD, then BACK. */
    tap(OK_START_Pin);
    CHECK(main_menu(MENU_SELECT) && !heat());

    tap(DOWN_Pin);
    CHECK(main_menu(MENU_RUN));
    chord(); /* UP and DOWN together open nothing. */
    CHECK(main_menu(MENU_RUN));
    taps(UP_Pin, 3U);
    CHECK(main_menu(MENU_SETUP));
    tap(OK_START_Pin);
    CHECK(setup_selected(SET_UNITS));
    chord();
    CHECK(setup_selected(SET_UNITS));
    tap(UP_Pin);
    tap(OK_START_Pin); /* BACK. */
    CHECK(main_menu(MENU_SETUP) && !heat());
}

enum { BY_BACK, BY_STOP, WAYS_OUT };

static void leaving_the_editor_keeps_the_selection_loaded(void)
{
    for (unsigned way = BY_BACK; way < WAYS_OUT; ++way) {
        boot();
        unsigned id = PROFILE_BUILTIN_COUNT + 1U + way; /* A slot nothing has used in this process. */
        tap(OK_START_Pin);
        browse_to(id);
        tap(OK_START_Pin);
        tap(DOWN_Pin);
        tap(OK_START_Pin); /* EDIT selects it. */
        check_loaded(id);
        tap(DOWN_Pin);
        tap(OK_START_Pin);
        tap(UP_Pin); /* A change that is not yet saved. */
        CHECK(profiles_get_profile()->values[0] != profiles_get_by_id(id)->values[0]);
        if (way == BY_BACK) {
            tap(OK_START_Pin); /* Saved. */
            tap(UP_Pin);
            tap(UP_Pin); /* POINT, round to BACK. */
            tap(OK_START_Pin);
            CHECK(browsing() && lcd_text(0, 0, name_of(id), false));
        } else {
            host_adc_fail[6] = 1;
            for (unsigned i = 0; supervisor_stop()->cause == STOP_NONE; ++i) {
                CHECK(i < 100U);
                cycles(1U);
            }
            host_adc_fail[6] = 0;
            for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
                CHECK(i < 100U);
                cycles(1U);
            }
            tap(OK_START_Pin);
            CHECK(main_menu(MENU_SELECT) && menu_names(id));
        }
        check_loaded(id);
    }
}

/* Power-on with these reset flags, the start screen still to come. */
static void power_on(uint32_t reset)
{
    host_adc_flicker = 1;
    readings(250);
    RCC->CSR = reset;
    app_init();
}

static bool start_up(void)
{
    return start_screen() && lcd_text(4U, 33U, "V1.0 RC", false) && lcd_text(5U, 33U, "UNKNOWN", false) &&
           side_box(49U, 63U, true) && small_text(115U, 51U, "OK", true) && small_text(111U, 57U, "MENU", true);
}

static void start_screen_leaves_by_itself(void)
{
    power_on(0U);
    CHECK(start_up());
    uint32_t shown = host_tick;
    while (start_screen()) {
        CHECK(!heat() && supervisor_stop()->cause == STOP_NONE);
        advance(10U);
    }
    /* How long it stays is the requirement: about two seconds. */
    CHECK(host_tick - shown >= 1900U && host_tick - shown <= 2100U);
    CHECK(main_menu(MENU_SELECT) && !heat());
}

/* Whatever key, however long it stays down, it only leaves the start screen. */
static void a_key_only_leaves_the_start_screen(void)
{
    static const uint16_t keys[] = {UP_Pin, DOWN_Pin, OK_START_Pin, UP_Pin | DOWN_Pin, OK_START_Pin | DOWN_Pin};
    for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; ++i) {
        power_on(0U);
        unsigned on = host_heat_on_writes;
        CHECK(start_up());
        press(keys[i]);
        if (i == 3U) {
            release(keys[i]); /* UP and DOWN together do nothing anywhere. */
            CHECK(start_up() || main_menu(MENU_SELECT));
            continue;
        }
        CHECK(main_menu(MENU_SELECT));
        cycles(12U); /* Held past every repeat and guard. */
        CHECK(main_menu(MENU_SELECT));
        release(keys[i]);
        cycles(2U);
        CHECK(main_menu(MENU_SELECT) && !active() && !heat() && host_heat_on_writes == on);
        tap(DOWN_Pin); /* The keys work from here. */
        CHECK(main_menu(MENU_RUN));
    }
}

static void a_stop_takes_the_start_screen(void)
{
    power_on(RCC_CSR_IWDGRSTF); /* A watchdog reset boots into its stop. */
    CHECK(supervisor_stop()->cause == STOP_WATCHDOG && !start_screen());
    advance(10U);
    CHECK(lcd_text(0, 0, "STOP", false) && !heat());
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        CHECK(i < 100U);
        cycles(1U);
    }
    tap(OK_START_Pin);
    CHECK(main_menu(MENU_SELECT) && !heat());

    power_on(0U); /* And one that latches while it is up. */
    CHECK(start_screen());
    host_adc_fail[6] = 1;
    for (unsigned i = 0; supervisor_stop()->cause == STOP_NONE; ++i) {
        CHECK(i < 100U);
        advance(250U);
    }
    CHECK(lcd_text(0, 0, "STOP", false) && !heat());
    host_adc_fail[6] = 0;
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        CHECK(i < 100U);
        cycles(1U);
    }
    tap(OK_START_Pin);
    CHECK(main_menu(MENU_SELECT) && !heat());
}

/* This row of the display holds this text from its left edge and nothing else. */
static bool row_is(unsigned page, const char *text)
{
    if (!lcd_text(page, 0U, text, false))
        return false;
    for (unsigned x = 6U * (unsigned)strlen(text); x < 128U; ++x)
        if (host_lcd[page][x])
            return false;
    return true;
}

static bool stop_screen(const char *cause, const char *side, const char *state)
{
    return row_is(0U, "STOP") && row_is(1U, "") && row_is(2U, cause) && row_is(3U, "") && row_is(4U, side) &&
           row_is(5U, "") && row_is(6U, state) && row_is(7U, "");
}

/* SAC305 running, its probes' codes holding still unless the test says otherwise. */
static void running(void)
{
    host_model_lost_off = 1; /* These readings do not follow the heat. */
    boot();
    choose(PROFILE_BUILTIN_SAC305);
    cycles(2U);
    tap(OK_START_Pin);
    CHECK(active());
}

static void until_stopped(stop_cause_t cause, stop_side_t side)
{
    for (unsigned i = 0; supervisor_stop()->cause == STOP_NONE; ++i) {
        CHECK(i < 1000U); /* Only stops a hung test. */
        cycles(1U);
    }
    CHECK(supervisor_stop()->cause == cause && supervisor_stop()->side == side);
    CHECK(!active() && !heat());
}

static void until_ready(void)
{
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        CHECK(i < 1000U); /* Only stops a hung test. */
        cycles(1U);
    }
}

static void frozen_probes_say_what_the_stop_waits_for(void)
{
    running();
    host_adc_flicker = 0;
    until_stopped(STOP_PROBE, SIDE_BOTH);
    CHECK(!supervisor_stop()->ready);
    CHECK(stop_screen("SENSOR FAULT", "BOTH FROZEN", "WAIT FOR A CHANGE"));
    for (unsigned i = 0; i < 3U; ++i) { /* OK does nothing until a reading has changed. */
        cycles(2U);
        tap(OK_START_Pin);
        CHECK(supervisor_stop()->cause == STOP_PROBE && !active() && !heat());
        CHECK(stop_screen("SENSOR FAULT", "BOTH FROZEN", "WAIT FOR A CHANGE"));
    }
    ++host_adc[0]; /* One probe moves by a code. */
    until_ready();
    cycles(1U);
    CHECK(stop_screen("SENSOR FAULT", "BOTH FROZEN", "PRESS OK"));
    tap(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE && main_menu(MENU_SELECT) && !active() && !heat());
    cycles(2U);
    tap(OK_START_Pin);
    CHECK(browsing() && !active() && !heat());
}

/* Every other stop reads as before: one probe that failed names its side, and another stop of both sides says BOTH. */
static void other_stops_read_as_before(void)
{
    running();
    host_adc_fail[0] = 1;
    until_stopped(STOP_PROBE, SIDE_LEFT);
    CHECK(!supervisor_stop()->ready);
    CHECK(stop_screen("SENSOR FAULT", "LEFT", "CAUSE STILL PRESENT"));
    host_adc_fail[0] = 0;
    until_ready();
    cycles(1U);
    CHECK(stop_screen("SENSOR FAULT", "LEFT", "PRESS OK"));
    tap(OK_START_Pin);

    /* A hold, warm enough that the hotter side stays under the highest temperature asked for: then the right
     * reads 65 C above the left. */
    readings(950);
    cycles(8U);
    app_adjust_hold_target_c_x10(450);
    app_toggle_heat_force(host_tick);
    cycles(2U);
    CHECK(app_get_status()->control_enabled);
    readings(900);
    uint16_t right = host_adc[2];
    readings(250);
    host_adc[2] = right;
    until_stopped(STOP_DISAGREE, SIDE_BOTH);
    CHECK(!supervisor_stop()->ready);
    CHECK(stop_screen("SIDES DISAGREE", "BOTH", "CAUSE STILL PRESENT"));
}

static void open_about(uint32_t reset)
{
    power_on(reset);
    leave_start_screen(tap);
    taps(UP_Pin, 3U);
    CHECK(main_menu(MENU_ABOUT));
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "T-962 V2 FIRMWARE", false) && lcd_text(1U, 0U, "V1.0 RC", false) &&
          lcd_text(2U, 0U, "UNKNOWN", false) && lcd_text(3U, 0U, "LAST RESET:", false));
    CHECK(small_text(0U, 51U, "SEE LICENSE, NOTICE", false));
    CHECK(side_box(49U, 63U, true) && small_text(115U, 51U, "OK", true) && small_text(111U, 57U, "MENU", true));
}

static bool row_blank(unsigned first, unsigned last)
{
    for (unsigned y = first; y <= last; ++y)
        for (unsigned x = 0U; x < 108U; ++x)
            if (lcd_pixel(x, y))
                return false;
    return true;
}

static void about_names_the_firmware_and_the_last_reset(void)
{
    open_about(RCC_CSR_PORRSTF | RCC_CSR_PINRSTF);
    CHECK(small_text(0U, 32U, "POWER-ON", false) && small_text(36U, 32U, "PIN", false));
    CHECK(row_blank(38U, 50U) && row_blank(57U, 63U)); /* A full-size chip saves, so nothing about saving. */

    open_about(RCC_CSR_PINRSTF | RCC_CSR_SFTRSTF);
    CHECK(small_text(0U, 32U, "PIN", false) && small_text(16U, 32U, "SOFTWARE", false));

    host_flash_size_kb = 64U;
    open_about(RCC_CSR_PINRSTF);
    CHECK(small_text(0U, 32U, "PIN", false));
    CHECK(small_text(0U, 58U, "NOT SAVED: 64KB FLASH", false));
}

static void any_key_leaves_about_and_does_nothing_else(void)
{
    static const uint16_t keys[] = {UP_Pin, DOWN_Pin, OK_START_Pin};
    for (unsigned i = 0; i < 3U; ++i) {
        open_about(RCC_CSR_PINRSTF);
        unsigned on = host_heat_on_writes;
        cycles(12U);
        CHECK(lcd_text(3U, 0U, "LAST RESET:", false)); /* It waits for a key. */
        press(keys[i]);
        CHECK(main_menu(MENU_ABOUT));
        cycles(12U);
        release(keys[i]);
        cycles(2U);
        CHECK(main_menu(MENU_ABOUT) && !active() && !heat() && host_heat_on_writes == on);
    }
}

/* BAKE/MANUAL MODE's TIMER row: this text and nothing after it, up to the side column. */
static bool timer_row(const char *text)
{
    for (unsigned x = 6U * (unsigned)strlen(text); x < 108U; ++x)
        if (host_lcd[2][x] != 0U)
            return false;
    return lcd_text(2U, 0U, text, false);
}

/* A serial line, with every reply taken. */
static void send(const char *line)
{
    for (; *line; ++line)
        host_usart_receive((uint8_t)*line, USART_SR_RXNE);
    for (unsigned i = 0; i < 20U; ++i) {
        advance(10U);
        while (host_usart_step() >= 0) {}
    }
}

/* MAIN MENU, with the setpoint at 100 C and the panel's timer at this many minutes. */
static void boot_to_bake(unsigned minutes)
{
    boot();
    host_model_lost_off = 1; /* The readings jump: no oven does that. */
    settings_set_hold_target_c_x10(1000);
    settings_set_bake_minutes((int)minutes);
    send("\n"); /* A serial start needs a line ending first. */
}

/* A timed hold warms up until the oven reaches the setpoint, and only then counts down. */
static void until_counting(void)
{
    readings(1000);
    for (unsigned i = 0; app_get_status()->bake_warming_up; ++i) {
        CHECK(i < 1000U); /* Only stops a hung test. */
        cycles(1U);
    }
    CHECK(app_get_status()->bake_remaining_s != 0U);
    cycles(2U);
    CHECK(lcd_text(3U, 0U, "LEFT ", false));
}

static void a_panel_bake_shows_its_timer(void)
{
    boot_to_bake(30U);
    tap(UP_Pin);
    tap(OK_START_Pin); /* BAKE/MANUAL MODE. */
    taps(DOWN_Pin, 2U);
    cycles(2U);
    tap(OK_START_Pin);
    cycles(2U);
    CHECK(control_get_status()->enabled && app_get_status()->bake_warming_up);
    CHECK(lcd_text(3U, 0U, "WARMING UP", false) && timer_row("TIMER 30 MIN"));
    settings_set_bake_minutes(5); /* The setting moves under the run: the run keeps its own. */
    cycles(2U);
    CHECK(timer_row("TIMER 30 MIN"));
    until_counting();
    CHECK(timer_row("TIMER 30 MIN"));
    tap(OK_START_Pin); /* STOP. */
    cycles(2U);
    CHECK(!control_get_status()->enabled && timer_row("TIMER 5 MIN")); /* Idle: the panel's setting. */
}

static void an_untimed_serial_bake_shows_no_timer(void)
{
    boot_to_bake(10U);
    send("bake 100\n");
    CHECK(control_get_status()->enabled && bake_running() && !app_get_status()->bake_warming_up);
    CHECK(timer_row("TIMER OFF"));
    readings(1000); /* An untimed hold never warms up: before the setpoint and at it. */
    cycles(8U);
    CHECK(control_get_status()->enabled && timer_row("TIMER OFF") && lcd_text(3U, 0U, "HOLD ACTIVE", false));
    send("stop\n");
    CHECK(!control_get_status()->enabled && timer_row("TIMER 10 MIN"));
}

static void a_serial_bake_of_90_s_shows_its_own_timer(void)
{
    boot_to_bake(10U);
    send("bake 100 90\n");
    CHECK(control_get_status()->enabled && app_get_status()->bake_warming_up);
    CHECK(lcd_text(3U, 0U, "WARMING UP", false) && timer_row("TIMER 00:01:30"));
    until_counting();
    CHECK(timer_row("TIMER 00:01:30") && lcd_text(3U, 0U, "LEFT 00:01:", false));
    for (unsigned i = 0; control_get_status()->enabled; ++i) {
        CHECK(i < 1000U && timer_row("TIMER 00:01:30"));
        cycles(1U);
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
    cycles(2U);
    CHECK(timer_row("TIMER 10 MIN"));
}

static void serial_bake_timers_read_as_minutes_or_as_a_clock(void)
{
    static const struct { const char *command, *shown; } cases[] = {
        {"bake 100 60\n", "TIMER 1 MIN"},
        {"bake 100 43200\n", "TIMER 720 MIN"},
        {"bake 100 59\n", "TIMER 00:00:59"},
        {"bake 100 3690\n", "TIMER 01:01:30"},
        {"bake 100 43199\n", "TIMER 11:59:59"},
    };
    boot_to_bake(0U);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        send(cases[i].command);
        CHECK(control_get_status()->enabled && timer_row(cases[i].shown));
        send("stop\n");
        CHECK(!control_get_status()->enabled && timer_row("TIMER OFF"));
    }
}

int main(void)
{
    int failed = test_case("browsing SELECT PROFILE shows every profile and selects nothing",
                           browsing_selects_nothing);
    failed |= test_case("every profile chosen is the one MAIN MENU names and RUN starts",
                        run_starts_the_named_profile);
    failed |= test_case("a ramp chosen on SELECT PROFILE is stored as 13 or 14 and survives a restart",
                        a_chosen_ramp_survives_a_restart);
    failed |= test_case("a quick second tap on a profile does not start it", a_quick_second_tap_does_not_start);
    failed |= test_case("RUN waits after an OK let go elsewhere on MAIN MENU",
                        ok_just_let_go_elsewhere_does_not_start);
    failed |= test_case("an OK held from SELECT PROFILE does not start", a_held_ok_does_not_start);
    failed |= test_case("OK while a held key repeats over RUN does not start",
                        ok_while_a_key_repeats_does_not_start);
    failed |= test_case("a key held while choosing does not move the cursor",
                        a_key_held_while_choosing_does_not_move_the_cursor);
    failed |= test_case("the cursor is on SELECT PROFILE after power-on and a result screen",
                        cursor_leaves_run_after_power_on_and_results);
    failed |= test_case("the result screen keeps showing the oven's temperature as it cools",
                        the_result_screen_follows_the_oven);
    failed |= test_case("the cursor is on SELECT PROFILE after ABORT", cursor_leaves_run_after_abort);
    failed |= test_case("the cursor is on SELECT PROFILE after a latched stop",
                        cursor_leaves_run_after_a_latched_stop);
    failed |= test_case("the cursor is not on RUN after a hold or SETUP, and UP+DOWN opens nothing",
                        cursor_leaves_run_after_a_hold_and_setup);
    failed |= test_case("BACK and a stop leave the editor with the selection loaded",
                        leaving_the_editor_keeps_the_selection_loaded);
    failed |= test_case("the start screen shows the firmware and leaves by itself for SELECT PROFILE",
                        start_screen_leaves_by_itself);
    failed |= test_case("a key only leaves the start screen", a_key_only_leaves_the_start_screen);
    failed |= test_case("a latched stop shows instead of the start screen and over it", a_stop_takes_the_start_screen);
    failed |= test_case("frozen probes show BOTH FROZEN, wait for a change and refuse OK until one",
                        frozen_probes_say_what_the_stop_waits_for);
    failed |= test_case("other stops show their side and CAUSE STILL PRESENT as before", other_stops_read_as_before);
    failed |= test_case("ABOUT names the firmware, the last reset and why nothing is saved",
                        about_names_the_firmware_and_the_last_reset);
    failed |= test_case("any key leaves ABOUT and does nothing else", any_key_leaves_about_and_does_nothing_else);
    failed |= test_case("a panel bake shows the running bake's timer", a_panel_bake_shows_its_timer);
    failed |= test_case("an untimed serial bake shows TIMER OFF", an_untimed_serial_bake_shows_no_timer);
    failed |= test_case("a 90 s serial bake shows its own timer", a_serial_bake_of_90_s_shows_its_own_timer);
    failed |= test_case("a serial bake's timer reads as minutes or a clock",
                        serial_bake_timers_read_as_minutes_or_as_a_clock);
    return failed;
}
