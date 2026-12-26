/* Screenshot tool, not a test. It runs the real firmware on the simulated pins, ADC and flash, drives it through
 * the real button and serial paths, and writes what the LCD driver latched. tests/host/screens.py makes the PNGs.
 * Each output record is a 64-byte name and the 8 pages of 128 columns. Time is the simulated tick. */
#include "app.h"
#include "profiles.h"
#include "storage.h"
#include "sensors.h"
#include "settings.h"
#include "supervisor.h"
#include "tune.h"
#include "tunes.h"
#include "../plant.h"
#include "../tune_ovens.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define NEED(expr) do { if (!(expr)) { \
    fprintf(stderr, "screens: %s:%d: %s (screen %s)\n", __FILE__, __LINE__, #expr, scene); \
    _exit(1); \
} } while (0)

static int out;
static const char *scene = "";
static bool fahrenheit;
static int oven_mc; /* The simulated oven, thousandths of a degree C. */

static void shot(const char *name)
{
    static struct { char name[64]; uint8_t lcd[8][128]; } record;
    memset(&record, 0, sizeof record);
    snprintf(record.name, sizeof record.name, "%s%s", name, fahrenheit ? " F" : "");
    memcpy(record.lcd, host_lcd, sizeof record.lcd);
    /* A scene that ran into a stop would picture the stop screen under another name. */
    NEED(supervisor_stop()->cause == STOP_NONE || !strncmp(scene, "latched stop", 12U));
    NEED(write(out, &record, sizeof record) == (ssize_t)sizeof record);
}

static void step(uint32_t ms)
{
    host_tick += ms;
    app_task(host_tick);
}

static void cycles(unsigned count)
{
    while (count--)
        step(250U);
}

static void button(uint16_t pins, bool pressed)
{
    if (pressed)
        GPIOB->IDR &= ~pins;
    else
        GPIOB->IDR |= pins;
    for (unsigned i = 0; i < 4; ++i)
        step(10U);
}

static void tap(uint16_t pins)
{
    button(pins, true);
    button(pins, false);
}

static void taps(uint16_t pins, unsigned count)
{
    while (count--)
        tap(pins);
}

/* Both probes at this temperature, with the cold junction at 25 C. */
static void readings(int c_x10)
{
    host_adc[0] = host_adc[2] = (uint16_t)(((c_x10 - 250) * 1000 / 1814 * 4095 + 3299) / 3300);
    host_adc[6] = 1992;
}

/* Heat warms this oven and the fan cools it. It has no thermal lag. */
static void oven(unsigned count)
{
    while (count--) {
        bool heat = (GPIOC->ODR & HEAT_CTRL_Pin) != 0U;
        bool fan = (GPIOC->ODR & FAN_CTRL_Pin) != 0U;
        oven_mc += (heat ? 2800 : fan ? -2400 : -300) / 4;
        if (oven_mc < 25000)
            oven_mc = 25000;
        readings(oven_mc / 100);
        step(250U);
    }
}

/* Power-on; the start screen is up. */
static void power_on(int c_x10)
{
    host_adc_flicker = 1;
    host_model_lost_off = 1;
    readings(c_x10);
    oven_mc = c_x10 * 100;
    app_init();
    if (fahrenheit) {
        settings_set_display_units_f(1);
        app_refresh_settings_display();
    }
}

static void boot_at(int c_x10)
{
    power_on(c_x10);
    cycles(2);
    tap(UP_Pin); /* Past the start screen. */
    cycles(2);
}

static void boot(void) { boot_at(250); }

/* The main menu's rows are ABOUT, SETUP, BAKE, SELECT PROFILE and RUN; the cursor starts on SELECT PROFILE. */
static void choose_setup(void) { taps(UP_Pin, 2); tap(OK_START_Pin); }
static void open_bake(void) { tap(UP_Pin); tap(OK_START_Pin); }

static void serial_line(const char *line)
{
    for (; *line; ++line) {
        host_usart_receive((uint8_t)*line, USART_SR_RXNE);
        if (*line == '\n')
            cycles(2);
    }
}

/* A profile of 48 points and an 18 character name, in the last custom slot. */
static void seed_long_curve(void)
{
    static profile_t curve = {.name = "LEAD FREE REV 12AB", .kind = PROFILE_CURVE, .count = 48U};
    for (unsigned i = 0; i < curve.count; ++i)
        curve.values[i] = (uint16_t)(i < 12 ? 30 + i * 10 : i < 24 ? 150 + (i - 12) * 2 :
                                     i < 34 ? 172 + (i - 23) * 8 : i < 37 ? 252 : 252 - (i - 36) * 17);
    NEED(profiles_replace_slot(7U, &curve) != STORAGE_SAVE_FAILED);
}

