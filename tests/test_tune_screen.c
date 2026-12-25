/* The AUTO TUNE screen: what it says, what starts and stops a run from it, and what it shows afterwards. And the
 * HEATER MODEL screen with its RESTORE DEFAULTS. The whole application runs, on simulated ovens where a run is
 * needed. Time is the simulated tick. */
#include "commands.h"
#include "heat_model.h"
#include "screen.h"
#include "plant.h"
#include "sensors.h"
#include "settings.h"
#include "storage.h"
#include "tune.h"
#include "tune_ovens.h"
#include "ui.h"

/* The boxes of the page. */
static bool start_box(bool selected) { return side_box(22U, 36U, selected) && small_text(109U, 27U, "START", selected); }
static bool back_box(bool selected) { return side_box(40U, 54U, selected) && small_text(111U, 45U, "BACK", selected); }
static bool stop_box(void)
{
    return side_box(22U, 36U, true) && small_text(111U, 24U, "STOP", true) && small_text(111U, 30U, "TUNE", true);
}
static bool ok_box(void)
{
    return side_box(49U, 63U, true) && small_text(115U, 51U, "OK", true) && small_text(111U, 57U, "BACK", true);
}
static bool title(void) { return lcd_text(0U, 0U, "AUTO TUNE", false); }

/* The label over a result's constants. "IN USE" is also the end of "NOT IN USE", so the space before it is read. */
static bool marked_in_use(bool used)
{
    if (!used)
        return small_text(68U, 9U, "NOT IN USE", false);
    for (unsigned x = 68U; x < 84U; ++x)
        for (unsigned y = 9U; y < 14U; ++y)
            if (lcd_pixel(x, y))
                return false;
    return small_text(84U, 9U, "IN USE", false);
}
static bool row(unsigned page, const char *text) { return lcd_text(page, 0U, text, false); }
/* A saved result opens on its offsets and cooling; UP or DOWN turns to its constants. */
static bool measured_view(void) { return row(6U, "FALL "); }

static bool ready_page(unsigned cursor_on_start)
{
    return title() && row(1U, "FITS THE HEATER") && row(2U, "MODEL TO THIS OVEN") && row(3U, "TAKES ABOUT 8 MIN") &&
           start_box(cursor_on_start != 0U) && back_box(cursor_on_start == 0U);
}

/* Everything the firmware has sent on the serial line. */
static char wire[1 << 16];
static size_t wire_len;

static unsigned beeps; /* Pulses started. */
static bool buzzing;

static void drain(void)
{
    int byte;
    while ((byte = host_usart_step()) >= 0)
        if (wire_len + 1U < sizeof wire)
            wire[wire_len++] = (char)byte;
    wire[wire_len] = '\0';
    beeps += TIM4->CCR4 != 0U && !buzzing;
    buzzing = TIM4->CCR4 != 0U;
}

/* A pass of the main loop with the oven standing still. */
static void pass(void)
{
    host_tick += 10U;
    app_task(host_tick);
    drain();
}

static void passes(unsigned count)
{
    while (count--)
        pass();
}

static void key(uint16_t pin, bool down)
{
    if (down)
        GPIOB->IDR &= ~pin;
    else
        GPIOB->IDR |= pin;
    passes(4U);
}

static void tap(uint16_t pin)
{
    key(pin, true);
    key(pin, false);
}

static void send(const char *line)
{
    for (; *line; ++line) {
        host_usart_receive((uint8_t)*line, USART_SR_RXNE);
        if (*line == '\n')
            passes(20U);
    }
}

/* A control cycle with the oven running on the outputs. */
static void cycle(plant_t *p)
{
    plant_cycle(p);
    drain();
}

static void cycles(plant_t *p, unsigned count)
{
    while (count--)
        cycle(p);
}

static void leave_start(void)
{
    leave_start_screen(tap);
    CHECK(main_menu(MENU_SELECT));
    send("\n");
}

/* Both probes at about this temperature and the cold junction at 25 C. */
static void oven_at(int c)
{
    host_adc[0] = host_adc[2] = (uint16_t)(((c * 10 - 250) * 1000 / 1814 * 4095 + 3299) / 3300);
    host_adc[6] = 1992;
    sensors_filter_reset();
}

/* An oven that stands still, for the refusals and the guards. */
static void boot_still(void)
{
    host_adc_flicker = 1;
    host_model_lost_off = 1;
    memset(host_adc_fail, 0, sizeof host_adc_fail);
    oven_at(30);
    app_init();
    passes(100U);
    leave_start();
}

/* The oven with separate sides that test_tune uses most. */
static void boot_oven(plant_t *p, unsigned view, float mains)
{
    plant_reset(p, &OVENS[23], 1.0f, mains);
    p->view = &VIEWS[view];
    plant_sample(p);
    app_init();
    cycles(p, 8U);
    leave_start();
}

static void open_tune(void)
{
    open_setup(tap, SET_AUTO_TUNE);
    tap(OK_START_Pin);
    CHECK(title());
}

static bool idle(void) { return !app_get_status()->tuning && !control_get_status()->enabled && !heat_pin(); }

/* START from the READY page, past the start guard. */
static void press_start(void)
{
    passes(50U);
    tap(UP_Pin);
    CHECK(start_box(true));
    tap(OK_START_Pin);
    CHECK(app_get_status()->tuning && title() && stop_box());
}

