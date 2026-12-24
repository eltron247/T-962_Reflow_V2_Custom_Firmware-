/* Screenshot tool, not a test. It runs the real firmware on the simulated pins, ADC and flash, drives it through
 * the real button and serial paths, and writes what the LCD driver latched. tests/host/screens.py makes the PNGs.
 * Each output record is a 64-byte name and the 8 pages of 128 columns. Time is the simulated tick. */
#include "app.h"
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

static void service_menu(void)
{
    button(UP_Pin | DOWN_Pin, true);
    for (unsigned i = 0; i < 130; ++i)
        step(10U);
    button(UP_Pin | DOWN_Pin, false);
}

/* The present screens. */

static void home(void)
{
    boot();
    shot("home");
}

static void builtin_list(void)
{
    boot();
    tap(OK_START_Pin);
    shot("built-in list");
}

static void custom_screens(void)
{
    boot();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("custom list");
    tap(OK_START_Pin);
    shot("custom menu");
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("editor, point");
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("editor, temperature entered");
}

static void preview(void)
{
    boot();
    tap(OK_START_Pin);
    tap(OK_START_Pin);
    shot("profile preview");
}

static void run_and_results(void)
{
    boot();
    tap(OK_START_Pin);
    tap(OK_START_Pin);
    cycles(3);
    tap(OK_START_Pin);
    NEED(profiles_get_status()->active);
    oven(160);
    NEED(profiles_get_status()->active);
    shot("live run, mid-run");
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

static void hold_screens(void)
{
    boot();
    tap(UP_Pin);
    tap(OK_START_Pin);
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
    service_menu();
    shot("service menu");
    taps(DOWN_Pin, 3);
    tap(OK_START_Pin);
    shot("settings page, target");
}

static void calibration(void)
{
    boot();
    service_menu();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    shot("calibration page, live");
    tap(DOWN_Pin);
    shot("calibration page, left offset");
}

static void diagnostics(void)
{
    boot();
    service_menu();
    tap(OK_START_Pin);
    cycles(2);
    shot("diagnostics");
}

static void factory_reset(void)
{
    boot();
    service_menu();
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
    {"home", home, true},
    {"built-in list", builtin_list, true},
    {"custom", custom_screens, true},
    {"preview", preview, true},
    {"run", run_and_results, true},
    {"hold", hold_screens, true},
    {"service", service, true},
    {"calibration", calibration, true},
    {"diagnostics", diagnostics, true},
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
