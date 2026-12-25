/* AUTO TUNE's probe offsets and cooling report: what a cold sample after switch-on replaces, what it keeps and why.
 * The whole application runs on a simulated oven whose probes read high by a fixed error. Everything is read from
 * the settings, the flash, the LCD and the serial line, and the sample is disturbed at the pins and the ADC. Time is
 * the simulated tick. */
#include "screen.h"
#include "plant.h"
#include "settings.h"
#include "tune.h"
#include "tune_ovens.h"
#include "ui.h"

/* Raw probe codes, and what they are in a cold oven: the right one is the 11.2 C this oven's right probe reads. */
#define LEFT_CODE 30  /* 4.4 C over the junction. */
#define RIGHT_CODE 77 /* 11.2 C. */
#define JUNCTION 226  /* C x10, as plant_reset sets it. */

/* Everything the firmware has sent on the serial line. */
static char wire[1 << 16];
static size_t wire_len;
static uint32_t booted;

static void drain(void)
{
    int byte;
    while ((byte = host_usart_step()) >= 0)
        if (wire_len + 1U < sizeof wire)
            wire[wire_len++] = (char)byte;
    wire[wire_len] = '\0';
}

static void pass(void)
{
    host_tick += 10U;
    app_task(host_tick);
    drain();
}

static void key(uint16_t pin, bool down)
{
    if (down)
        GPIOB->IDR &= ~pin;
    else
        GPIOB->IDR |= pin;
    for (unsigned i = 0; i < 4U; ++i)
        pass();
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
            for (unsigned i = 0; i < 20U; ++i)
                pass();
    }
}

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

/* The code that reads this junction temperature. */
static uint16_t junction_code(int c_x10)
{
    for (uint16_t code = 500; code < 3000; ++code)
        if (temps_cold_junction_mv_to_temp_c_x10((uint32_t)code * 3300U / 4095U) == c_x10)
            return code;
    CHECK(!"no code reads that temperature");
    return 0;
}

/* Power on with these reset flags, the probes standing at these codes, the offsets stored as given. */
static void boot(plant_t *p, uint32_t reset, int left_code, int right_code, int left_offset, int right_offset)
{
    plant_reset(p, &OVENS[23], 1.0f, 1.0f);
    p->view = &VIEWS[12];
    p->code[0] = left_code;
    p->code[1] = right_code;
    plant_sample(p);
    RCC->CSR = reset;
    booted = host_tick;
    app_init();
    settings_set_left_calibration(1000, (int16_t)left_offset);
    settings_set_right_calibration(1000, (int16_t)right_offset);
    CHECK(settings_save() != SETTINGS_SAVE_FAILED);
}

/* Past the sample's 240 control cycles. */
static void sample(plant_t *p) { cycles(p, 260U); }

/* The probes follow the simulated oven again, reading what they read, so that a run can heat them. */
static void release(plant_t *p)
{
    for (unsigned i = 0; i < 2U; ++i)
        if (p->code[i] >= 0) {
            p->error[i] = p->code[i] * CODE_C;
            p->code[i] = -1;
        }
}

static void open_tune(plant_t *p)
{
    send("\n");
    cycles(p, 16U); /* The start screen leaves by itself. */
    open_setup(tap, SET_AUTO_TUNE);
    tap(OK_START_Pin);
    CHECK(lcd_text(0U, 0U, "AUTO TUNE", false));
}

/* START from the READY page, past the start guard. */
static void press_start(plant_t *p)
{
    cycles(p, 4U);
    tap(UP_Pin);
    tap(OK_START_Pin);
    CHECK(app_get_status()->tuning);
}

static void run_to_end(plant_t *p)
{
    for (unsigned i = 0; app_get_status()->tuning; ++i) {
        CHECK(i < 8000U); /* Only stops a hung test. */
        cycle(p);
    }
}

static void fit_to_end(plant_t *p)
{
    for (unsigned i = 0; tune_fitting() || tune_report_pending(); ++i) {
        CHECK(i < 100000U && !heat_pin()); /* Only stops a hung test. */
        cycle(p);
    }
    cycles(p, 8U);
}

static void tune(plant_t *p)
{
    release(p);
    open_tune(p);
    wire_len = 0;
    press_start(p);
    run_to_end(p);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    fit_to_end(p);
}

/* The simulated oven back at room temperature, and the filtered readings at rest. */
static void cool(plant_t *p)
{
    p->chamber[0] = p->chamber[1] = p->probe[0] = p->probe[1] = AMBIENT_C;
    p->walls = p->fan_state = 0.0f;
    p->element = ELEMENT_START;
    cycles(p, 400U);
}

static int left_offset(void) { return settings_get()->left_offset_c_x10; }
static int right_offset(void) { return settings_get()->right_offset_c_x10; }

/* The one hint, on either view of a finished fit's result. */
static bool more_hint(void) { return small_text(81U, 1U, "UP/DOWN MORE", false); }

static bool blank_row(unsigned page)
{
    for (unsigned x = 0; x < 108U; ++x)
        if (host_lcd[page][x])
            return false;
    return true;
}