/* Eight steps of ten minutes at the highest target: the longest run and the widest numbers. */
static void seed_longest(void)
{
    static profile_t longest = {.name = "LONGEST AND HOTTER", .kind = PROFILE_STEPS, .count = 8U};
    for (unsigned i = 0; i < longest.count; ++i) {
        longest.values[2 * i] = 2600U;
        longest.values[2 * i + 1] = 600U;
    }
    NEED(profiles_replace_slot(7U, &longest) != STORAGE_SAVE_FAILED);
}

/* From the main menu, choose slot 8 (the id before SN63PB37's, counting round). */
static void use_slot_8(void)
{
    tap(OK_START_Pin);
    taps(UP_Pin, 3);
    tap(OK_START_Pin);
    tap(OK_START_Pin); /* USE */
}

static void main_menu(void)
{
    boot();
    shot("main menu, cursor on SELECT, built-in");
    tap(DOWN_Pin);
    shot("main menu, cursor on RUN, built-in");
}

static void main_menu_custom(void)
{
    boot();
    seed_long_curve();
    use_slot_8();
    shot("main menu, cursor on RUN, long custom name");
    tap(UP_Pin);
    shot("main menu, cursor on SELECT, long custom name");
}

static void main_menu_extremes(void)
{
    boot_at(2799);
    shot("main menu, hottest");
    /* A cold junction near -20 C with the probes barely above it: the widest negative temperature line. */
    host_adc[0] = host_adc[2] = 5U;
    host_adc[6] = 3820U;
    sensors_filter_reset();
    cycles(8);
    NEED(app_get_status()->temps.oven_avg_valid && app_get_status()->temps.oven_avg_c_x10 < -100 &&
         supervisor_stop()->cause == STOP_NONE);
    shot("main menu, below zero");
}

static void main_menu_fault(void)
{
    boot();
    host_adc_fail[0] = host_adc_fail[2] = 1;
    cycles(2);
    NEED(!app_get_status()->temps.oven_avg_valid && supervisor_stop()->cause == STOP_NONE);
    shot("main menu, temperature fault");
}

static void select_builtin(void)
{
    boot();
    tap(OK_START_Pin);
    shot("select profile, built-in");
}

static void select_custom(void)
{
    boot();
    seed_long_curve();
    tap(OK_START_Pin);
    taps(UP_Pin, 3);
    shot("select profile, custom 48 points");
    tap(OK_START_Pin);
    shot("select profile, USE EDIT BACK");
    tap(DOWN_Pin);
    shot("select profile, EDIT chosen");
    tap(OK_START_Pin);
    shot("editor, point");
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("editor, temperature entered");
}

static void select_empty_and_longest(void)
{
    boot();
    tap(OK_START_Pin);
    taps(DOWN_Pin, 3);
    shot("select profile, empty custom slot");
    seed_longest();
    taps(DOWN_Pin, 7);
    shot("select profile, 80 minute steps");
}

static void run_and_results(void)
{
    boot();
    tap(DOWN_Pin);
    cycles(2);
    tap(OK_START_Pin);
    NEED(profiles_get_status()->active);
    cycles(2);
    NEED(profiles_get_status()->preheating);
    shot("run, preheating");
    oven(160);
    NEED(profiles_get_status()->active && !profiles_get_status()->preheating);
    NEED(profiles_can_pause(host_tick));
    shot("run, mid-run with PAUSE");
    tap(OK_START_Pin);
    NEED(profiles_get_status()->paused);
    cycles(2);
    shot("run, paused");
    cycles(4);
    tap(OK_START_Pin);
    NEED(!profiles_get_status()->paused);
    for (unsigned i = 0; profiles_can_pause(host_tick); ++i) {
        oven(1);
        NEED(i < 4000 && profiles_get_status()->active);
    }
    cycles(2);
    shot("run, PAUSE not offered");
    for (unsigned i = 0; profiles_get_status()->active; ++i) {
        oven(1);
        NEED(i < 4000 && supervisor_stop()->cause == STOP_NONE);
    }
    cycles(2);
    shot("result");
}