static void run_to_end(plant_t *p)
{
    for (unsigned i = 0; app_get_status()->tuning; ++i) {
        CHECK(i < 4000U); /* Only stops a hung test. */
        cycle(p);
    }
}

static void fit_to_end(plant_t *p)
{
    for (unsigned i = 0; tune_fitting() || tune_report_pending(); ++i) {
        CHECK(i < 100000U && !heat_pin());
        cycle(p);
    }
    cycles(p, 8U);
}

static void the_page_opens_on_back(void)
{
    boot_still();
    open_tune();
    CHECK(ready_page(0U) && row(5U, "READY"));
    tap(OK_START_Pin); /* A second tap on the SETUP row's OK lands on BACK. */
    CHECK(setup_selected(SET_AUTO_TUNE) && idle());
    tap(OK_START_Pin);
    passes(100U);
    tap(DOWN_Pin); /* The cursor goes between START and BACK, either way round. */
    CHECK(ready_page(1U));
    tap(DOWN_Pin);
    CHECK(ready_page(0U));
    tap(UP_Pin);
    CHECK(ready_page(1U));
    CHECK(idle());
}

static void start_has_the_guards_of_every_heat_start(void)
{
    static const uint16_t keys[] = {UP_Pin, DOWN_Pin};
    for (unsigned i = 0; i < 2U; ++i) { /* OK while UP or DOWN is down. */
        boot_still();
        open_tune();
        passes(100U);
        key(keys[i], true); /* Moves to START, the other button of two. */
        CHECK(start_box(true));
        key(OK_START_Pin, true);
        CHECK(idle());
        key(OK_START_Pin, false);
        key(keys[i], false);
        CHECK(idle());
    }

    /* OK held since it opened the page. */
    boot_still();
    open_setup(tap, SET_AUTO_TUNE);
    key(OK_START_Pin, true);
    CHECK(title() && ready_page(0U));
    tap(UP_Pin);
    passes(200U);
    CHECK(idle() && ready_page(1U));
    key(OK_START_Pin, false);
    CHECK(idle());

    /* Too soon after the screen changed: the requirement is 400 ms from the release, so the passes are simulated
     * time, 10 ms each. */
    boot_still();
    open_tune();
    tap(UP_Pin);
    tap(OK_START_Pin);
    CHECK(idle() && ready_page(1U));
    passes(50U);
    tap(OK_START_Pin);
    CHECK(app_get_status()->tuning && stop_box());
}

/* Every reason the panel can show. A bad sensor latches a stop on its third cycle, so it is read once. */
static void each_refusal_says_why(void)
{
    static const struct {
        int left_fail, right_fail, cj_fail, cj_code, temp, right_extra;
        app_refusal_t why;
        const char *reason, *more[2]; /* more: the second line in C and in F. */
    } cases[] = {
        {0, 0, 0, 0, 43, 0, APP_START_TOO_HOT, "OVEN TOO HOT", {"MUST BE UNDER 40C", "MUST BE UNDER 104F"}},
        {0, 0, 0, 0, 30, 400, APP_START_TOO_HOT, "OVEN TOO HOT", {"MUST BE UNDER 40C", "MUST BE UNDER 104F"}},
        {1, 0, 0, 0, 30, 0, APP_START_LEFT_PROBE, "LEFT PROBE BAD", {NULL, NULL}},
        {0, 1, 0, 0, 30, 0, APP_START_RIGHT_PROBE, "RIGHT PROBE BAD", {NULL, NULL}},
        {1, 1, 0, 0, 30, 0, APP_START_LEFT_PROBE, "LEFT PROBE BAD", {NULL, NULL}},
        {0, 0, 1, 0, 30, 0, APP_START_CJ_INVALID, "COLD JUNCTION BAD", {NULL, NULL}},
        {1, 0, 1, 0, 30, 0, APP_START_CJ_INVALID, "COLD JUNCTION BAD", {NULL, NULL}},
        {0, 0, 0, 450, 30, 0, APP_START_CJ_HOT, "COLD JUNCTION HOT", {NULL, NULL}},
    };
    for (unsigned fahrenheit = 0; fahrenheit < 2U; ++fahrenheit) {
        for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            boot_still();
            settings_set_display_units_f((uint8_t)fahrenheit);
            app_refresh_settings_display();
            open_tune();
            passes(100U);
            tap(UP_Pin); /* START selected, ready to press. */
            CHECK(row(5U, "READY") && app_tune_refusal() == APP_START_OK);
            oven_at(cases[i].temp);
            host_adc[2] += (uint16_t)cases[i].right_extra;
            host_adc_fail[0] = (uint8_t)cases[i].left_fail;
            host_adc_fail[2] = (uint8_t)cases[i].right_fail;
            host_adc_fail[6] = (uint8_t)cases[i].cj_fail;
            if (cases[i].cj_code)
                host_adc[6] = (uint16_t)cases[i].cj_code;
            for (unsigned n = 0; app_tune_refusal() != cases[i].why; ++n) {
                CHECK(n < 100U);
                pass();
            }
            beeps = 0U;
            tap(OK_START_Pin); /* Refused, and the page says why. */
            CHECK(idle() && supervisor_stop()->cause == STOP_NONE);
            CHECK(row(5U, "CANNOT START:") && row(6U, cases[i].reason) && ready_page(1U));
            if (cases[i].more[fahrenheit])
                CHECK(row(7U, cases[i].more[fahrenheit]));
            passes(60U);
            CHECK(idle());
            if (cases[i].why == APP_START_TOO_HOT)
                CHECK(beeps == 3U);
        }
    }

    /* Under 40 C again, the same page starts. */
    boot_still();
    open_tune();
    oven_at(43);
    passes(100U);
    CHECK(row(6U, "OVEN TOO HOT"));
    oven_at(39);
    passes(100U);
    CHECK(row(5U, "READY"));
    press_start();
}