/* A side's two rows: its offset, and under it the reason or the condition. */
static bool side_rows(unsigned side, const char *head, const char *under)
{
    unsigned page = 2U + 2U * side;
    return lcd_text(page, 0U, head, false) && (under ? lcd_text(page + 1U, 12U, under, false) : blank_row(page + 1U));
}

/* The report line starting so, whole and under 128 bytes; there is exactly one. */
static bool said(const char *line)
{
    const char *at = strstr(wire, line);
    return at != NULL && (at == wire || at[-1] == '\n') && strlen(line) < 128U && strstr(at + 1, line) == NULL;
}

/* The report's lines are each there once, in their order, the verdict last. */
static void report_is_in_order(void)
{
    static const char *const starts[] = {"# tune old model ", "# tune new model ", "# tune offset left ",
                                         "# tune offset right ", "# tune cooling: fan 100 %, fall ", "fit error "};
    const char *last = wire;
    for (unsigned i = 0; i < sizeof starts / sizeof starts[0]; ++i) {
        const char *at = strstr(last, starts[i]);
        CHECK(at != NULL);
        last = at + 1;
    }
    CHECK(strstr(last, "# tune") == NULL);
}

/* This oven: the right probe reads 11.2 C high, the left stands at the input's zero floor. The junction drifts down
 * 0.6 C in the first minute, as it did there. */
static void a_cold_switch_on_replaces_the_offset(void)
{
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF | RCC_CSR_PINRSTF, 0, RIGHT_CODE, 0, 0);
    cycles(&p, 120U);
    host_adc[6] = junction_code(JUNCTION - 6);
    cycles(&p, 140U);
    host_adc[6] = junction_code(JUNCTION);
    release(&p);
    open_tune(&p);
    wire_len = 0;
    press_start(&p);

    /* The fan stage's cooling, watched from outside. */
    float rest[2] = {app_get_status()->temps.left_c_x10, app_get_status()->temps.right_c_x10};
    float first = 0.0f, last = 0.0f, gap = 0.0f;
    unsigned fanned = 0;
    for (unsigned i = 0; app_get_status()->tuning; ++i) {
        CHECK(i < 8000U); /* Only stops a hung test. */
        cycle(&p);
        if (!fan_pin())
            continue;
        float left = app_get_status()->temps.left_c_x10, right = app_get_status()->temps.right_c_x10;
        last = (left + right) * 0.05f;
        if (fanned++ == 0U)
            first = last;
        float apart = fabsf((left - rest[0]) - (right - rest[1])) * 0.1f;
        gap = apart > gap ? apart : gap;
    }
    CHECK(fanned > 40U && supervisor_stop()->cause == STOP_NONE);
    unsigned erases = host_flash_erases;
    fit_to_end(&p);
    CHECK(tune_outcome(NULL) == TUNE_SAVED);
    CHECK(host_flash_erases == erases + 1U); /* Offsets and constants in one write. */
    CHECK(right_offset() == -112 && left_offset() == 0);

    CHECK(said("# tune offset left 0.0 kept: at zero floor\n"));
    CHECK(said("# tune offset right 0.0 now -11.2 C\n"));
    CHECK(said("# tune offsets assume the oven was switched off for at least 2 hours before this switch-on\n"));
    report_is_in_order();

    int whole, hundredths, gap_c, gap_tenth;
    CHECK(sscanf(strstr(wire, "# tune cooling:"),
                 "# tune cooling: fan 100 %%, fall %d.%d C/s, sides up to %d.%d C apart", &whole, &hundredths, &gap_c,
                 &gap_tenth) == 4);
    float rate = whole + hundredths * 0.01f, widest = gap_c + gap_tenth * 0.1f;
    float watched = (first - last) / (fanned * 0.25f);
    printf("  cooling: reported %.2f C/s and %.1f C apart, watched %.2f C/s and %.1f C\n", rate, widest, watched, gap);
    CHECK(rate > 0.1f && fabsf(rate - watched) < 0.1f);
    CHECK(fabsf(widest - gap) < 1.5f);

    CHECK(more_hint());
    CHECK(lcd_text(1U, 0U, "SAVED", false));
    CHECK(side_rows(0U, "L 0.0 KEPT", "AT ZERO FLOOR"));
    CHECK(side_rows(1U, "R 0.0 NOW -11.2", "IF IT WAS OFF 2H"));
    char line[24];
    snprintf(line, sizeof line, "FALL %d.%02dC/S", whole, hundredths);
    CHECK(lcd_text(6U, 0U, line, false));
    snprintf(line, sizeof line, "GAP %dC", (int)(widest + 0.5f));
    CHECK(lcd_text(7U, 0U, line, false));
    CHECK(side_box(49U, 63U, true));

    /* The constants are the other view, either button there and back. */
    static const uint16_t keys[] = {UP_Pin, DOWN_Pin};
    for (unsigned i = 0; i < 2U; ++i) {
        tap(keys[i]);
        CHECK(lcd_text(2U, 0U, "NEW CONSTANTS:", false) && lcd_text(3U, 0U, "ELEMENT S", false));
        CHECK(small_text(84U, 9U, "IN USE", false) && lcd_text(1U, 0U, "SAVED", false) && more_hint());
        tap(keys[1U - i]);
        CHECK(side_rows(1U, "R 0.0 NOW -11.2", "IF IT WAS OFF 2H"));
    }

    cool(&p);
    int cj = app_get_status()->temps.cj_c_x10;
    CHECK(abs(app_get_status()->temps.right_c_x10 - cj) <= 2);
    uint32_t model[HEAT_CONSTANTS];
    memcpy(model, settings_get_heat_model(), sizeof model);
    CHECK(memcmp(model, settings_default_heat_model(), sizeof model) != 0);
    tap(OK_START_Pin); /* OK leaves as before. */
    CHECK(setup_selected(SET_AUTO_TUNE));
    app_init();
    CHECK(right_offset() == -112 && left_offset() == 0);
    CHECK(memcmp(model, settings_get_heat_model(), sizeof model) == 0);
}