static void run_extremes(void)
{
    boot_at(2799);
    seed_longest();
    use_slot_8();
    cycles(2);
    tap(OK_START_Pin);
    NEED(profiles_get_status()->active);
    cycles(2);
    NEED(supervisor_stop()->cause == STOP_NONE);
    shot("run, hot oven, 80 minutes left");
}

static void run_paused_long(void)
{
    boot();
    seed_longest();
    use_slot_8();
    cycles(2);
    tap(OK_START_Pin);
    NEED(profiles_get_status()->active);
    oven(200);
    NEED(profiles_can_pause(host_tick));
    tap(OK_START_Pin);
    NEED(profiles_get_status()->paused);
    cycles(2);
    shot("run, paused, long profile");
}

static void start_screen(void)
{
    power_on(250);
    step(10U);
    shot("start");
}

static void about(void)
{
    boot();
    taps(UP_Pin, 3);
    tap(OK_START_Pin);
    shot("about");
}

/* The longest last-reset line, and the line a small flash adds. */
static void about_longest(void)
{
    host_flash_size_kb = 64U;
    RCC->CSR = RCC_CSR_PORRSTF | RCC_CSR_PINRSTF | RCC_CSR_SFTRSTF | RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF |
               RCC_CSR_LPWRRSTF;
    boot();
    /* A watchdog reset boots into its stop; acknowledge it. */
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        NEED(i < 100U);
        cycles(1);
    }
    tap(OK_START_Pin);
    NEED(supervisor_stop()->cause == STOP_NONE);
    taps(UP_Pin, 3);
    tap(OK_START_Pin);
    shot("about, small flash and many reset flags");
}

/* Every SETUP value at both ends, selected and being edited. */
static void setup_values(unsigned high)
{
    boot_at(high ? 1800 : 250); /* Probes that the largest gain and offset keep below the over-temperature stop. */
    settings_set_profile_fan_duty_percent(high ? 100U : 0U);
    settings_set_case_fan_cj_setpoint_c_x10(high ? 700 : 200);
    settings_set_left_calibration(high ? 1200 : 800, high ? 200 : -200);
    settings_set_right_calibration(high ? 1200 : 800, high ? 200 : -200);
    settings_set_unified_offset_c_x10(high ? 300 : -300);
    settings_set_control_deadband_c_x10(high ? 300 : 5);
    settings_set_graph_temp_scale_extra_percent(high ? 100U : 0U);
    settings_set_finish_beep(high ? SETTINGS_BEEP_MAX_DS : SETTINGS_BEEP_DEFAULT);
    static const uint32_t widest[HEAT_CONSTANTS] = {45000000U, 40000000U, 5500000U, 15000U, 600000U};
    if (high)
        NEED(settings_set_heat_model(widest));
    app_refresh_settings_display();
    choose_setup();
    static const char *const rows[] = {
        "units", "finish beep", "profile fan", "case fan", "left gain", "left offset", "right gain", "right offset",
        "unified offset", "fan deadband", "graph temp", "auto tune", "heater model", "manual fan", "diagnostics",
        "factory reset", "back"
    };
    for (unsigned row = 0; row < sizeof rows / sizeof rows[0]; ++row) {
        char name[64];
        cycles(2);
        snprintf(name, sizeof name, "setup %s, %s", high ? "max" : "min", rows[row]);
        shot(name);
        if (row < 11U) {
            tap(OK_START_Pin);
            cycles(2);
            snprintf(name, sizeof name, "setup %s, %s edited", high ? "max" : "min", rows[row]);
            shot(name);
            tap(OK_START_Pin);
            cycles(2);
        }
        if (row == 13U) { /* MANUAL FAN. */
            tap(OK_START_Pin);
            cycles(2);
            snprintf(name, sizeof name, "setup %s, %s on", high ? "max" : "min", rows[row]);
            shot(name);
            tap(OK_START_Pin);
        }
        tap(DOWN_Pin);
    }
}

static void setup_low(void) { setup_values(0U); }
static void setup_high(void) { setup_values(1U); }

/* FINISH BEEP with the longest tune name. */
static void setup_tune(void)
{
    const tune_t *longest = tunes_get(0U);
    for (unsigned i = 1U; i < tunes_count(); ++i)
        if (strlen(tunes_get(i)->name) > strlen(longest->name))
            longest = tunes_get(i);
    boot();
    settings_set_finish_beep(longest->number);
    app_refresh_settings_display();
    choose_setup();
    tap(DOWN_Pin);
    cycles(2);
    shot("setup, finish beep, longest tune name");
    tap(OK_START_Pin);
    cycles(2);
    shot("setup, finish beep, longest tune name edited");
}

