/* Screenshot tool, not a test. It runs the real firmware on the simulated pins, ADC and flash, drives it through
 * the real button and serial paths, and writes what the LCD driver latched. tests/host/screens.py makes the PNGs.
 * Each output record is a 64-byte name and the 8 pages of 128 columns. Time is the simulated tick. */
#include "app.h"
#include "sensors.h"
#include "settings.h"
#include "supervisor.h"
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

static void boot_at(int c_x10)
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
    cycles(4);
}

static void boot(void) { boot_at(250); }

/* The main menu's rows are ABOUT, SETUP, BAKE, SELECT PROFILE and RUN; the cursor starts on SELECT PROFILE. */
static void choose_setup(void) { taps(UP_Pin, 2); tap(OK_START_Pin); }
static void open_bake(void) { tap(UP_Pin); tap(OK_START_Pin); }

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
    shot("result, actual graph");
    tap(DOWN_Pin);
    cycles(2);
    shot("result, profile graph");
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

static void hold_screens(void)
{
    boot();
    open_bake();
    shot("manual hold, idle");
    taps(DOWN_Pin, 2);
    cycles(3);
    tap(OK_START_Pin);
    NEED(app_get_status()->control_enabled);
    oven(120);
    shot("manual hold, active");
}

static void service(void)
{
    boot();
    choose_setup();
    shot("service menu");
    taps(DOWN_Pin, 3);
    tap(OK_START_Pin);
    shot("settings page, target");
}

static void calibration(void)
{
    boot();
    choose_setup();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("calibration page, live");
    tap(DOWN_Pin);
    shot("calibration page, left offset");
}

static void diagnostics(void)
{
    boot();
    choose_setup();
    tap(OK_START_Pin);
    cycles(2);
    shot("diagnostics");
}

static void factory_reset(void)
{
    boot();
    choose_setup();
    tap(UP_Pin);
    tap(OK_START_Pin);
    shot("factory reset");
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
    {"hold", hold_screens, false},
    {"service", service, false},
    {"calibration", calibration, false},
    {"diagnostics", diagnostics, false},
    {"factory reset", factory_reset, false},
    {"latched stop", latched_stop, false},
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