/* The new offset is for the gain stored at the save: shown = (junction + rise) * gain + offset. */
static void the_offset_fits_the_stored_gain(void)
{
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF, LEFT_CODE, RIGHT_CODE, 20, -30);
    sample(&p);
    settings_set_right_calibration(1050, -30);
    tune(&p);
    /* 226 - (226 + 112) * 1.05 = -128.9, and the left side is replaced too. */
    CHECK(right_offset() == -129 && left_offset() == -44);
    CHECK(said("# tune offset left 2.0 now -4.4 C\n") && said("# tune offset right -3.0 now -12.9 C\n"));
    CHECK(said("# tune offsets assume the oven was switched off for at least 2 hours before this switch-on\n"));
    CHECK(side_rows(0U, "L 2.0 NOW -4.4", "IF IT WAS OFF 2H"));
    CHECK(side_rows(1U, "R -3.0 NOW -12.9", "IF IT WAS OFF 2H"));
    cool(&p);
    int cj = app_get_status()->temps.cj_c_x10;
    CHECK(abs(app_get_status()->temps.left_c_x10 - cj) <= 2);
    CHECK(abs(app_get_status()->temps.right_c_x10 - cj) <= 2);
}

/* The first readings after a power-on come before the ADC and the filter have settled. Here 6 s of them are off by
 * more than any limit, both probes and the junction, with one right sample at the floor. */
static void the_first_readings_are_not_measured(void)
{
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF, LEFT_CODE, RIGHT_CODE, 20, -30);
    p.code[0] = LEFT_CODE + 7; /* 1 C high, and the right 1 C low. */
    p.code[1] = RIGHT_CODE - 7;
    plant_sample(&p);
    host_adc[6] = junction_code(JUNCTION + 20);
    app_init(); /* Switched on reading so. */
    p.code[1] = 0;
    cycle(&p);
    p.code[1] = RIGHT_CODE - 7;
    cycles(&p, 22U);
    p.code[0] = LEFT_CODE;
    p.code[1] = RIGHT_CODE;
    host_adc[6] = junction_code(JUNCTION);
    sample(&p);
    tune(&p);
    CHECK(said("# tune offset left 2.0 now -4.4 C\n") && said("# tune offset right -3.0 now -11.2 C\n"));
    CHECK(left_offset() == -44 && right_offset() == -112);
}

/* Each way a side can fail its sample, and two that must not fail it. */
enum {
    PIN_RESET, SOFTWARE_RESET, HEAT_IN_THE_WINDOW, WARM_BOARD, JUNCTION_DRIFTS, RIGHT_DRIFTS, WARM_CHAMBER,
    RIGHT_UNREADABLE, JUNCTION_UNREADABLE, LEFT_AT_FLOOR_ONCE, RIGHT_TOO_FAR, RIGHT_AT_THE_LIMIT,
    RIGHT_PAST_THE_LIMIT, BOARD_IN_F, TOO_FAR_IN_F, HEATED_AFTER_THE_WINDOW, SMALL_DRIFT_AFTER,
    HEAT_WHILE_SETTLING, CASES
};

typedef struct
{
    const char *name;
    const char *why[2];    /* The serial reason; NULL: the side is replaced. */
    const char *screen[2]; /* The same on the screen. */
    int right_code, right_new;
} case_t;