static void editor_steps(void)
{
    boot();
    seed_longest();
    use_slot_8();
    tap(UP_Pin); /* SELECT PROFILE, at slot 8. */
    tap(OK_START_Pin);
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("editor, longest steps, point");
    tap(OK_START_Pin);
    taps(UP_Pin, 7);
    shot("editor, last point entered");
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("editor, highest temperature entered");
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("editor, time entered");
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    shot("editor, ADD at eight steps");
    tap(DOWN_Pin);
    for (unsigned i = 0; i < 7; ++i)
        tap(OK_START_Pin);
    shot("editor, DEL at one step");
    tap(DOWN_Pin);
    shot("editor, BACK");
}

static void editor_curve(void)
{
    boot();
    seed_long_curve();
    use_slot_8();
    tap(UP_Pin);
    tap(OK_START_Pin);
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("editor, curve");
    tap(OK_START_Pin);
    taps(UP_Pin, 47);
    shot("editor, curve last point");
}

static void diagnostics(void)
{
    boot();
    choose_setup();
    taps(UP_Pin, 3);
    tap(OK_START_Pin);
    cycles(2);
    shot("diagnostics");
    tap(OK_START_Pin);
    cycles(2);
    shot("diagnostics, after the EEPROM test");
    tap(DOWN_Pin);
    shot("diagnostics, BACK");
}

static void factory_reset(void)
{
    boot();
    choose_setup();
    taps(UP_Pin, 2);
    tap(OK_START_Pin);
    shot("factory reset");
    tap(UP_Pin);
    shot("factory reset, RESET chosen");
}

static void bake(void)
{
    boot();
    open_bake();
    shot("bake, setpoint");
    tap(OK_START_Pin);
    shot("bake, setpoint edited");
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    shot("bake, timer off");
    taps(DOWN_Pin, 2);
    shot("bake, BACK");
    taps(UP_Pin, 1);
    cycles(2);
    tap(OK_START_Pin);
    NEED(app_get_status()->control_enabled);
    oven(120);
    shot("bake, running, no timer");
}

static void bake_longest(void)
{
    boot_at(2799);
    settings_set_hold_target_c_x10(2600);
    settings_set_bake_minutes(720U);
    app_refresh_settings_display();
    open_bake();
    tap(DOWN_Pin);
    shot("bake, hottest, 720 minutes");
    tap(OK_START_Pin);
    shot("bake, timer edited");
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    cycles(2);
    tap(OK_START_Pin);
    NEED(app_get_status()->control_enabled);
    readings(2600); /* At the setpoint, so that the countdown runs. */
    oven_mc = 260000;
    cycles(20);
    shot("bake, running, 12 hours left");
}

static void bake_warming(void)
{
    boot();
    settings_set_bake_minutes(30U);
    open_bake();
    taps(DOWN_Pin, 2);
    cycles(2);
    tap(OK_START_Pin);
    NEED(app_get_status()->control_enabled);
    cycles(2);
    shot("bake, warming up");
}

/* The bake page while a hold runs: its TIMER row is the run's own. */
static void bake_setpoint_100(unsigned panel_minutes)
{
    boot();
    settings_set_hold_target_c_x10(1000);
    settings_set_bake_minutes((int)panel_minutes);
    app_refresh_settings_display();
}

/* At the setpoint the countdown of a timed hold runs. */
static void count_down(void)
{
    readings(1000);
    for (unsigned i = 0; app_get_status()->bake_warming_up; ++i) {
        NEED(i < 1000U);
        cycles(1);
    }
    cycles(2);
}

static void bake_panel_run(void)
{
    bake_setpoint_100(30U);
    open_bake();
    taps(DOWN_Pin, 2);
    cycles(2);
    tap(OK_START_Pin);
    NEED(app_get_status()->control_enabled);
    count_down();
    shot("bake, panel bake of 30 minutes, counting");
}

static void bake_serial_untimed(void)
{
    bake_setpoint_100(10U);
    serial_line("\n");
    serial_line("bake 100\n");
    NEED(app_get_status()->control_enabled);
    shot("bake, untimed serial bake, panel timer 10 min");
}

static void bake_serial_90(void)
{
    bake_setpoint_100(10U);
    serial_line("\n");
    serial_line("bake 100 90\n");
    NEED(app_get_status()->control_enabled && app_get_status()->bake_warming_up);
    shot("bake, serial bake of 90 s, warming up");
    count_down();
    shot("bake, serial bake of 90 s, counting");
}