/* A latched stop and a run are not reasons the panel can show: their own screens are in the way. */
static void a_stop_or_a_run_hides_the_page(void)
{
    boot_still();
    open_tune();
    send("bake 150\n");
    CHECK(app_tune_refusal() == APP_START_RUNNING && row(0U, "BAKE/MANUAL MODE"));
    send("stop\n");

    boot_still();
    open_tune();
    host_adc_fail[6] = 1;
    passes(200U);
    CHECK(app_tune_refusal() == APP_START_STOPPED && row(0U, "STOP"));
}

/* The passes from OK going down until the run is off. */
static unsigned passes_to_stop(void)
{
    GPIOB->IDR &= ~OK_START_Pin;
    unsigned count = 0;
    while (control_get_status()->enabled) {
        CHECK(count < 100U);
        pass();
        ++count;
    }
    return count;
}

static void stop_acts_on_the_pass_the_press_registers(void)
{
    boot_still();
    open_setup(tap, SET_BACK);
    tap(OK_START_Pin);
    send("bake 150\n");
    CHECK(control_get_status()->enabled);
    unsigned bake = passes_to_stop(); /* The bake page's STOP, for comparison. */
    key(OK_START_Pin, false);

    plant_t p;
    boot_oven(&p, 12, 1.0f);
    open_tune();
    press_start();
    static uint8_t flash[HOST_FLASH_SIZE];
    for (unsigned i = 0; !heat_pin(); ++i) {
        CHECK(i < 4000U);
        cycle(&p);
    }
    memcpy(flash, host_flash, sizeof flash);
    wire_len = 0;
    CHECK(passes_to_stop() == bake);
    CHECK(idle() && !tune_fitting());
    CHECK(title() && row(1U, "NOT SAVED") && row(2U, "TUNE CUT SHORT") && ok_box());
    passes(100U); /* The key still down does nothing more. */
    CHECK(title() && ok_box());
    key(OK_START_Pin, false);
    CHECK(memcmp(flash, host_flash, sizeof flash) == 0 && !strstr(wire, "# tune"));
    tap(OK_START_Pin);
    CHECK(setup_selected(SET_AUTO_TUNE));
    tap(OK_START_Pin); /* The result was left: START again. */
    CHECK(ready_page(0U) && idle());
}

/* A whole run from the panel: progress, the fit with the page open, the result, and every serial report line. */
static void a_run_from_the_panel_is_shown_and_saved(void)
{
    plant_t p;
    boot_oven(&p, 12, 1.0f);
    open_tune();
    wire_len = 0;
    press_start();
    CHECK(row(1U, "MEASURING") && row(6U, "ELAPSED 0:00") && row(7U, "NEXT: FITTING"));
    uint32_t start = host_tick;
    unsigned seen = 0U;
    for (unsigned i = 0; app_get_status()->tuning; ++i) {
        CHECK(i < 4000U && !ui_editing());
        cycle(&p);
        if (!app_get_status()->tuning)
            break;
        const app_status_t *status = app_get_status();
        unsigned now = status->heat_output_on ? 1U : status->control_fan_request ? 2U : 4U;
        CHECK(row(2U, now == 1U ? "HEATER ON" : now == 2U ? "FAN COOLING" : "HEATER OFF"));
        seen |= now;
        if (i == 239U) { /* 240 cycles of 250 ms. */
            char line[24];
            snprintf(line, sizeof line, "ELAPSED %u:%02u", (unsigned)((host_tick - start) / 60000U),
                     (unsigned)((host_tick - start) / 1000U % 60U));
            CHECK(row(6U, line) && lcd_text(3U, 0U, "ACT ", false) && lcd_text(4U, 0U, "L ", false));
        }
    }
    CHECK(seen == 7U);

    CHECK(tune_fitting() && title() && row(1U, "FITTING") && row(2U, "HEATER OFF") && row(6U, "YOU MAY GO BACK"));
    CHECK(back_box(true) && !ui_editing());
    fit_to_end(&p); /* The page stays open: the save must not wait for it. */
    CHECK(tune_outcome(NULL) == TUNE_SAVED);
    CHECK(title() && row(1U, "SAVED") && measured_view() && ok_box());
    tap(UP_Pin);
    CHECK(title() && row(1U, "SAVED") && row(2U, "NEW CONSTANTS:") && marked_in_use(true) && ok_box());
    static const char *const names[] = {"ELEMENT S", "PROBE S", "RATE C/S", "LOSS /S", "CONVECTED"};
    static const unsigned long unit[] = {1000U, 1000U, 100U, 1U, 1000U};
    static const int decimals[] = {3, 3, 4, 6, 3};
    const uint32_t *model = settings_get_heat_model();
    CHECK(memcmp(model, settings_default_heat_model(), HEAT_CONSTANTS * sizeof *model) != 0);
    for (unsigned i = 0; i < HEAT_CONSTANTS; ++i) {
        char value[48];
        unsigned long scaled = (model[i] + unit[i] / 2U) / unit[i], one = 1000000U / unit[i];
        snprintf(value, sizeof value, "%lu.%0*lu", scaled / one, decimals[i], scaled % one);
        CHECK(row(3U + i, names[i]) && lcd_text(3U + i, 108U - 6U * (unsigned)strlen(value), value, false));
    }
    CHECK(strstr(wire, "# tune old model ") && strstr(wire, "# tune new model ") && strstr(wire, "# tune saved, "));

    uint32_t found[HEAT_CONSTANTS];
    memcpy(found, model, sizeof found);
    tap(OK_START_Pin);
    CHECK(setup_selected(SET_AUTO_TUNE));
    tap(OK_START_Pin);
    CHECK(ready_page(0U));
    app_init();
    CHECK(memcmp(found, settings_get_heat_model(), sizeof found) == 0);
}