#define NOT_ON {"not a switch-on", "not a switch-on"}, {"NOT A SWITCH-ON", "NOT A SWITCH-ON"}
static const case_t CASE[CASES] = {
    [PIN_RESET] = {"a reset by the pin", NOT_ON, RIGHT_CODE, 0},
    [SOFTWARE_RESET] = {"a software reset", NOT_ON, RIGHT_CODE, 0},
    [HEAT_IN_THE_WINDOW] = {"heat before 60 s", {"heated too soon", "heated too soon"},
                            {"HEATED TOO SOON", "HEATED TOO SOON"}, RIGHT_CODE, 0},
    [WARM_BOARD] = {"a board at 36 C", {"board over 35c", "board over 35c"},
                    {"BOARD OVER 35C", "BOARD OVER 35C"}, RIGHT_CODE, 0},
    [JUNCTION_DRIFTS] = {"the junction drifts 1.5 C", {"reading moved", "reading moved"},
                         {"READING MOVED", "READING MOVED"}, RIGHT_CODE, 0},
    [RIGHT_DRIFTS] = {"the right reading drifts 1 C", {NULL, "reading moved"}, {NULL, "READING MOVED"},
                      RIGHT_CODE, 0},
    [WARM_CHAMBER] = {"a chamber cooling 1.5 C after the window", {"reading moved", "reading moved"},
                      {"READING MOVED", "READING MOVED"}, RIGHT_CODE, 0},
    [RIGHT_UNREADABLE] = {"one unreadable right sample", {NULL, "probe unreadable"}, {NULL, "PROBE UNREADABLE"},
                          RIGHT_CODE, 0},
    [JUNCTION_UNREADABLE] = {"one unreadable junction sample", {"cj unreadable", "cj unreadable"},
                             {"CJ UNREADABLE", "CJ UNREADABLE"}, RIGHT_CODE, 0},
    [LEFT_AT_FLOOR_ONCE] = {"one left sample at the floor", {"at zero floor", NULL}, {"AT ZERO FLOOR", NULL},
                            RIGHT_CODE, -112},
    [RIGHT_TOO_FAR] = {"right 25 C high", {NULL, "over 20c off"}, {NULL, "OVER 20C OFF"}, 171, 0},
    [RIGHT_AT_THE_LIMIT] = {"right 20.0 C high", {NULL, NULL}, {NULL, NULL}, 137, -200},
    [RIGHT_PAST_THE_LIMIT] = {"right 20.1 C high", {NULL, "over 20c off"}, {NULL, "OVER 20C OFF"}, 138, 0},
    [BOARD_IN_F] = {"a warm board, in F", {"board over 35c", "board over 35c"},
                    {"BOARD OVER 95F", "BOARD OVER 95F"}, RIGHT_CODE, 0},
    [TOO_FAR_IN_F] = {"right 25 C high, in F", {NULL, "over 20c off"}, {NULL, "OVER 36F OFF"}, 171, 0},
    [HEATED_AFTER_THE_WINDOW] = {"heat after the window freezes the sample", {NULL, NULL}, {NULL, NULL},
                                 RIGHT_CODE, -112},
    [SMALL_DRIFT_AFTER] = {"0.7 C of drift after the window keeps the measurement", {NULL, NULL}, {NULL, NULL},
                           RIGHT_CODE, -112},
    [HEAT_WHILE_SETTLING] = {"heat in the first 8 s", {"heated too soon", "heated too soon"},
                             {"HEATED TOO SOON", "HEATED TOO SOON"}, RIGHT_CODE, 0},
};

/* A short hold: the heater comes on and is stopped, and its page is left. */
static void heat_and_stop(plant_t *p)
{
    send("\n");
    send("bake 100\n");
    for (unsigned i = 0; !heat_pin(); ++i) {
        CHECK(i < 100U); /* Only stops a hung test. */
        cycle(p);
    }
    send("stop\n");
    CHECK(!heat_pin() && !control_get_status()->enabled);
    cycles(p, 4U);
    tap(OK_START_Pin); /* BACK */
    CHECK(main_menu(MENU_SELECT));
}