/* A unified offset of -18.5: the SETUP rows that show it, and what a profile and a bake over the limit look like. */
static void unified_setup(void)
{
    boot_at(1800);
    choose_setup();
    taps(DOWN_Pin, 8);
    cycles(2);
    shot("setup, unified offset at 0");
    tap(OK_START_Pin);
    taps(DOWN_Pin, 37); /* -18.5 */
    cycles(2);
    shot("setup, unified offset -18.5 edited");
    tap(OK_START_Pin);
    cycles(2);
    shot("setup, unified offset -18.5");
    tap(UP_Pin);
    cycles(2);
    shot("setup, right offset shows the sensor");
    taps(UP_Pin, 7);
    taps(UP_Pin, 3); /* Round the end to DIAGNOSTICS. */
    tap(OK_START_Pin);
    cycles(2);
    shot("diagnostics, unified offset");
}

static void unified_profile(void)
{
    static profile_t hot = {.name = "HOT", .kind = PROFILE_STEPS, .count = 4U,
                            .values = {1500, 100, 2000, 80, 2500, 90, 2000, 60}};
    boot();
    NEED(profiles_replace_slot(7U, &hot) != STORAGE_SAVE_FAILED);
    settings_set_unified_offset_c_x10(-185);
    app_refresh_settings_display();
    serial_line("\n");
    serial_line("select profile 2\n");
    cycles(2);
    tap(OK_START_Pin);
    cycles(2);
    shot("unified offset, select SAC305, within the limit");
    boot();
    NEED(profiles_replace_slot(7U, &hot) != STORAGE_SAVE_FAILED);
    settings_set_unified_offset_c_x10(-185);
    app_refresh_settings_display();
    serial_line("\n");
    serial_line("select profile 12\n");
    tap(OK_START_Pin);
    cycles(2);
    shot("unified offset, select, over the limit");
    serial_line("reflow\n");
    for (unsigned i = 0; !profiles_get_status()->active; ++i) { /* The start waits for the boot log to leave. */
        NEED(i < 200U);
        while (host_usart_step() >= 0)
            ;
        cycles(1);
    }
    oven(600);
    shot("unified offset, run, over the limit");
    for (unsigned i = 0; profiles_get_status()->active; ++i) {
        NEED(i < 4000U);
        oven(1);
    }
    oven(40);
    shot("unified offset, result");
}

static void unified_bake(void)
{
    boot();
    settings_set_unified_offset_c_x10(-185);
    settings_set_hold_target_c_x10(2500);
    app_refresh_settings_display();
    open_bake();
    cycles(2);
    shot("unified offset, bake, limited setpoint");
    tap(OK_START_Pin);
    cycles(2);
    shot("unified offset, bake, setpoint edited");
    tap(OK_START_Pin);
    taps(DOWN_Pin, 2);
    cycles(2);
    tap(OK_START_Pin);
    NEED(app_get_status()->control_enabled);
    oven(200);
    shot("unified offset, bake, running");
}

static void finish_beep_off(void)
{
    boot();
    settings_set_finish_beep(SETTINGS_BEEP_OFF);
    choose_setup();
    tap(DOWN_Pin);
    cycles(2);
    shot("setup finish beep off");
    tap(OK_START_Pin);
    cycles(2);
    shot("setup finish beep off, edited");
}

/* SETUP > AUTO TUNE, eleven rows down, and HEATER MODEL after it. */
static void choose_tune(void) { choose_setup(); taps(DOWN_Pin, 11); tap(OK_START_Pin); }
static void choose_model(void) { choose_setup(); taps(DOWN_Pin, 12); tap(OK_START_Pin); }

static void tune_ready(void)
{
    boot();
    choose_tune();
    cycles(2);
    shot("auto tune, ready");
    tap(UP_Pin);
    cycles(2);
    shot("auto tune, ready, START chosen");
}

/* Every reason the panel can show. A bad sensor latches a stop on its third cycle, so it is read for one. */
static void tune_refused(const char *name, int left_fail, int right_fail, int cj_fail, int cj_code, int c_x10,
                         app_refusal_t why)
{
    boot();
    choose_tune();
    cycles(2);
    readings(c_x10);
    if (cj_code)
        host_adc[6] = (uint16_t)cj_code;
    host_adc_fail[0] = (uint8_t)left_fail;
    host_adc_fail[2] = (uint8_t)right_fail;
    host_adc_fail[6] = (uint8_t)cj_fail;
    if (why == APP_START_TOO_HOT) {
        sensors_filter_reset();
        cycles(4);
    } else
        cycles(1);
    NEED(app_tune_refusal() == why);
    char full[64];
    snprintf(full, sizeof full, "auto tune, %s", name);
    shot(full);
}