static void leaving_the_page_does_not_stop_the_fit(void)
{
    plant_t p;
    boot_oven(&p, 12, 1.0f);
    open_tune();
    press_start();
    run_to_end(&p);
    CHECK(row(1U, "FITTING"));
    tap(OK_START_Pin);
    CHECK(setup_selected(SET_AUTO_TUNE) && tune_fitting());
    fit_to_end(&p);
    CHECK(tune_outcome(NULL) == TUNE_SAVED);
    tap(OK_START_Pin);
    CHECK(title() && row(1U, "SAVED") && ok_box());

    /* Left again while fitting, and back before it has finished. */
    boot_oven(&p, 12, 1.0f);
    open_tune();
    press_start();
    run_to_end(&p);
    tap(OK_START_Pin);
    tap(OK_START_Pin);
    CHECK(tune_fitting() && row(1U, "FITTING") && back_box(true));
}

/* A latched stop drops a fit that has not saved: the page says not saved, during the run and after it. */
static void a_latched_stop_shows_not_saved(void)
{
    for (unsigned after = 0; after < 2U; ++after) {
        static uint8_t flash[HOST_FLASH_SIZE];
        plant_t p;
        boot_oven(&p, 12, 1.0f);
        open_tune();
        press_start();
        memcpy(flash, host_flash, sizeof flash);
        wire_len = 0;
        if (after)
            run_to_end(&p);
        else
            cycles(&p, 400U);
        host_adc_fail[6] = 1;
        cycles(&p, 20U);
        CHECK(supervisor_stop()->cause == STOP_CJ && row(0U, "STOP") && !tune_fitting());
        host_adc_fail[6] = 0;
        cycles(&p, 100U);
        tap(OK_START_Pin);
        CHECK(supervisor_stop()->cause == STOP_NONE && main_menu(MENU_SELECT));
        open_tune();
        CHECK(row(1U, "NOT SAVED") && row(2U, "TUNE CUT SHORT") && ok_box());
        CHECK(memcmp(flash, host_flash, sizeof flash) == 0 && !strstr(wire, "# tune saved"));
    }
}

/* The three fits that keep the old constants. */
static void a_rough_fit_shows_why(void)
{
    for (unsigned fahrenheit = 0; fahrenheit < 2U; ++fahrenheit) {
        plant_t p;
        boot_oven(&p, 12, 1.0f);
        settings_set_display_units_f((uint8_t)fahrenheit);
        app_refresh_settings_display();
        host_model_lost_off = 1; /* The disturbance would stop the run; the subject is the fit. */
        open_tune();
        press_start();
        for (unsigned k = 0; app_get_status()->tuning; ++k) {
            /* Both probes read a fifth low in every other 10 s. */
            p.gain[0] = p.gain[1] = k / 40U % 2U ? 0.8f : 1.0f;
            cycle(&p);
            CHECK(k < 4000U);
        }
        fit_to_end(&p);
        CHECK(tune_outcome(NULL) == TUNE_TOO_ROUGH);
        CHECK(row(1U, "KEPT OLD") && row(2U, fahrenheit ? "ERROR OVER 4.5F" : "ERROR OVER 2.5C"));
        CHECK(small_text(68U, 9U, "NOT IN USE", false) && row(3U, "ELEMENT S") && row(7U, "CONVECTED") && ok_box());
        host_model_lost_off = 0;
    }
}

static void a_stuck_probe_and_a_failed_write_show_why(void)
{
    plant_t p;
    boot_oven(&p, 22, 0.9f);
    p.code[0] = 0; /* A left probe that never leaves rest, which no stop sees. */
    cycles(&p, 40U);
    open_tune();
    press_start();
    run_to_end(&p);
    fit_to_end(&p);
    CHECK(tune_outcome(NULL) == TUNE_PROBE_STUCK && supervisor_stop()->cause == STOP_NONE);
    CHECK(row(1U, "KEPT OLD") && row(2U, "A PROBE STUCK") && small_text(68U, 9U, "NOT IN USE", false));

    boot_oven(&p, 12, 1.0f);
    open_tune();
    press_start();
    run_to_end(&p);
    host_flash_fail_erase = 1;
    fit_to_end(&p);
    host_flash_fail_erase = 0;
    CHECK(tune_outcome(NULL) == TUNE_NOT_SAVED);
    CHECK(row(1U, "NOT SAVED") && row(2U, "FLASH WRITE FAILED") && small_text(68U, 9U, "NOT IN USE", false));
    CHECK(row(3U, "ELEMENT S") && ok_box());
}