static void one_case(unsigned index, void *out)
{
    const case_t *one = &CASE[index];
    bool fahrenheit = index == BOARD_IN_F || index == TOO_FAR_IN_F;
    bool far = one->right_code > RIGHT_CODE;
    int old_right = far ? -100 : -30;
    uint32_t reset = index == PIN_RESET ? RCC_CSR_PINRSTF
                     : index == SOFTWARE_RESET ? RCC_CSR_SFTRSTF : RCC_CSR_PORRSTF;
    plant_t p;
    (void)out;
    boot(&p, reset, LEFT_CODE, one->right_code, 20, old_right);
    if (index == WARM_BOARD || index == BOARD_IN_F) {
        host_adc[6] = junction_code(360);
        app_init(); /* The board is warm from the first sample on. */
    }
    if (fahrenheit) {
        settings_set_display_units_f(1);
        app_refresh_settings_display();
    }
    if (index == HEAT_WHILE_SETTLING) {
        heat_and_stop(&p);
        CHECK(host_tick - booted < 8000U); /* The settle time, a requirement time: the heat was inside it. */
    }
    cycles(&p, 100U);
    if (index == HEAT_IN_THE_WINDOW)
        heat_and_stop(&p);
    else if (index == JUNCTION_DRIFTS)
        host_adc[6] = junction_code(JUNCTION - 15);
    else if (index == RIGHT_DRIFTS)
        p.code[1] += 7;
    else if (index == LEFT_AT_FLOOR_ONCE)
        p.code[0] = 0;
    if (index == RIGHT_UNREADABLE || index == JUNCTION_UNREADABLE)
        host_adc_fail[index == RIGHT_UNREADABLE ? 2 : 6] = 1;
    cycle(&p);
    memset(host_adc_fail, 0, sizeof host_adc_fail);
    if (index == LEFT_AT_FLOOR_ONCE)
        p.code[0] = LEFT_CODE;
    sample(&p);
    host_adc[6] = junction_code(JUNCTION);
    if (index == HEATED_AFTER_THE_WINDOW)
        heat_and_stop(&p);
    /* Both sides read less than over the window: by 1.5 C, past the 1 C allowed, or by 0.7 C, within it. */
    int less = index == WARM_CHAMBER || index == HEATED_AFTER_THE_WINDOW ? 10 : index == SMALL_DRIFT_AFTER ? 5 : 0;
    p.code[0] -= less;
    p.code[1] -= less;
    cycles(&p, 40U);
    CHECK(supervisor_stop()->cause == STOP_NONE && left_offset() == 20 && right_offset() == old_right);
    tune(&p);
    CHECK(tune_outcome(NULL) == TUNE_SAVED);

    int right_new = one->right_new ? one->right_new : -112;
    CHECK(left_offset() == (one->why[0] ? 20 : -44));
    CHECK(right_offset() == (one->why[1] ? old_right : right_new));
    for (unsigned side = 0; side < 2U; ++side) {
        char expected[128];
        int old = side ? old_right : 20, now = side ? right_new : -44;
        const char *name = side ? "right" : "left", *sign = old < 0 ? "-" : "";
        if (one->why[side])
            snprintf(expected, sizeof expected, "# tune offset %s %s%d.%d kept: %s\n", name, sign, abs(old) / 10,
                     abs(old) % 10, one->why[side]);
        else
            snprintf(expected, sizeof expected, "# tune offset %s %s%d.%d now %s%d.%d C\n", name, sign,
                     abs(old) / 10, abs(old) % 10, now < 0 ? "-" : "", abs(now) / 10, abs(now) % 10);
        CHECK(said(expected));
        if (fahrenheit) { /* A difference of temperatures: nine fifths. */
            old = (old * 9 + (old < 0 ? -2 : 2)) / 5;
            now = (now * 9 + (now < 0 ? -2 : 2)) / 5;
            sign = old < 0 ? "-" : "";
        }
        if (one->why[side])
            snprintf(expected, sizeof expected, "%c %s%d.%d KEPT", side ? 'R' : 'L', sign, abs(old) / 10,
                     abs(old) % 10);
        else
            snprintf(expected, sizeof expected, "%c %s%d.%d NOW %s%d.%d", side ? 'R' : 'L', sign, abs(old) / 10,
                     abs(old) % 10, now < 0 ? "-" : "", abs(now) / 10, abs(now) % 10);
        CHECK(side_rows(side, expected, one->why[side] ? one->screen[side] : "IF IT WAS OFF 2H"));
    }
    CHECK((strstr(wire, "# tune offsets assume") != NULL) == (!one->why[0] || !one->why[1]));
    report_is_in_order();
}

static void each_disqualification_keeps_the_offset_and_says_why(void)
{
    int failed = 0;
    for (unsigned i = 0; i < CASES; ++i) {
        fflush(NULL);
        pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            one_case(i, NULL);
            _exit(0);
        }
        int status;
        CHECK(waitpid(child, &status, 0) == child);
        bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        printf("  %s %s\n", ok ? "ok  " : "FAIL", CASE[i].name);
        failed |= !ok;
    }
    CHECK(!failed);
}

/* A stopped tune, and one refused, change no offset and write nothing. */
static void a_stopped_or_refused_tune_changes_nothing(void)
{
    static uint8_t flash[HOST_FLASH_SIZE];
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF, LEFT_CODE, RIGHT_CODE, 20, -30);
    sample(&p);
    release(&p);
    open_tune(&p);
    memcpy(flash, host_flash, sizeof flash);
    wire_len = 0;
    press_start(&p);
    cycles(&p, 800U);
    CHECK(app_get_status()->tuning);
    send("stop\n");
    cycles(&p, 100U);
    CHECK(!app_get_status()->tuning && !tune_fitting() && !strstr(wire, "# tune"));
    CHECK(lcd_text(1U, 0U, "NOT SAVED", false) && lcd_text(2U, 0U, "TUNE CUT SHORT", false));
    tap(UP_Pin); /* It has one view, and no hint of another. */
    CHECK(lcd_text(2U, 0U, "TUNE CUT SHORT", false));
    for (unsigned x = 81U; x < 128U; ++x)
        CHECK((host_lcd[0][x] & 0x3eU) == 0U);

    cool(&p);
    p.error[1] = 28.0f; /* Too hot to start. More than 20 C up with the heat off would latch a stop. */
    cycles(&p, 100U);
    send("tune\n");
    CHECK(strstr(wire, "# error: too hot\n") && !app_get_status()->tuning);
    CHECK(left_offset() == 20 && right_offset() == -30 && memcmp(flash, host_flash, sizeof flash) == 0);
}