static void tune_too_hot(void) { tune_refused("too hot", 0, 0, 0, 0, 800, APP_START_TOO_HOT); }
static void tune_left(void) { tune_refused("left probe bad", 1, 0, 0, 0, 250, APP_START_LEFT_PROBE); }
static void tune_right(void) { tune_refused("right probe bad", 0, 1, 0, 0, 250, APP_START_RIGHT_PROBE); }
static void tune_cj_bad(void) { tune_refused("cold junction bad", 0, 0, 1, 0, 250, APP_START_CJ_INVALID); }
static void tune_cj_hot(void) { tune_refused("cold junction hot", 0, 0, 0, 450, 250, APP_START_CJ_HOT); }

static plant_t plant;

static float right_error; /* What the right input reads over its probe, C. */

/* AUTO TUNE on a simulated oven, started from the panel. */
static void start_tune_on(unsigned view, float mains, int left_code)
{
    plant_reset(&plant, &OVENS[23], 1.0f, mains);
    plant.view = &VIEWS[view];
    plant.error[1] = right_error; /* From the first sample. */
    plant_sample(&plant);
    host_model_lost_off = 1;
    app_init();
    if (fahrenheit) {
        settings_set_display_units_f(1);
        app_refresh_settings_display();
    }
    plant.code[0] = left_code;
    for (unsigned i = 0; i < 40U; ++i)
        plant_cycle(&plant);
    choose_tune(); /* The start screen has left by itself. */
    for (unsigned i = 0; i < 4U; ++i)
        plant_cycle(&plant);
    tap(UP_Pin);
    tap(OK_START_Pin);
    NEED(app_get_status()->tuning);
}

static void tune_to_end(bool rough)
{
    for (unsigned k = 0; app_get_status()->tuning; ++k) {
        if (rough) /* Both probes read a fifth low in every other 10 s: the fit comes out too rough. */
            plant.gain[0] = plant.gain[1] = k / 40U % 2U ? 0.8f : 1.0f;
        plant_cycle(&plant);
        NEED(k < 4000U);
    }
}

static void tune_fit(void)
{
    for (unsigned k = 0; tune_fitting(); ++k) {
        plant_cycle(&plant);
        NEED(k < 100000U);
    }
    for (unsigned i = 0; i < 8U; ++i)
        plant_cycle(&plant);
}

static void tune_run(void)
{
    start_tune_on(12U, 1.0f, -1);
    plant_cycle(&plant);
    shot("auto tune, just started");
    bool on = false, fan = false;
    for (unsigned k = 0; app_get_status()->tuning; ++k) {
        plant_cycle(&plant);
        NEED(k < 4000U);
        if (!on && app_get_status()->tuning && app_get_status()->heat_output_on && k > 100U) {
            shot("auto tune, heating");
            on = true;
        }
        if (!fan && app_get_status()->tuning && app_get_status()->control_fan_request) {
            shot("auto tune, fan cooling");
            fan = true;
        }
    }
    NEED(on && fan);
    shot("auto tune, fitting");
    tune_fit();
    NEED(tune_outcome(NULL) == TUNE_SAVED);
    shot("auto tune, saved");
    tap(UP_Pin);
    shot("auto tune, saved, constants");
}

/* The oven as measured: the right probe reads 11.2 C high and the left stands at the input's zero floor. */
static void tune_offsets(void)
{
    right_error = 11.25f;
    start_tune_on(12U, 1.0f, 0);
    for (unsigned i = 0; !app_get_status()->heat_output_on; ++i) {
        plant_cycle(&plant); /* The tune waits for the sample, the left input at its floor. */
        NEED(i < 1000U);
    }
    plant.code[0] = -1; /* It reads once the oven is warm, so the tune does not find it stuck. */
    tune_to_end(false);
    tune_fit();
    NEED(tune_outcome(NULL) == TUNE_SAVED && settings_get()->right_offset_c_x10 < -100);
    shot("auto tune, offset replaced");
}

static void tune_rough(void)
{
    start_tune_on(12U, 1.0f, -1);
    tune_to_end(true);
    tune_fit();
    NEED(tune_outcome(NULL) == TUNE_TOO_ROUGH);
    shot("auto tune, too rough");
    tap(UP_Pin);
    shot("auto tune, too rough, offsets");
}