/* A serial tune shows the same page, and a serial stop leaves the menus in order. */
static void a_serial_tune_uses_the_same_page(void)
{
    plant_t p;
    boot_oven(&p, 12, 1.0f);
    send("tune\n"); /* From MAIN MENU. */
    CHECK(app_get_status()->tuning && title() && stop_box() && row(1U, "MEASURING"));
    tap(UP_Pin); /* Nothing but STOP. */
    tap(DOWN_Pin);
    CHECK(app_get_status()->tuning && stop_box());
    send("stop\n");
    CHECK(idle() && title() && row(1U, "NOT SAVED") && row(2U, "TUNE CUT SHORT") && ok_box());
    passes(100U);
    tap(OK_START_Pin);
    CHECK(setup_selected(SET_AUTO_TUNE) && idle());

    /* Again, from the result and from the fit. */
    send("tune\n");
    CHECK(title() && stop_box());
    run_to_end(&p);
    CHECK(row(1U, "FITTING"));
    p.chamber[0] = p.chamber[1] = p.probe[0] = p.probe[1] = AMBIENT_C;
    p.walls = p.fan_state = 0.0f;
    p.element = ELEMENT_START;
    for (unsigned i = 0; app_tune_refusal() != APP_START_OK; ++i) {
        CHECK(i < 100U);
        cycle(&p);
    }
    cycles(&p, 400U); /* The filtered readings have come to rest too. */
    send("tune\n");
    CHECK(app_get_status()->tuning && title() && stop_box());
    run_to_end(&p);
    fit_to_end(&p);
    CHECK(row(1U, "SAVED") && ok_box());

    /* A serial stop with no tune leaves other pages as before. */
    tap(OK_START_Pin);
    send("stop\n");
    CHECK(setup_selected(SET_AUTO_TUNE));
}

/* ---- HEATER MODEL ---- */

static const uint32_t MINE[HEAT_CONSTANTS] = {31000000U, 6500000U, 2100000U, 3200U, 250000U};

/* The five named values, each ending where the list ends. */
static bool model_rows(const char *const values[HEAT_CONSTANTS])
{
    static const char *const names[HEAT_CONSTANTS] = {"ELEMENT S", "PROBE S", "RATE C/S", "LOSS /S", "CONVECTED"};
    for (unsigned i = 0; i < HEAT_CONSTANTS; ++i)
        if (!row(1U + i, names[i]) || !lcd_text(1U + i, 108U - 6U * (unsigned)strlen(values[i]), values[i], false))
            return false;
    return lcd_text(0U, 0U, "HEATER MODEL", false);
}

static bool restore_selected(bool selected)
{
    return lcd_text(6U, 0U, "RESTORE DEFAULTS", selected) && back_box(!selected);
}

static bool in_use(const uint32_t *model)
{
    return memcmp(settings_get_heat_model(), model, HEAT_CONSTANTS * sizeof *model) == 0;
}

static void open_model(void)
{
    open_setup(tap, SET_HEATER_MODEL);
    tap(OK_START_Pin);
}

static void the_model_page_shows_the_constants_in_use(void)
{
    static const char *const built_in[] = {"25.000", "10.482", "2.4577", "0.001500", "0.500"};
    static const char *const mine[] = {"31.000", "6.500", "2.1000", "0.003200", "0.250"};
    static const char *const widest[] = {"45.000", "40.000", "5.5000", "0.015000", "0.600"};
    static const char *const rounded[] = {"12.346", "2.201", "1.5001", "0.000001", "0.001"};
    static const struct { const char *command; const char *const *shown; } cases[] = {
        {"model 31 6.5 2.1 0.0032 0.25\n", mine},
        {"model 45 40 5.5 0.015 0.6\n", widest},
        {"model 12.345678 2.2005 1.50005 0.000001 0.0005\n", rounded},
    };
    boot_still();
    open_setup(tap, SET_HEATER_MODEL);
    CHECK(setup_value(setup_page(SET_HEATER_MODEL), "DEFAULT", true));
    tap(OK_START_Pin);
    CHECK(model_rows(built_in) && restore_selected(false));
    tap(OK_START_Pin); /* A second tap on the SETUP row's OK lands on BACK. */
    CHECK(setup_selected(SET_HEATER_MODEL));
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        send(cases[i].command);
        CHECK(setup_value(setup_page(SET_HEATER_MODEL), "SET", true));
        tap(OK_START_Pin);
        CHECK(model_rows(cases[i].shown) && restore_selected(false));
        tap(OK_START_Pin);
    }
}