/* A fit too rough to keep the constants keeps the offsets too. */
static void a_tune_not_saved_keeps_both_offsets(void)
{
    static uint8_t flash[HOST_FLASH_SIZE];
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF, LEFT_CODE, RIGHT_CODE, 20, -30);
    sample(&p);
    release(&p);
    host_model_lost_off = 1; /* The disturbance would stop the run; the subject is the fit. */
    open_tune(&p);
    memcpy(flash, host_flash, sizeof flash);
    wire_len = 0;
    press_start(&p);
    for (unsigned k = 0; app_get_status()->tuning; ++k) {
        p.gain[0] = p.gain[1] = k / 40U % 2U ? 0.8f : 1.0f;
        cycle(&p);
        CHECK(k < 8000U);
    }
    fit_to_end(&p);
    CHECK(tune_outcome(NULL) == TUNE_TOO_ROUGH);
    CHECK(left_offset() == 20 && right_offset() == -30 && memcmp(flash, host_flash, sizeof flash) == 0);
    CHECK(said("# tune offset left 2.0 kept\n") && said("# tune offset right -3.0 kept\n"));
    CHECK(!strstr(wire, "# tune offsets assume") && strstr(wire, "# tune kept old: error over 2.5 C, "));
    report_is_in_order();
    /* It opens on the reason. */
    CHECK(lcd_text(1U, 0U, "KEPT OLD", false) && lcd_text(2U, 0U, "ERROR OVER 2.5C", false) && more_hint());
    tap(DOWN_Pin);
    CHECK(lcd_text(1U, 0U, "KEPT OLD", false) && more_hint());
    CHECK(side_rows(0U, "L 2.0 KEPT", NULL) && side_rows(1U, "R -3.0 KEPT", NULL));
    tap(UP_Pin);
    CHECK(lcd_text(2U, 0U, "ERROR OVER 2.5C", false));
}

/* Offsets and constants go in one write: when it fails neither changes, in use or stored; when a retry succeeds both
 * do, and the report still names the offsets from before. */
static void offsets_and_constants_are_saved_together(void)
{
    static uint8_t flash[HOST_FLASH_SIZE];
    for (unsigned recovers = 0; recovers < 2U; ++recovers) {
        plant_t p;
        boot(&p, RCC_CSR_PORRSTF, LEFT_CODE, RIGHT_CODE, 20, -30);
        CHECK(settings_set_heat_model(settings_default_heat_model()) && settings_save() != SETTINGS_SAVE_FAILED);
        sample(&p);
        release(&p);
        open_tune(&p);
        wire_len = 0;
        press_start(&p);
        run_to_end(&p);
        memcpy(flash, host_flash, sizeof flash);
        unsigned erases = host_flash_erases;
        host_flash_fail_erase = 1;
        if (recovers) {
            for (unsigned i = 0; host_flash_erases < erases + 3U; ++i) {
                CHECK(i < 100000U); /* Only stops a hung test. */
                cycle(&p);
                CHECK(left_offset() == 20 && right_offset() == -30);
            }
            host_flash_fail_erase = 0;
        }
        fit_to_end(&p);
        host_flash_fail_erase = 0;
        bool saved = memcmp(settings_get_heat_model(), settings_default_heat_model(),
                            HEAT_CONSTANTS * sizeof(uint32_t)) != 0;
        CHECK(saved == (recovers != 0U));
        CHECK(left_offset() == (recovers ? -44 : 20) && right_offset() == (recovers ? -112 : -30));
        CHECK(said(recovers ? "# tune offset right -3.0 now -11.2 C\n" : "# tune offset right -3.0 kept\n"));
        CHECK(said(recovers ? "# tune offset left 2.0 now -4.4 C\n" : "# tune offset left 2.0 kept\n"));
        report_is_in_order();
        if (!recovers) {
            CHECK(tune_outcome(NULL) == TUNE_NOT_SAVED && memcmp(flash, host_flash, sizeof flash) == 0);
            CHECK(lcd_text(1U, 0U, "NOT SAVED", false) && lcd_text(2U, 0U, "FLASH WRITE FAILED", false));
            tap(UP_Pin);
            CHECK(side_rows(1U, "R -3.0 KEPT", NULL));
        }
        app_init();
        CHECK(left_offset() == (recovers ? -44 : 20) && right_offset() == (recovers ? -112 : -30));
    }
}

/* The heater first comes on. The sample needs 60 s from switch-on, a requirement time. */
static uint32_t first_heat_after_boot(plant_t *p)
{
    for (unsigned i = 0; !heat_pin(); ++i) {
        CHECK(i < 1000U && app_get_status()->tuning); /* Only stops a hung test. */
        cycle(p);
    }
    return host_tick - booted;
}

#define WINDOW_END_MS 59750U /* The 240th sample, 250 ms apart from the one at start-up. */

static void a_tune_started_early_waits_for_the_sample(void)
{
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF, LEFT_CODE, RIGHT_CODE, 0, 0);
    release(&p);
    send("\n");
    wire_len = 0;
    send("tune\n");
    CHECK(app_get_status()->tuning);
    CHECK(first_heat_after_boot(&p) > WINDOW_END_MS);
    run_to_end(&p);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    fit_to_end(&p);
    CHECK(tune_outcome(NULL) == TUNE_SAVED && left_offset() == -44 && right_offset() == -112);
}

/* No sample to wait for: not after a switch-on, or both sides already failed. */
static void a_tune_does_not_wait_for_a_sample_that_cannot_succeed(void)
{
    for (unsigned failed_already = 0; failed_already < 2U; ++failed_already) {
        plant_t p;
        boot(&p, failed_already ? RCC_CSR_PORRSTF : RCC_CSR_PINRSTF, LEFT_CODE, RIGHT_CODE, 0, 0);
        cycles(&p, 40U); /* Past the settle time, so what is read now counts. */
        if (failed_already) {
            p.code[0] = 0;
            host_adc_fail[2] = 1;
            cycle(&p);
            host_adc_fail[2] = 0;
            p.code[0] = LEFT_CODE;
            cycles(&p, 8U); /* A good reading again, for the start's own check. */
        }
        release(&p);
        send("\n");
        send("tune\n");
        CHECK(app_get_status()->tuning && first_heat_after_boot(&p) < WINDOW_END_MS);
        send("stop\n");
    }
}