/* Left while fitting, the defaults restored on HEATER MODEL, then back to the result. */
static void tune_restored(void)
{
    start_tune_on(12U, 1.0f, -1);
    tune_to_end(false);
    tap(OK_START_Pin); /* BACK */
    tune_fit();
    NEED(tune_outcome(NULL) == TUNE_SAVED);
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* HEATER MODEL */
    tap(UP_Pin);
    tap(OK_START_Pin); /* RESTORE DEFAULTS */
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    tap(OK_START_Pin); /* AUTO TUNE */
    cycles(2);
    NEED(!memcmp(settings_get_heat_model(), settings_default_heat_model(), HEAT_CONSTANTS * sizeof(uint32_t)));
    tap(UP_Pin); /* The constants. */
    shot("auto tune, saved then defaults restored");
}

static void tune_stuck(void)
{
    start_tune_on(22U, 0.9f, 0);
    tune_to_end(false);
    tune_fit();
    NEED(tune_outcome(NULL) == TUNE_PROBE_STUCK);
    shot("auto tune, probe stuck");
    tap(UP_Pin);
    shot("auto tune, probe stuck, offsets");
}

static void tune_not_saved(void)
{
    start_tune_on(12U, 1.0f, -1);
    tune_to_end(false);
    host_flash_fail_erase = 1;
    tune_fit();
    NEED(tune_outcome(NULL) == TUNE_NOT_SAVED);
    shot("auto tune, flash write failed");
    tap(UP_Pin);
    shot("auto tune, flash write failed, offsets");
}

static void tune_cut_short(void)
{
    start_tune_on(12U, 1.0f, -1);
    for (unsigned i = 0; i < 200U; ++i)
        plant_cycle(&plant);
    tap(OK_START_Pin); /* STOP TUNE */
    NEED(tune_outcome(NULL) == TUNE_CUT_SHORT);
    shot("auto tune, cut short");
}

static void tune_serial(void)
{
    boot();
    serial_line("\n");
    serial_line("tune\n");
    cycles(4);
    NEED(app_get_status()->tuning);
    shot("auto tune, started by serial");
}

static void heater_model(void)
{
    boot();
    choose_model();
    cycles(2);
    shot("heater model, built in");
    tap(UP_Pin);
    cycles(2);
    shot("heater model, RESTORE chosen");
}

static void heater_model_widest(void)
{
    static const uint32_t widest[HEAT_CONSTANTS] = {45000000U, 40000000U, 5500000U, 15000U, 600000U};
    boot();
    NEED(app_save_heat_model(widest) == SETTINGS_SAVE_WRITTEN);
    choose_model();
    cycles(2);
    shot("heater model, widest values");
    tap(UP_Pin);
    host_flash_fail_erase = 1;
    tap(OK_START_Pin);
    host_flash_fail_erase = 0;
    cycles(2);
    shot("heater model, not saved");
    tap(OK_START_Pin);
    cycles(2);
    shot("heater model, restored");
}

static void latched_stop(void)
{
    boot_at(2000);
    app_toggle_heat_force(host_tick);
    cycles(2);
    readings(2900);
    cycles(40);
    NEED(supervisor_stop()->cause != STOP_NONE);
    shot("latched stop");
}

/* Every built-in: on SELECT PROFILE, and named on MAIN MENU with the cursor on RUN and on SELECT PROFILE. */
static void every_builtin(void)
{
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        char name[64];
        const char *profile = profiles_get_by_id(id)->name;
        boot();
        unsigned from = settings_get_last_profile_id();
        tap(OK_START_Pin);
        taps(DOWN_Pin, (id + PROFILE_ID_COUNT - from) % PROFILE_ID_COUNT);
        snprintf(name, sizeof name, "built-in %s, select profile", profile);
        shot(name);
        tap(OK_START_Pin);
        snprintf(name, sizeof name, "built-in %s, menu on RUN", profile);
        shot(name);
        tap(UP_Pin);
        snprintf(name, sizeof name, "built-in %s, menu on SELECT", profile);
        shot(name);
    }
}

static void until_stopped(void)
{
    for (unsigned i = 0; supervisor_stop()->cause == STOP_NONE; ++i) {
        NEED(i < 1000U);
        cycles(1);
    }
}

static void until_ready(void)
{
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        NEED(i < 1000U);
        cycles(1);
    }
}