static void restore_defaults_saves_all_five(void)
{
    boot_still();
    CHECK(app_save_heat_model(MINE) == SETTINGS_SAVE_WRITTEN);
    open_model();
    tap(UP_Pin);
    CHECK(restore_selected(true));
    beeps = 0U;
    tap(OK_START_Pin); /* No confirm step. */
    CHECK(in_use(settings_default_heat_model()) && row(7U, "SAV"));
    CHECK(row(1U, "ELEMENT S") && lcd_text(1U, 72U, "25.000", false));
    passes(100U);
    CHECK(beeps == 2U && row(7U, "SAV"));
    tap(OK_START_Pin); /* Again: nothing to write, and it says saved. */
    CHECK(in_use(settings_default_heat_model()) && row(7U, "SAV"));
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    CHECK(setup_selected(SET_HEATER_MODEL) && setup_value(setup_page(SET_HEATER_MODEL), "DEFAULT", true));
    app_init();
    CHECK(in_use(settings_default_heat_model()));
}

static void a_failed_save_keeps_the_old_constants(void)
{
    static uint8_t flash[HOST_FLASH_SIZE];
    boot_still();
    CHECK(app_save_heat_model(MINE) == SETTINGS_SAVE_WRITTEN);
    memcpy(flash, host_flash, sizeof flash);
    open_model();
    tap(UP_Pin);
    host_flash_fail_erase = 1;
    beeps = 0U;
    tap(OK_START_Pin);
    passes(100U);
    host_flash_fail_erase = 0;
    CHECK(in_use(MINE) && row(7U, "NOT SAVED") && beeps == 3U);
    CHECK(lcd_text(1U, 72U, "31.000", false) && memcmp(flash, host_flash, sizeof flash) == 0);
    app_init();
    CHECK(in_use(MINE));
}

/* With a fit still to be saved: a restore that fails leaves it to finish, one that saves drops it. */
static void only_a_saved_restore_drops_the_fit(void)
{
    for (unsigned fail = 0; fail < 2U; ++fail) {
        plant_t p;
        boot_oven(&p, 12, 1.0f);
        CHECK(app_save_heat_model(MINE) == SETTINGS_SAVE_WRITTEN);
        open_tune();
        press_start();
        run_to_end(&p);
        tap(OK_START_Pin); /* BACK to SETUP. */
        tap(DOWN_Pin);
        CHECK(setup_selected(SET_HEATER_MODEL));
        tap(OK_START_Pin);
        tap(UP_Pin);
        CHECK(tune_fitting() && restore_selected(true));
        host_flash_fail_erase = (int)fail;
        tap(OK_START_Pin);
        host_flash_fail_erase = 0;
        CHECK(tune_fitting() == (fail != 0U));
        CHECK(in_use(fail ? MINE : settings_default_heat_model()));
        tap(DOWN_Pin);
        tap(OK_START_Pin);
        tap(UP_Pin);
        CHECK(setup_selected(SET_AUTO_TUNE));
        tap(OK_START_Pin);
        if (fail) {
            fit_to_end(&p);
            CHECK(tune_outcome(NULL) == TUNE_SAVED && row(1U, "SAVED"));
        } else
            CHECK(row(1U, "NOT SAVED") && row(2U, "TUNE CUT SHORT"));
    }
}

/* The fit ends with the page open and OK going down on RESTORE DEFAULTS: the new constants are shown, and the
 * press, aimed at the old ones, does not restore. The first turn finds the cycle the fit ends on. */
static void a_fit_ending_under_the_page_takes_the_press(void)
{
    unsigned ends_at = 0U;
    for (unsigned turn = 0; turn < 2U; ++turn) {
        plant_t p;
        host_tick = 100000U; /* Both turns alike. */
        memset(host_flash, 0xff, sizeof host_flash);
        boot_oven(&p, 12, 1.0f);
        open_tune();
        press_start();
        run_to_end(&p);
        tap(OK_START_Pin);
        tap(DOWN_Pin);
        tap(OK_START_Pin);
        tap(UP_Pin);
        CHECK(tune_fitting() && restore_selected(true));
        for (unsigned i = 1U; tune_fitting(); ++i) {
            CHECK(i < 100000U);
            if (turn && i == ends_at - 1U)
                GPIOB->IDR &= ~OK_START_Pin; /* Sampled on this cycle, debounced on the next. */
            cycle(&p); /* 250 ms. */
            ends_at = turn ? ends_at : i;
        }
        CHECK(ends_at > 2U && tune_outcome(NULL) == TUNE_SAVED);
        cycles(&p, 4U);
        key(OK_START_Pin, false);
        cycles(&p, 4U);
        CHECK(!in_use(settings_default_heat_model()));
        CHECK(lcd_text(0U, 0U, "HEATER MODEL", false) && restore_selected(false));
    }
}

/* ---- IN USE on a result, and the report of a fit that has finished ---- */

/* A run from the panel, fitted and saved with the page open. */
static void saved_result(plant_t *p, uint32_t tuned[HEAT_CONSTANTS])
{
    boot_oven(p, 12, 1.0f);
    open_tune();
    press_start();
    run_to_end(p);
    fit_to_end(p);
    CHECK(tune_outcome(NULL) == TUNE_SAVED && row(1U, "SAVED") && measured_view());
    tap(UP_Pin);
    CHECK(row(1U, "SAVED") && marked_in_use(true) && ok_box());
    memcpy(tuned, settings_get_heat_model(), HEAT_CONSTANTS * sizeof *tuned);
}