/* The fit works on readings above the run's own rest, and nothing changes the offsets before the save: the same oven
 * with the same noise gets the same constants whether or not its offsets are replaced. */
static void the_offsets_do_not_enter_the_fit(void)
{
    typedef struct
    {
        uint32_t model[HEAT_CONSTANTS];
        int left, right;
    } saved_t;
    saved_t saved[2];
    for (unsigned applies = 0; applies < 2U; ++applies) {
        int fd[2];
        CHECK(pipe(fd) == 0);
        fflush(NULL);
        pid_t child = fork(); /* Both from the same state, so with the same noise. */
        CHECK(child >= 0);
        if (child == 0) {
            plant_t p;
            saved_t got;
            boot(&p, applies ? RCC_CSR_PORRSTF : RCC_CSR_PINRSTF, LEFT_CODE, RIGHT_CODE, 20, -30);
            sample(&p);
            tune(&p);
            CHECK(tune_outcome(NULL) == TUNE_SAVED);
            memcpy(got.model, settings_get_heat_model(), sizeof got.model);
            got.left = left_offset();
            got.right = right_offset();
            CHECK(write(fd[1], &got, sizeof got) == (ssize_t)sizeof got);
            _exit(0);
        }
        close(fd[1]);
        CHECK(read(fd[0], &saved[applies], sizeof saved[0]) == (ssize_t)sizeof saved[0]);
        close(fd[0]);
        int status;
        CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    CHECK(saved[0].left == 20 && saved[0].right == -30);
    CHECK(saved[1].left == -44 && saved[1].right == -112);
    CHECK(memcmp(saved[0].model, saved[1].model, sizeof saved[0].model) == 0);
    CHECK(memcmp(saved[0].model, settings_default_heat_model(), sizeof saved[0].model) != 0);
}

/* A probe's offset or gain saved while the fit runs drops the fit: the value written stands and nothing else changes.
 * The rows with no line are edited on the panel, reached from the fitting page's BACK. */
typedef struct
{
    const char *name, *line;
    int row, presses;
    bool drops;
} write_case_t;
static const write_case_t WRITE[] = {
    {"serial left offset while fitting", "setting 9 -5.0\n", 0, 0, true},
    {"serial left gain while fitting", "setting 10 1.100\n", 0, 0, true},
    {"serial right offset while fitting", "setting 11 -5.0\n", 0, 0, true},
    {"serial right gain while fitting", "setting 12 0.900\n", 0, 0, true},
    {"panel right offset while fitting", NULL, SET_RIGHT_OFFSET, 1, true},
    {"panel left gain while fitting", NULL, SET_LEFT_GAIN, 1, true},
    {"panel offset saved unchanged keeps the fit", NULL, SET_RIGHT_OFFSET, 0, false},
    {"another serial setting keeps the fit", "setting 5 50\n", 0, 0, false},
};
static const write_case_t *g_write;

typedef struct
{
    int left, right, left_gain, right_gain;
} calibration_t;

static calibration_t calibration(void)
{
    const settings_data_t *s = settings_get();
    return (calibration_t){s->left_offset_c_x10, s->right_offset_c_x10, s->left_gain_x1000, s->right_gain_x1000};
}

static void a_write_while_fitting(void)
{
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF, LEFT_CODE, RIGHT_CODE, 20, -30);
    sample(&p);
    release(&p);
    open_tune(&p);
    press_start(&p);
    run_to_end(&p);
    cycles(&p, 8U);
    CHECK(tune_fitting());
    uint32_t model[HEAT_CONSTANTS];
    memcpy(model, settings_get_heat_model(), sizeof model);
    calibration_t before = calibration();

    if (g_write->line) {
        wire_len = 0;
        send(g_write->line);
        cycles(&p, 8U);
        CHECK(strstr(wire, "# ") != NULL && strstr(wire, "# error") == NULL);
    } else {
        tap(OK_START_Pin); /* BACK */
        for (unsigned i = 0; !setup_selected((unsigned)g_write->row); ++i) {
            CHECK(i < SET_COUNT);
            tap(UP_Pin);
        }
        tap(OK_START_Pin);
        for (int i = 0; i < g_write->presses; ++i)
            tap(UP_Pin);
        CHECK(tune_fitting());
        tap(OK_START_Pin);
    }
    calibration_t written = calibration();
    bool changed = memcmp(&written, &before, sizeof written) != 0;
    CHECK(changed == g_write->drops); /* The write took, where one was made. */
    CHECK(tune_fitting() == !g_write->drops);
    fit_to_end(&p);
    CHECK(tune_outcome(NULL) == (g_write->drops ? TUNE_CUT_SHORT : TUNE_SAVED));

    for (unsigned loaded = 0; loaded < 2U; ++loaded) { /* In use, then as stored. */
        calibration_t now = calibration();
        if (g_write->drops) {
            CHECK(memcmp(&now, &written, sizeof now) == 0);
            CHECK(memcmp(settings_get_heat_model(), model, sizeof model) == 0);
        } else {
            CHECK(now.left == -44 && now.right == -112);
            CHECK(memcmp(settings_get_heat_model(), model, sizeof model) != 0);
        }
        app_init();
    }
}