/* Both probes' codes hold still under heat: the stop that waits for a reading to change. */
static void frozen_stop(void)
{
    boot();
    tap(DOWN_Pin);
    cycles(2);
    tap(OK_START_Pin);
    NEED(profiles_get_status()->active);
    host_adc_flicker = 0;
    until_stopped();
    NEED(supervisor_stop()->cause == STOP_PROBE && supervisor_stop()->side == SIDE_BOTH && !supervisor_stop()->ready);
    shot("stop, both probes frozen");
    ++host_adc[0];
    until_ready();
    cycles(1);
    shot("stop, both probes frozen, a code changed");
}

/* A stop landing on a paused run: the run's side column goes. */
static void stop_during_a_pause(void)
{
    boot();
    tap(DOWN_Pin);
    cycles(2);
    tap(OK_START_Pin);
    oven(160);
    NEED(profiles_can_pause(host_tick));
    tap(OK_START_Pin);
    NEED(profiles_get_status()->paused);
    cycles(2);
    shot("stop during a pause, before it");
    host_adc_fail[6] = 1;
    until_stopped();
    NEED(!profiles_get_status()->active && !profiles_get_status()->paused);
    shot("stop during a pause");
    host_adc_fail[6] = 0;
    until_ready();
    cycles(1);
    shot("stop during a pause, ready");
}

static const struct {
    const char *name;
    void (*run)(void);
    bool both_units;
} scenes[] = {
    {"main menu", main_menu, true},
    {"main menu, custom", main_menu_custom, true},
    {"main menu, extremes", main_menu_extremes, true},
    {"main menu, fault", main_menu_fault, false},
    {"select, built-in", select_builtin, true},
    {"select, custom", select_custom, true},
    {"select, other", select_empty_and_longest, true},
    {"run", run_and_results, true},
    {"run, extremes", run_extremes, true},
    {"run, paused long", run_paused_long, true},
    {"start", start_screen, false},
    {"about", about, false},
    {"about, longest", about_longest, false},
    {"unified, setup", unified_setup, true},
    {"unified, profile", unified_profile, true},
    {"unified, bake", unified_bake, true},
    {"bake", bake, true},
    {"bake, longest", bake_longest, true},
    {"bake, warming", bake_warming, true},
    {"bake, panel run", bake_panel_run, true},
    {"bake, serial untimed", bake_serial_untimed, true},
    {"bake, serial 90 s", bake_serial_90, true},
    {"finish beep off", finish_beep_off, true},
    {"tune, ready", tune_ready, true},
    {"tune, too hot", tune_too_hot, true},
    {"tune, left", tune_left, true},
    {"tune, right", tune_right, true},
    {"tune, cj bad", tune_cj_bad, true},
    {"tune, cj hot", tune_cj_hot, true},
    {"tune, run", tune_run, true},
    {"tune, offsets", tune_offsets, true},
    {"tune, restored", tune_restored, true},
    {"tune, rough", tune_rough, true},
    {"tune, stuck", tune_stuck, true},
    {"tune, not saved", tune_not_saved, true},
    {"tune, cut short", tune_cut_short, true},
    {"tune, serial", tune_serial, true},
    {"heater model", heater_model, true},
    {"heater model, widest", heater_model_widest, true},
    {"setup, low", setup_low, true},
    {"setup, high", setup_high, true},
    {"setup, tune", setup_tune, false},
    {"editor, steps", editor_steps, true},
    {"editor, curve", editor_curve, true},
    {"diagnostics", diagnostics, false},
    {"factory reset", factory_reset, false},
    {"latched stop", latched_stop, false},
    {"every built-in", every_builtin, true},
    {"latched stop, frozen", frozen_stop, false},
    {"latched stop, during a pause", stop_during_a_pause, false},
};

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: screens <raw output file>\n");
        return 2;
    }
    out = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        perror(argv[1]);
        return 2;
    }
    for (unsigned i = 0; i < sizeof scenes / sizeof scenes[0]; ++i) {
        for (unsigned units = 0; units < (scenes[i].both_units ? 2U : 1U); ++units) {
            pid_t child = fork(); /* Every scene starts from a new oven and a blank store. */
            if (child == 0) {
                scene = scenes[i].name;
                fahrenheit = units != 0U;
                RCC->CSR = RCC_CSR_PORRSTF;
                scenes[i].run();
                _exit(0);
            }
            int status;
            if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status)) {
                fprintf(stderr, "screens: scene %s failed\n", scenes[i].name);
                return 1;
            }
        }
    }
    return close(out) != 0;
}