/* Passes until the constants are these and the page marks the result so. */
static void until_marked(const uint32_t *model, bool used)
{
    for (unsigned i = 0; !in_use(model) || !marked_in_use(used); ++i) {
        CHECK(i < 100U); /* Only stops a hung test. */
        pass();
    }
    CHECK(title() && row(1U, "SAVED") && ok_box());
}

static void serial_model(const uint32_t *model)
{
    char line[128] = "model";
    for (unsigned i = 0; i < HEAT_CONSTANTS; ++i) {
        size_t at = strlen(line);
        snprintf(line + at, sizeof line - at, " %lu.%06lu", (unsigned long)(model[i] / 1000000U),
                 (unsigned long)(model[i] % 1000000U));
    }
    strcat(line, "\n");
    send(line);
}

static void a_result_replaced_by_serial_model_is_not_in_use(void)
{
    plant_t p;
    uint32_t tuned[HEAT_CONSTANTS];
    saved_result(&p, tuned);
    send("model 31 6.5 2.1 0.0032 0.25\n");
    until_marked(MINE, false);
    serial_model(tuned); /* The same five again, however they got there. */
    until_marked(tuned, true);
}

static void a_result_replaced_by_model_default_is_not_in_use(void)
{
    plant_t p;
    uint32_t tuned[HEAT_CONSTANTS];
    saved_result(&p, tuned);
    send("model default\n");
    until_marked(settings_default_heat_model(), false);
}

/* Left with BACK while fitting, so the result has not been acknowledged and AUTO TUNE opens on it. */
static void a_result_reopened_after_restore_defaults_is_not_in_use(void)
{
    plant_t p;
    boot_oven(&p, 12, 1.0f);
    open_tune();
    press_start();
    run_to_end(&p);
    tap(OK_START_Pin); /* BACK to SETUP. */
    fit_to_end(&p);
    CHECK(tune_outcome(NULL) == TUNE_SAVED);
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* HEATER MODEL. */
    tap(UP_Pin);
    tap(OK_START_Pin); /* RESTORE DEFAULTS. */
    CHECK(in_use(settings_default_heat_model()));
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(setup_selected(SET_AUTO_TUNE));
    tap(OK_START_Pin);
    CHECK(title() && row(1U, "SAVED") && measured_view());
    tap(DOWN_Pin);
    CHECK(title() && row(1U, "SAVED") && row(3U, "ELEMENT S") && marked_in_use(false) && ok_box());
}

/* Bytes from the serial line with no pass of the main loop between them. */
static void type(const char *text)
{
    for (; *text; ++text)
        host_usart_receive((uint8_t)*text, USART_SR_RXNE);
}

/* A panel run whose fit finishes while a half typed serial line holds its report back. */
static void finished_fit_unreported(plant_t *p, uint32_t tuned[HEAT_CONSTANTS])
{
    boot_oven(p, 12, 1.0f);
    open_tune();
    press_start();
    run_to_end(p);
    type("x");
    passes(4U);
    wire_len = 0;
    wire[0] = '\0';
    for (unsigned i = 0; tune_fitting(); ++i) {
        CHECK(i < 100000U); /* Only stops a hung test. */
        cycle(p);
    }
    CHECK(tune_outcome(NULL) == TUNE_SAVED && tune_report_pending() && !strstr(wire, "# tune"));
    memcpy(tuned, settings_get_heat_model(), HEAT_CONSTANTS * sizeof *tuned);
}

/* The three report lines, in order, with the constants that run found. */
static void the_report_arrives(plant_t *p, const uint32_t *tuned)
{
    fit_to_end(p); /* Until nothing is waiting to be sent. */
    char expected[128];
    commands_format_model(expected, sizeof expected, "# tune new", tuned, "\n");
    const char *old = strstr(wire, "# tune old model ");
    CHECK(old != NULL);
    const char *fresh = strstr(old, expected);
    CHECK(fresh != NULL && strstr(fresh, "# tune saved, fit error "));
}

static void the_report_survives_a_panel_restore(void)
{
    plant_t p;
    uint32_t tuned[HEAT_CONSTANTS];
    finished_fit_unreported(&p, tuned);
    tap(OK_START_Pin); /* OK BACK on the result. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* HEATER MODEL. */
    tap(UP_Pin);
    tap(OK_START_Pin); /* RESTORE DEFAULTS. */
    CHECK(in_use(settings_default_heat_model()) && !strstr(wire, "# tune"));
    CHECK(tune_report_pending());
    type("\n");
    the_report_arrives(&p, tuned);
}

static void the_report_survives_serial_model_default(void)
{
    plant_t p;
    uint32_t tuned[HEAT_CONSTANTS];
    finished_fit_unreported(&p, tuned);
    type("\nmodel default\n"); /* Both lines are in before the oven reads either, so the command goes first. */
    for (unsigned i = 0; !in_use(settings_default_heat_model()); ++i) {
        CHECK(i < 100U);
        pass();
    }
    CHECK(!strstr(wire, "# tune"));
    the_report_arrives(&p, tuned);
}