/* The save steps the readings while nothing runs. A run or a hold begun in the same cycle the fit ends, the oven still
 * warm from the tune, must run to its end with no stop. */
typedef struct
{
    const char *name;
    int code[2], old[2], measured[2];
    bool profile;
} step_case_t;

static void a_run_after_the_step(const step_case_t *one)
{
    plant_t p;
    boot(&p, RCC_CSR_PORRSTF, one->code[0], one->code[1], one->old[0], one->old[1]);
    sample(&p);
    release(&p);
    open_tune(&p);
    press_start(&p);
    run_to_end(&p);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    float before = shown_average();
    for (unsigned i = 0; tune_fitting(); ++i) {
        CHECK(i < 100000U); /* Only stops a hung test. */
        before = shown_average();
        cycle(&p);
    }
    CHECK(tune_outcome(NULL) == TUNE_SAVED);
    CHECK(left_offset() == one->measured[0] && right_offset() == one->measured[1]);

    CHECK(app_sensor_refusal() == APP_START_OK);
    if (one->profile)
        app_start_profile(host_tick);
    else
        app_start_hold(host_tick, 1500, 300000U); /* 150 C, 300 s from when it is reached. */
    CHECK(one->profile ? profiles_get_status()->active : control_get_status()->enabled);
    bool heated = false;
    unsigned ran = 0;
    float started = 0.0f;
    for (; profiles_get_status()->active || control_get_status()->enabled; ++ran) {
        CHECK(ran < 20000U); /* Only stops a hung test. */
        cycle(&p);
        if (ran == 0U)
            started = shown_average();
        heated = heated || heat_pin();
        if (supervisor_stop()->cause != STOP_NONE)
            break;
    }
    printf("  %s: shown %.1f C before the save, %.1f C at the start, stop %d, %u cycles\n", one->name, before, started,
           supervisor_stop()->cause, ran);
    CHECK(supervisor_stop()->cause == STOP_NONE && heated && ran > 240U); /* Past the run's first minute. */
}

static void a_run_started_as_the_offsets_change_has_no_stop(void)
{
    /* This oven's first tune, then larger steps both ways. */
    static const step_case_t cases[] = {
#define BOTH(name, code, old, measured)                                                                                \
    {name ", profile", {code, code}, {old, old}, {measured, measured}, true},                                          \
    {name ", hold", {code, code}, {old, old}, {measured, measured}, false}
        {"this oven, right 0 to -11.2, profile", {0, RIGHT_CODE}, {0, 0}, {0, -112}, true},
        {"this oven, right 0 to -11.2, hold", {0, RIGHT_CODE}, {0, 0}, {0, -112}, false},
        BOTH("both 0 to -11.2", RIGHT_CODE, 0, -112),
        BOTH("down 16 C", RIGHT_CODE, 50, -112),
        BOTH("up 18 C", 14, -200, -20),
#undef BOTH
    };
    int failed = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        fflush(NULL);
        pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            a_run_after_the_step(&cases[i]);
            fflush(NULL);
            _exit(0);
        }
        int status;
        CHECK(waitpid(child, &status, 0) == child);
        bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        printf("  %s %s\n", ok ? "ok  " : "FAIL", cases[i].name);
        failed |= !ok;
    }
    CHECK(!failed);
}

int main(void)
{
    host_adc_flicker = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int failed = test_case("a cold switch-on replaces the offset and reports the cooling",
                           a_cold_switch_on_replaces_the_offset);
    failed |= test_case("the new offset is for the stored gain", the_offset_fits_the_stored_gain);
    failed |= test_case("the first readings after switch-on are not measured", the_first_readings_are_not_measured);
    failed |= test_case("each disqualification keeps the offset and says why",
                        each_disqualification_keeps_the_offset_and_says_why);
    failed |= test_case("a stopped or refused tune changes no offset", a_stopped_or_refused_tune_changes_nothing);
    failed |= test_case("a tune not saved keeps both offsets", a_tune_not_saved_keeps_both_offsets);
    failed |= test_case("offsets and constants are saved together or not at all",
                        offsets_and_constants_are_saved_together);
    failed |= test_case("a tune started early waits for the sample", a_tune_started_early_waits_for_the_sample);
    failed |= test_case("a tune does not wait for a sample that cannot succeed",
                        a_tune_does_not_wait_for_a_sample_that_cannot_succeed);
    failed |= test_case("the offsets do not enter the fit", the_offsets_do_not_enter_the_fit);
    failed |= test_case("a run started as the offsets change has no stop",
                        a_run_started_as_the_offsets_change_has_no_stop);
    for (unsigned i = 0; i < sizeof WRITE / sizeof WRITE[0]; ++i) {
        g_write = &WRITE[i];
        failed |= test_case(g_write->name, a_write_while_fitting);
    }
    return failed;
}