static void the_report_survives_a_latched_stop(void)
{
    plant_t p;
    uint32_t tuned[HEAT_CONSTANTS];
    finished_fit_unreported(&p, tuned);
    host_adc_fail[6] = 1;
    cycles(&p, 20U);
    CHECK(supervisor_stop()->cause == STOP_CJ && !strstr(wire, "# tune"));
    CHECK(tune_report_pending());
    type("\n");
    the_report_arrives(&p, tuned);
}

/* The oven as it was before the run, as far as auto-tune can tell. */
static void cool(plant_t *p)
{
    p->chamber[0] = p->chamber[1] = p->probe[0] = p->probe[1] = AMBIENT_C;
    p->walls = p->fan_state = 0.0f;
    p->element = ELEMENT_START;
    for (unsigned i = 0; app_tune_refusal() != APP_START_OK; ++i) {
        CHECK(i < 100U);
        cycle(p);
    }
    cycles(p, 400U); /* The filtered readings have come to rest too. */
}

static void a_new_tune_clears_an_unsent_report(void)
{
    plant_t p;
    uint32_t tuned[HEAT_CONSTANTS];
    finished_fit_unreported(&p, tuned);
    tap(OK_START_Pin); /* OK BACK on the result. */
    cool(&p);
    tap(OK_START_Pin);
    CHECK(ready_page(0U) && tune_report_pending());
    wire_len = 0;
    wire[0] = '\0';
    press_start();
    CHECK(!tune_report_pending());
    type("\n");
    cycles(&p, 40U);
    CHECK(app_get_status()->tuning && !strstr(wire, "# tune"));
}

/* The tune's last stage runs the fan, so its running page raises the alert too. The readings are set once the fan is
 * on: the left falls 1 C a cycle and the right hardly at all. */
static void sides_apart_show_on_the_running_page(void)
{
    plant_t p;
    boot_oven(&p, 0U, 1.0f);
    open_tune();
    press_start();
    for (unsigned i = 0; !fan_pin(); ++i) {
        CHECK(i < 4000U && app_get_status()->tuning);
        cycle(&p);
    }
    CHECK(!row(2U, "SIDES APART"));
    host_model_lost_off = 1;
    for (unsigned i = 0; !supervisor_sides_apart(); ++i) {
        CHECK(i < 200U && fan_pin() && app_get_status()->tuning);
        host_adc[0] = (uint16_t)(host_adc[0] - 7U);
        host_adc[2] = (uint16_t)(host_adc[2] - 1U);
        sensors_filter_reset();
        pass();
        host_tick += 240U;
    }
    passes(2U);
    CHECK(title() && row(2U, "SIDES APART") && !heat_pin());
}

int main(void)
{
    int failed = test_case("AUTO TUNE opens with the cursor on BACK", the_page_opens_on_back);
    failed |= test_case("START has the guards of every heat start", start_has_the_guards_of_every_heat_start);
    failed |= test_case("each refusal says why and starts nothing", each_refusal_says_why);
    failed |= test_case("a latched stop or a run is on its own screen", a_stop_or_a_run_hides_the_page);
    failed |= test_case("STOP acts on the pass the press registers", stop_acts_on_the_pass_the_press_registers);
    failed |= test_case("a run from the panel is shown, fitted with the page open and saved",
                        a_run_from_the_panel_is_shown_and_saved);
    failed |= test_case("leaving the page does not stop the fit", leaving_the_page_does_not_stop_the_fit);
    failed |= test_case("a latched stop shows not saved", a_latched_stop_shows_not_saved);
    failed |= test_case("a rough fit keeps the old constants and says why", a_rough_fit_shows_why);
    failed |= test_case("a stuck probe and a failed write say why", a_stuck_probe_and_a_failed_write_show_why);
    failed |= test_case("a serial tune uses the same page", a_serial_tune_uses_the_same_page);
    failed |= test_case("HEATER MODEL shows the constants in use", the_model_page_shows_the_constants_in_use);
    failed |= test_case("RESTORE DEFAULTS saves all five", restore_defaults_saves_all_five);
    failed |= test_case("a failed save keeps the old constants", a_failed_save_keeps_the_old_constants);
    failed |= test_case("only a saved restore drops a fit", only_a_saved_restore_drops_the_fit);
    failed |= test_case("a fit ending under HEATER MODEL takes the press", a_fit_ending_under_the_page_takes_the_press);
    failed |= test_case("a result replaced by serial `model` is NOT IN USE",
                        a_result_replaced_by_serial_model_is_not_in_use);
    failed |= test_case("a result replaced by `model default` is NOT IN USE",
                        a_result_replaced_by_model_default_is_not_in_use);
    failed |= test_case("a result reopened after RESTORE DEFAULTS is NOT IN USE",
                        a_result_reopened_after_restore_defaults_is_not_in_use);
    failed |= test_case("a finished fit's report survives RESTORE DEFAULTS", the_report_survives_a_panel_restore);
    failed |= test_case("a finished fit's report survives `model default`", the_report_survives_serial_model_default);
    failed |= test_case("a finished fit's report survives a latched stop", the_report_survives_a_latched_stop);
    failed |= test_case("a new tune clears an unsent report", a_new_tune_clears_an_unsent_report);
    failed |= test_case("sides apart in the fan stage show on the running page", sides_apart_show_on_the_running_page);
    return failed;
}
