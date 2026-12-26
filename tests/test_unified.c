/* The unified offset: what is shown, logged and sent is the board's temperature, a profile's and a BAKE's setpoints
 * are converted on the way in, and nothing else moves. The whole application runs, on simulated ovens. Time is the
 * simulated tick. The conversion is worked out here a second time, from its definition, so that the firmware is not
 * checked against itself. */
#include "commands.h"
#include "faults.h"
#include "parallel.h"
#include "screen.h"
#include "plant.h"
#include "serial_log.h"
#include "settings.h"
#include "tune.h"
#include "tune_ovens.h"
#include "ui.h"

/* board(T) = T + o * (T - 25) / 175 above 25 C, all C x10. */
static int board_of(int sensor, int o)
{
    return sensor <= 250 ? sensor : (int)lround(250 + (sensor - 250) * (1750 + o) / 1750.0);
}

static int sensor_of(int board, int o)
{
    return board <= 250 ? board : (int)lround(250 + (board - 250) * 1750.0 / (1750 + o));
}

static int clip(int sensor) { return sensor > 2600 ? 2600 : sensor; }

/* ---- The oven, its serial line and its keys ---- */

static char wire[1 << 16];
static size_t wire_len;

static void drain(void)
{
    int byte;
    while ((byte = host_usart_step()) >= 0) {
        if (wire_len + 1U >= sizeof wire) { /* Old log rows. */
            memmove(wire, wire + sizeof wire / 2U, wire_len - sizeof wire / 2U);
            wire_len -= sizeof wire / 2U;
        }
        wire[wire_len++] = (char)byte;
    }
    wire[wire_len] = '\0';
}

static void clear_wire(void) { wire[wire_len = 0] = '\0'; }

static plant_t oven;
static bool still; /* The probes stay where they are put: the oven does not run on the outputs. */

static void cycle(void)
{
    plant_t kept = oven;
    plant_cycle(&oven);
    if (still)
        oven = kept;
    drain();
}

static void cycles(unsigned count)
{
    while (count--)
        cycle();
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

/* One line to the oven, and cycles until its reply ends. */
static void send(const char *line)
{
    clear_wire();
    for (const char *p = line; *p; ++p)
        host_usart_receive((uint8_t)*p, USART_SR_RXNE);
    host_usart_receive('\n', USART_SR_RXNE);
    for (unsigned i = 0; !strstr(wire, "# ok\n") && !strstr(wire, "# error"); ++i) {
        CHECK(i < 200U); /* Only stops a hung test. */
        cycle();
    }
}

static void command(const char *line)
{
    send(line);
    if (strstr(wire, "# error")) {
        fprintf(stderr, "`%s` answered: %s", line, wire);
        _exit(1);
    }
}

static void offset_to(int o)
{
    char line[32];
    snprintf(line, sizeof line, "setting 14 %s%d.%d", o < 0 ? "-" : "", abs(o) / 10, abs(o) % 10);
    command(line);
    CHECK(settings_get()->unified_offset_c_x10 == o);
}

/* Without the serial line, so that runs at different offsets keep the same time. */
static void set_offset(int o) { settings_set_unified_offset_c_x10((int16_t)o); }

static void line_ending(void) /* A start needs one since boot. It has no reply. */
{
    host_usart_receive('\n', USART_SR_RXNE);
    cycles(2);
    clear_wire();
}

static void boot(unsigned view, float mains)
{
    plant_reset(&oven, &OVENS[23], 1.0f, mains);
    oven.view = &VIEWS[view];
    plant_sample(&oven);
    app_init();
    cycles(8);
    line_ending();
}

/* Probes that stay at about these temperatures. */
static void boot_still(float left_c, float right_c)
{
    still = true;
    plant_reset(&oven, &OVENS[0], 1.0f, 1.0f);
    oven.code[0] = (int)lroundf((left_c - AMBIENT_C) / CODE_C);
    oven.code[1] = (int)lroundf((right_c - AMBIENT_C) / CODE_C);
    plant_sample(&oven);
    app_init();
    cycles(120); /* The filter settles. */
    line_ending();
}

static void main_menu_screen(void)
{
    leave_start_screen(tap);
    CHECK(main_menu(MENU_SELECT));
}

static const char *tenths(int value)
{
    static char text[8][16];
    static unsigned next;
    char *out = text[next++ % 8U];
    snprintf(out, sizeof text[0], "%s%d.%d", value < 0 ? "-" : "", abs(value) / 10, abs(value) % 10);
    return out;
}

/* ---- The conversion itself ---- */

static void conversion(void)
{
    for (int o = -300; o <= 300; ++o) {
        settings_set_unified_offset_c_x10((int16_t)o);
        int before = -1000;
        for (int t = -500; t <= 3500; ++t) {
            int b = temps_board_c_x10((int16_t)t);
            CHECK(b == board_of(t, o) && b >= before);
            CHECK((o != 0 && t > 250) || b == t);
            before = b;
        }
        before = -1000;
        for (int b = -500; b <= 3500; ++b) {
            int s = temps_sensor_c_x10((int16_t)b);
            int back = temps_board_c_x10((int16_t)s);
            CHECK(s >= before && abs(back - b) <= 1);
            CHECK(o > 0 || back == b);
            CHECK(o != 0 || s == b);
            CHECK(temps_setpoint_c_x10((int16_t)b) == clip(s));
            CHECK(temps_setpoint_limited((int16_t)b) == (s > 2600));
            before = s;
        }
        /* The highest board temperature shown: never more than 260 C at the sensors gives, and reachable. */
        double exact = 250 + 2350 * (1750 + o) / 1750.0;
        int max = temps_board_max_c_x10();
        CHECK(max <= exact && max > exact - 1.0);
        CHECK(!temps_setpoint_limited((int16_t)max) && temps_setpoint_limited((int16_t)(max + 2)));
        CHECK(temps_board_setpoint_c_x10(2600) == max);
        for (int average = -100; average <= 3000; average += 7)
            for (int gap = -700; gap <= 700; gap += 111) {
                int side = average + gap;
                CHECK(temps_shown_side_c_x10((int16_t)side, (int16_t)average) - board_of(average, o) == gap);
            }
    }
}

/* ---- What is shown and sent ---- */

/* The sides and the average of `values`, as printed. */
static void values_reply(char left[12], char right[12], char actual[12], char set[12])
{
    command("values");
    const char *row = strstr(wire, "# left ");
    CHECK(row != NULL);
    CHECK(sscanf(row, "# left %11s right %11s actual %11s cold junction %*s set %11s", left, right, actual, set) == 4);
}

/* The next log row: left, right, set and average. */
static void log_row(char left[12], char right[12], char set[12], char actual[12])
{
    clear_wire();
    for (unsigned i = 0;; ++i) {
        CHECK(i < 40U);
        for (const char *line = wire; line && strchr(line, '\n'); line = strchr(line, '\n') + 1)
            if (*line != '#' && sscanf(line, "%*[^,],%11[^,],%11[^,],%*[^,],%*[^,],%11[^,],%11[^,]", left, right,
                                       set, actual) == 4)
                return;
        cycle();
    }
}

static void readings_are_the_boards(void)
{
    boot_still(150.0f, 170.0f);
    main_menu_screen();
    int l = app_get_status()->temps.left_c_x10, r = app_get_status()->temps.right_c_x10;
    int average = app_get_status()->temps.oven_avg_c_x10;
    CHECK(abs(l - 1500) < 5 && abs(r - 1700) < 5 && average == (l + r) / 2);

    uint8_t plain_setup[128], plain_diag[128];
    open_setup(tap, SET_LEFT_GAIN);
    char text[40];
    snprintf(text, sizeof text, "TEMP %sC", tenths(l));
    CHECK(lcd_text(6, 0, text, false));
    memcpy(plain_setup, host_lcd[6], sizeof plain_setup);

    static const int offsets[] = {-185, -300, 150};
    for (unsigned n = 0; n < sizeof offsets / sizeof offsets[0]; ++n) {
        int o = offsets[n];
        offset_to(o);
        cycles(2);
        int shift = board_of(average, o) - average;
        CHECK(shift < 0 ? o < 0 : o > 0);
        char left[12], right[12], actual[12], set[12];
        values_reply(left, right, actual, set);
        CHECK(!strcmp(left, tenths(l + shift)) && !strcmp(right, tenths(r + shift)));
        CHECK(!strcmp(actual, tenths(average + shift)) && !strcmp(set, "0.0"));
        log_row(left, right, set, actual);
        CHECK(!strcmp(left, tenths(l + shift)) && !strcmp(right, tenths(r + shift)));
        CHECK(!strcmp(actual, tenths(board_of((l + r + 1) / 2, o))));
        const app_status_t *status = app_get_status();
        CHECK(status->temps.left_display_x10 == l + shift && status->temps.right_display_x10 == r + shift);
        CHECK(status->temps.oven_avg_display_x10 == average + shift);
        CHECK(status->temps.left_c_x10 == l && status->temps.oven_avg_c_x10 == average);
        /* The probe's own reading where it is calibrated, and said to be. */
        snprintf(text, sizeof text, "SENSOR %sC", tenths(l));
        CHECK(setup_selected(SET_LEFT_GAIN) && lcd_text(6, 0, text, false));
    }
    offset_to(0);
    cycles(2);
    CHECK(!memcmp(plain_setup, host_lcd[6], sizeof plain_setup));

    /* DIAGNOSTICS: the same two readings with and without the offset. */
    for (unsigned i = SET_LEFT_GAIN; i < SET_DIAG; ++i)
        tap(DOWN_Pin);
    CHECK(setup_selected(SET_DIAG));
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "DIAGNOSTICS", false));
    memcpy(plain_diag, host_lcd[4], sizeof plain_diag);
    for (unsigned x = 0; x < 108U; ++x)
        CHECK(host_lcd[5][x] == 0);
    offset_to(-185);
    cycles(2);
    CHECK(!memcmp(plain_diag, host_lcd[4], sizeof plain_diag) && lcd_text(5, 0, "SENSOR", false));
}

static void pages_show_the_board(void)
{
    boot_still(150.0f, 170.0f);
    main_menu_screen();
    int l = app_get_status()->temps.left_c_x10, r = app_get_status()->temps.right_c_x10;
    int average = app_get_status()->temps.oven_avg_c_x10;
    int shift = board_of(average, -185) - average;

    char text[40];
    offset_to(-185);
    cycles(2);
    snprintf(text, sizeof text, "OVEN TEMPERATURE %dC", (average + shift + 5) / 10);
    CHECK(lcd_text(7, (128U - (6U * (unsigned)strlen(text) - 1U)) / 2U, text, false));
    command("setting 4 1");
    cycles(2);
    snprintf(text, sizeof text, "OVEN TEMPERATURE %dF", ((average + shift) * 9 / 5 + 320 + 5) / 10);
    CHECK(lcd_text(7, (128U - (6U * (unsigned)strlen(text) - 1U)) / 2U, text, false));
    command("setting 4 0");

    tap(UP_Pin); /* BAKE/MANUAL MODE. */
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "BAKE/MANUAL MODE", false));
    snprintf(text, sizeof text, "SETPOINT %sC", tenths(settings_get()->hold_target_c_x10));
    CHECK(lcd_text(1, 0, text, host_lcd[1][106] == 0xff)); /* The number the user set. */
    snprintf(text, sizeof text, "ACT %sC", tenths(average + shift));
    CHECK(lcd_text(4, 0, text, false));
    snprintf(text, sizeof text, "L %sC R %sC", tenths(l + shift), tenths(r + shift));
    CHECK(lcd_text(5, 0, text, false));
}

/* One probe reads nothing: the average is the other, so that one is shown at its own board temperature. */
static void one_probe(void)
{
    boot_still(150.0f, 170.0f);
    offset_to(-185); /* While it can still be written: a failed probe latches a stop. */
    host_adc_flicker = 0;
    oven.code[1] = 4095;
    cycles(120);
    int l = app_get_status()->temps.left_c_x10, r = app_get_status()->temps.right_c_x10;
    CHECK((app_get_status()->fault_bits & FAULT_RIGHT_SENSOR) && app_get_status()->temps.oven_avg_c_x10 == l);
    int shift = board_of(l, -185) - l;
    char left[12], right[12], actual[12], set[12];
    values_reply(left, right, actual, set);
    CHECK(!strcmp(left, tenths(l + shift)) && !strcmp(right, "invalid") && !strcmp(actual, "invalid"));
    /* The log carries no fault flag: the failed side moves with the good one, the average is of both as before. */
    log_row(left, right, set, actual);
    CHECK(!strcmp(left, tenths(l + shift)) && !strcmp(right, tenths(r + shift)));
    CHECK(!strcmp(actual, tenths(board_of((l + r + 1) / 2, -185))));

    oven.code[0] = 4095;
    cycles(120);
    l = app_get_status()->temps.left_c_x10;
    r = app_get_status()->temps.right_c_x10;
    values_reply(left, right, actual, set);
    CHECK(!strcmp(left, "invalid") && !strcmp(right, "invalid") && !strcmp(actual, "invalid"));
    log_row(left, right, set, actual);
    int mean = (l + r + 1) / 2;
    CHECK(!strcmp(left, tenths(l + board_of(mean, -185) - mean)));
    CHECK(!strcmp(actual, tenths(board_of(mean, -185))));
}

static void tune_page(void)
{
    boot_still(60.0f, 60.0f);
    main_menu_screen();
    offset_to(-185);
    open_setup(tap, SET_AUTO_TUNE);
    tap(OK_START_Pin);
    CHECK(app_tune_refusal() == APP_START_TOO_HOT && lcd_text(6, 0, "OVEN TOO HOT", false));
    char text[24];
    snprintf(text, sizeof text, "MUST BE UNDER %dC", (board_of(400, -185) + 5) / 10);
    CHECK(strcmp(text, "MUST BE UNDER 38C") == 0 && lcd_text(7, 0, text, false));
}

/* ---- A profile is followed as its converted numbers would be ---- */

typedef struct {
    const char *steps; /* In the user's numbers, C x10/s. */
    float hot;         /* What the oven starts at, when not the room. */
    unsigned view;
} shape_t;

static const shape_t SHAPES[] = {
    {"130.0/90,160.0/80,205.0/45,170.0/40", 0, 0},
    {"150.0/100,170.0/80,215.0/90,214.9/5,214.9/10,180.0/70", 0, 6},
    {"90.0/60,100.0/60,200.0/60,200.0/20,150.0/30", 0, 0},
    {"70.0/60,150.0/90,190.0/60,150.0/40", 80.0f, 3},
};
static const int RUN_OFFSETS[] = {-300, -185, -50, 150, 300};
#define SHAPE_COUNT (sizeof SHAPES / sizeof SHAPES[0])
#define RUN_OFFSET_COUNT (sizeof RUN_OFFSETS / sizeof RUN_OFFSETS[0])
#define RUN_CYCLES 3000U

typedef struct {
    unsigned count, stop, hits, live;
    uint8_t pins[RUN_CYCLES];
    int16_t target[RUN_CYCLES], aim[RUN_CYCLES], hit[PROFILE_MAX_STEPS], trace_aim[RUN_CYCLES],
        trace_measured[RUN_CYCLES];
    uint32_t hit_ms[PROFILE_MAX_STEPS];
} record_t;

/* "a/s,..." with every target converted and held to the sensors' limit. */
static void converted(const char *steps, int o, char *out, size_t size)
{
    size_t length = 0;
    int whole, tenth, seconds, used;
    while (sscanf(steps, "%d.%d/%d%n", &whole, &tenth, &seconds, &used) == 3) {
        int target = clip(sensor_of(whole * 10 + tenth, o));
        length += (size_t)snprintf(out + length, size - length, "%s%d.%d/%d", length ? "," : "", target / 10,
                                   target % 10, seconds);
        steps += used + (steps[used] == ',');
    }
}

static void start_custom(const char *steps)
{
    char line[200];
    snprintf(line, sizeof line, "import steps 1 %s", steps);
    command(line);
    command("select profile 5");
    command("reflow");
    CHECK(profiles_get_status()->active);
}

static void run_record(const shape_t *shape, int offset, const char *steps, record_t *out)
{
    boot(shape->view, 1.0f);
    if (shape->hot > 0.0f) {
        oven.probe[0] = oven.probe[1] = oven.chamber[0] = oven.chamber[1] = oven.walls = shape->hot;
        cycles(120);
    }
    set_offset(offset);
    start_custom(steps);
    unsigned after = 0;
    for (unsigned i = 0; i < RUN_CYCLES && after < 200U; ++i) {
        cycle();
        out->pins[i] = (uint8_t)((heat_pin() ? 1 : 0) | (fan_pin() ? 2 : 0));
        out->target[i] = profiles_get_status()->current_target_c_x10;
        out->aim[i] = profiles_get_status()->aim_c_x10;
        const app_run_trace_t *trace = app_get_run_trace();
        out->trace_aim[i] = trace->live_latest.aim_c_x10;
        out->trace_measured[i] = trace->live_latest.measured_c_x10;
        out->count = i + 1U;
        after += !profiles_get_status()->active;
    }
    CHECK(after == 200U);
    out->stop = supervisor_stop()->cause;
    const app_run_trace_t *trace = app_get_run_trace();
    for (unsigned i = 0; i < PROFILE_MAX_STEPS; ++i) {
        out->hit_ms[i] = UINT32_MAX;
        if (trace->target_hit_valid[i]) {
            ++out->hits;
            out->hit[i] = trace->target_hit_c_x10[i];
            out->hit_ms[i] = trace->target_hit_elapsed_ms[i];
        }
    }
}

static void equivalence_run(unsigned n, void *result)
{
    record_t *out = result;
    const shape_t *shape = &SHAPES[n / 2U / RUN_OFFSET_COUNT];
    int o = RUN_OFFSETS[n / 2U % RUN_OFFSET_COUNT];
    char steps[200];
    if (n % 2U == 0U) {
        run_record(shape, o, shape->steps, out);
    } else {
        converted(shape->steps, o, steps, sizeof steps);
        run_record(shape, 0, steps, out);
    }
}

static void a_run_is_its_converted_run(void)
{
    unsigned count = 2U * SHAPE_COUNT * RUN_OFFSET_COUNT;
    record_t *runs = run_parallel(count, sizeof(record_t), equivalence_run);
    for (unsigned n = 0; n < count; n += 2U) {
        const record_t *a = &runs[n], *b = &runs[n + 1U];
        const shape_t *shape = &SHAPES[n / 2U / RUN_OFFSET_COUNT];
        int o = RUN_OFFSETS[n / 2U % RUN_OFFSET_COUNT];
        unsigned first = 0;
        while (first < a->count && first < b->count && a->pins[first] == b->pins[first] &&
               a->target[first] == b->target[first] && a->aim[first] == b->aim[first])
            ++first;
        if (first != a->count || a->count != b->count || a->stop != b->stop) {
            fprintf(stderr, "offset %d, %s: differs at cycle %u of %u/%u, stop %u/%u\n", o, shape->steps, first,
                    a->count, b->count, a->stop, b->stop);
            _exit(1);
        }
        if (a->stop != STOP_NONE)
            fprintf(stderr, "offset %d, %s: both stopped, cause %u\n", o, shape->steps, a->stop);
        CHECK(a->stop == STOP_NONE);
        for (unsigned i = 0; i < a->count; ++i) { /* The graph's two lines are the board's. */
            CHECK(a->trace_aim[i] == board_of(b->trace_aim[i], o));
            CHECK(a->trace_measured[i] == board_of(b->trace_measured[i], o));
        }
        /* The same targets reached at the same moments, listed as the user's numbers. */
        CHECK(a->hits == b->hits && a->hits > 0U);
        for (unsigned i = 0; i < PROFILE_MAX_STEPS; ++i) {
            CHECK(a->hit_ms[i] == b->hit_ms[i]);
            if (a->hit_ms[i] != UINT32_MAX)
                CHECK(abs(a->hit[i] - board_of(b->hit[i], o)) <= 1);
        }
    }
}

/* ---- The stops and the tuning stay where they were ---- */

typedef struct { unsigned cycle, cause; uint8_t pins[700]; } stop_record_t;

/* A hold whose setpoint is 200 C at the sensors, and one at their 260 C limit. Then both probes read just under the
 * temperature that stops it, and then just over. */
static const struct {
    int sensor_c_x10, under_c, over_c, offsets[4];
    stop_cause_t cause;
} TRIPS[] = {
    {2000, 228, 233, {0, -300, -185, 300}, STOP_ABOVE_TARGET},
    {2600, 278, 282, {0, -300, -185, -50}, STOP_OVERTEMP}, /* Not above 0: the board's 260 C stops short of it. */
};

static void both_read(float c)
{
    oven.code[0] = oven.code[1] = (int)lroundf((c - AMBIENT_C) / CODE_C);
}

static void stop_run(unsigned n, void *result)
{
    stop_record_t *out = result;
    int o = TRIPS[n / 4U].offsets[n % 4U], sensor = TRIPS[n / 4U].sensor_c_x10;
    boot(0, 1.0f);
    set_offset(o);
    int user = sensor == 2600 ? 2600 : board_of(sensor, o); /* At or over the limit, all it can be. */
    settings_set_hold_target_c_x10((int16_t)user); /* As serial `setting 0` stores it: the keys stop at the limit. */
    app_toggle_heat_force(host_tick); /* START on the oven. */
    CHECK(control_hold_target() == sensor);
    unsigned i = 0;
    for (; i < 700U && supervisor_stop()->cause == STOP_NONE; ++i) {
        if (i == 400U)
            both_read((float)TRIPS[n / 4U].under_c);
        if (i == 500U) {
            CHECK(supervisor_stop()->cause == STOP_NONE);
            both_read((float)TRIPS[n / 4U].over_c);
        }
        cycle();
        out->pins[i] = (uint8_t)((heat_pin() ? 1 : 0) | (fan_pin() ? 2 : 0));
    }
    out->cycle = i;
    out->cause = supervisor_stop()->cause;
}

static void stops_stay_in_sensor_temperature(void)
{
    stop_record_t *runs = run_parallel(8U, sizeof(stop_record_t), stop_run);
    for (unsigned n = 0; n < 8U; ++n) {
        const stop_record_t *plain = &runs[n / 4U * 4U];
        CHECK(plain->cause == TRIPS[n / 4U].cause && plain->cycle > 500U && plain->cycle < 700U);
        CHECK(runs[n].cause == plain->cause && runs[n].cycle == plain->cycle);
        CHECK(!memcmp(runs[n].pins, plain->pins, plain->cycle));
    }
}

typedef struct {
    unsigned count;
    uint8_t pins[4000];
    uint32_t model[HEAT_CONSTANTS];
    int left, right, unified, target;
    char set[12];
} tune_record_t;

static const int TUNE_OFFSETS[] = {0, -300, -185, 300};

static void tune_run(unsigned n, void *result)
{
    tune_record_t *out = result;
    int o = TUNE_OFFSETS[n];
    boot(0, 1.0f);
    set_offset(o);
    CHECK(app_start_tune(host_tick) == APP_START_OK);
    cycles(40);
    out->target = control_get_status()->target_c_x10;
    char left[12], right[12], actual[12];
    values_reply(left, right, actual, out->set);
    CHECK(app_get_status()->tuning);
    while (app_get_status()->tuning || tune_fitting() || tune_report_pending()) {
        cycle();
        CHECK(out->count < sizeof out->pins);
        out->pins[out->count++] = (uint8_t)((heat_pin() ? 1 : 0) | (fan_pin() ? 2 : 0));
    }
    cycles(8);
    memcpy(out->model, settings_get_heat_model(), sizeof out->model);
    out->left = settings_get()->left_offset_c_x10;
    out->right = settings_get()->right_offset_c_x10;
    out->unified = settings_get()->unified_offset_c_x10;
}

static void auto_tune_is_the_same(void)
{
    tune_record_t *runs = run_parallel(4U, sizeof(tune_record_t), tune_run);
    for (unsigned n = 0; n < 4U; ++n) {
        CHECK(runs[n].unified == TUNE_OFFSETS[n]);
        CHECK(runs[n].target == TUNE_TARGET_C_X10);
        CHECK(!strcmp(runs[n].set, tenths(board_of(TUNE_TARGET_C_X10, TUNE_OFFSETS[n]))));
        CHECK(runs[n].count == runs[0].count && !memcmp(runs[n].pins, runs[0].pins, runs[0].count));
        CHECK_BYTES(runs[n].model, runs[0].model, sizeof runs[0].model);
        CHECK(runs[n].left == runs[0].left && runs[n].right == runs[0].right);
    }
    CHECK(memcmp(runs[0].model, settings_default_heat_model(), sizeof runs[0].model));
}

/* ---- The board peaks where the profile says ---- */

typedef struct { int board_peak, sensor_peak, melting; uint32_t above_ms, board_ms, sensor_ms; } peak_record_t;

static const int PEAK_OFFSETS[] = {0, -185};

static void peak_run(unsigned n, void *result)
{
    peak_record_t *out = result;
    int o = PEAK_OFFSETS[n];
    boot(0, 1.0f);
    set_offset(o);
    start_custom("130.0/90,160.0/80,205.0/45,170.0/40");
    unsigned after = 0;
    while (after < 600U) {
        cycle();
        after += !profiles_get_status()->active;
        int average = app_get_status()->temps.oven_avg_c_x10;
        if (!profiles_get_status()->preheating) {
            if (average > out->sensor_peak)
                out->sensor_peak = average;
            if (board_of(average, o) >= 1830)
                out->board_ms += 250U;
            if (average >= 1830)
                out->sensor_ms += 250U;
        }
    }
    CHECK(supervisor_stop()->cause == STOP_NONE && app_get_run_trace()->completed);
    out->board_peak = app_get_run_trace()->peak_c_x10;
    out->above_ms = app_get_run_trace()->above_melt_ms;
    out->melting = app_get_run_trace()->melting_c_x10;
}

static void the_board_peaks_where_the_profile_says(void)
{
    peak_record_t *runs = run_parallel(2U, sizeof(peak_record_t), peak_run);
    const peak_record_t *plain = &runs[0], *low = &runs[1];
    fprintf(stderr, "  peak asked 205.0: offset 0 board %s; offset -18.5 board %s at sensors %s; over 183 C "
            "%u ms by the board, %u by the sensors\n", tenths(plain->board_peak), tenths(low->board_peak),
            tenths(low->sensor_peak), (unsigned)low->above_ms, (unsigned)low->sensor_ms);
    CHECK(low->melting == 1830 && low->board_peak == board_of(low->sensor_peak, -185));
    CHECK(abs(low->board_peak - 2050) <= abs(plain->board_peak - 2050) + 20);
    CHECK(low->sensor_peak > 2200);
    CHECK(abs((int)low->above_ms - (int)low->board_ms) <= 500);
    CHECK(low->sensor_ms > low->above_ms + 10000U); /* Judged by the sensors it would read far longer. */
}

/* The planner's two powers ahead of a flattening bend are chosen from the rises the run follows. SN63PB37 from a hot
 * oven: the drop from its first ramp to its second is over 0.1 C/s only once they are converted. */
static void the_planner_sees_the_converted_bends(void)
{
    static const int offsets[] = {0, -185, -300};
    for (unsigned n = 0; n < 3U; ++n) {
        int o = offsets[n];
        set_offset(o);
        profiles_select_builtin(PROFILE_BUILTIN_SN63PB37);
        profiles_start(0, 950);
        for (uint32_t now = 250; profiles_get_status()->elapsed_ms < 60000U; now += 250)
            profiles_update(now, 1, profiles_get_status()->current_target_c_x10);
        int first = (sensor_of(1300, o) - 950) * 100000 / 90000;
        int second = (sensor_of(1600, o) - sensor_of(1300, o)) * 100000 / 80000;
        CHECK((first - second > 100) == (o != 0));
        CHECK(profiles_flattens_ahead() == (first - second > 100));
    }
}

/* ---- Over the limit ---- */

#define OVER "150.0/100,200.0/80,250.0/90,200.0/60"

/* The running curve: the line between converted targets, clipped at each instant. */
static int clipped_curve(uint32_t ms, int start, int o)
{
    static const int target[] = {1500, 2000, 2500, 2000}, seconds[] = {100, 80, 90, 60};
    int from = start;
    for (unsigned i = 0; i < 4U; ++i) {
        int end = sensor_of(target[i], o);
        uint32_t duration = (uint32_t)seconds[i] * 1000U;
        if (ms < duration)
            return clip(from + (int)((int64_t)(end - from) * ms / duration));
        ms -= duration;
        from = end;
    }
    return clip(from);
}

static void over_the_limit(void)
{
    boot(0, 1.0f);
    offset_to(-185);
    command("import steps 1 " OVER);
    command("select profile 5");
    CHECK(!strcmp(wire, "Selected profile 5: CUSTOM 1, limited to 235.1 C\n# ok\n") ||
          strstr(wire, "Selected profile 5: CUSTOM 1, limited to 235.1 C\n"));
    command("select profile 2");
    CHECK(strstr(wire, "Selected profile 2: SAC305\n"));
    command("select profile 5");
    command("reflow");
    CHECK(strstr(wire, "# reflow CUSTOM 1, limited to 235.1 C\n"));
    CHECK(app_get_run_trace()->melting_c_x10 == 2170);

    int start = profiles_get_status()->start_c_x10, top = 0;
    unsigned at_limit = 0, i = 0;
    bool sent = false;
    while (profiles_get_status()->active) {
        cycle();
        const profile_status_t *p = profiles_get_status();
        if (!p->active)
            break;
        CHECK(p->current_target_c_x10 == clipped_curve(p->elapsed_ms, start, -185));
        CHECK(p->aim_c_x10 <= 2600);
        at_limit += p->current_target_c_x10 == 2600;
        if (++i == 20U) { /* The running page: its tag, and SET as the board's. */
            CHECK(small_text(14U, 9U, "MAX 235C", false));
            CHECK(app_get_status()->profile_target_display_x10 == board_of(p->current_target_c_x10, -185));
        }
        if (p->current_target_c_x10 > top)
            top = p->current_target_c_x10;
        if (p->current_target_c_x10 == 2600)
            CHECK(app_get_status()->profile_target_display_x10 == 2351);
        if (p->current_target_c_x10 == 2600 && !sent) { /* The log's SET and `values` say the same. */
            char left[12], right[12], actual[12], set[12];
            log_row(left, right, set, actual);
            CHECK(!strcmp(set, "235"));
            values_reply(left, right, actual, set);
            CHECK(!strcmp(set, "235.1") && profiles_get_status()->current_target_c_x10 == 2600);
            sent = true;
        }
    }
    CHECK(top == 2600 && at_limit > 100U);
    CHECK(supervisor_stop()->cause == STOP_NONE && app_get_run_trace()->completed);
    CHECK(profiles_get_total_duration_ms(profiles_get_profile()) == 330000U);
}

static void limited_setpoints_are_said(void)
{
    boot_still(150.0f, 150.0f);
    main_menu_screen();
    command("import steps 1 " OVER);
    command("select profile 5");
    CHECK(!strstr(wire, "limited"));
    tap(OK_START_Pin); /* The custom list, with the graph. */
    CHECK(!small_text(14U, 9U, "MAX 235C", false));
    uint8_t before[8][128], after[8][128];
    memcpy(before, host_lcd, sizeof before);

    offset_to(-185); /* The graph on the page is drawn again. */
    cycles(4);
    CHECK(small_text(14U, 9U, "MAX 235C", false));
    memcpy(after, host_lcd, sizeof after);
    unsigned moved = 0;
    for (unsigned page = 2; page < 7U; ++page)
        for (unsigned x = 13; x < 107U; ++x)
            moved += after[page][x] != before[page][x];
    CHECK(moved > 10U);
    command("setting 4 1");
    cycles(4);
    CHECK(small_text(14U, 9U, "MAX 455F", false));
    command("setting 4 0");
    offset_to(0);
    cycles(4);
    CHECK(!memcmp(before, host_lcd, sizeof before));

    offset_to(-185);
    command("bake 200");
    CHECK(strstr(wire, "# bake 200 C no timer\n"));
    CHECK(control_hold_target() == sensor_of(2000, -185));
    cycles(2);
    CHECK(lcd_text(1, 0, "SETPOINT 200.0C", false) && !small_text(93U, 9U, "MAX", false));
    command("stop");
    command("bake 250 60");
    CHECK(strstr(wire, "# bake 250 C 60 s, limited to 235.1 C\n"));
    CHECK(control_hold_target() == 2600 && control_get_status()->target_c_x10 == 2600);
    cycles(2);
    CHECK(lcd_text(1, 0, "SETPOINT 235.1C", false) && small_text(93U, 9U, "MAX", false));
    char left[12], right[12], actual[12], set[12];
    values_reply(left, right, actual, set);
    CHECK(!strcmp(set, "235.1"));
    log_row(left, right, set, actual);
    CHECK(!strcmp(set, "235"));
    command("stop");
    offset_to(0);
    command("bake 250");
    CHECK(strstr(wire, "# bake 250 C no timer\n") && control_hold_target() == 2500);
}

/* A cold oven starts below 25 C, where nothing is converted: the graph on SELECT PROFILE is then the same at every
 * offset, and only the tag has to come and go with it. */
static void the_tag_goes_with_the_offset(void)
{
    boot_still(AMBIENT_C, AMBIENT_C);
    main_menu_screen();
    command("import steps 1 " OVER);
    command("select profile 5");
    tap(OK_START_Pin);
    uint8_t plain[8][128];
    memcpy(plain, host_lcd, sizeof plain);
    offset_to(-185);
    cycles(4);
    CHECK(small_text(14U, 9U, "MAX 235C", false));
    offset_to(0);
    cycles(4);
    CHECK(!memcmp(plain, host_lcd, sizeof plain));
}

/* A first step over the limit is held to it too, from a cold start and from a hot one. */
static void a_first_step_over_the_limit(void)
{
    set_offset(-185);
    const profile_t first = {.kind = PROFILE_STEPS, .count = 1U, .values = {2500, 100}};
    CHECK(profiles_get_curve_target_c_x10(&first, 100000, 226) == 2600);
    CHECK(profiles_get_curve_target_c_x10(&first, 99000, 226) == 2600);
    CHECK(profiles_get_curve_target_c_x10(&first, 0, 2700) == 2600); /* Never more, however hot the oven is. */
    const profile_t down = {.kind = PROFILE_STEPS, .count = 1U, .values = {1500, 100}};
    CHECK(profiles_get_curve_target_c_x10(&down, 0, 2700) == 2700); /* Falling from where the oven is. */
}

/* The melting point a custom profile is counted against is chosen from its own peak, and the trace of one whose peak
 * the sensors know as 250 C is still counted against 183 C. */
static void melting_is_the_profiles(void)
{
    boot(0, 1.0f);
    offset_to(-185);
    start_custom("150.0/100,225.0/90");
    CHECK(app_get_run_trace()->melting_c_x10 == 1830);
}

static void a_change_while_cooling_ends_the_count(void)
{
    boot(0, 1.0f);
    offset_to(-185);
    start_custom("150.0/100,200.0/90");
    while (profiles_get_status()->active)
        cycle();
    CHECK(app_get_run_trace()->completed);
    uint32_t at_end = app_get_run_trace()->above_melt_ms;
    cycles(8);
    CHECK(app_get_run_trace()->above_melt_ms > at_end); /* Still counting as it cools. */
    offset_to(-100);
    at_end = app_get_run_trace()->above_melt_ms;
    cycles(8);
    CHECK(board_of(app_get_status()->temps.oven_avg_c_x10, -100) > 1830);
    CHECK(app_get_run_trace()->above_melt_ms == at_end);
}

/* ---- The offset cannot be changed under a running target ---- */

enum { IN_PREHEAT = 1, IN_PROFILE = 2, IN_PAUSE = 4, IN_HOLD = 8, IN_TUNE = 16, IN_TUNE_HEAT_OFF = 32 };
enum { HELD_REFLOW, HELD_SERIAL_BAKE, HELD_PANEL_BAKE, HELD_TUNE, HELD_COUNT };
enum { HELD_CYCLES = 9000, PANEL_BAKE_CYCLES = 400 };

typedef struct {
    unsigned count, sent, refused, states;
    uint8_t pins[HELD_CYCLES];
    int16_t hold[HELD_CYCLES], profile[HELD_CYCLES];
} held_t;

/* Takes the whole lines off the wire, and counts the refusals. Any other error, or a written setting, fails. */
static unsigned take_refusals(void)
{
    unsigned refused = 0;
    char *start = wire, *end;
    while ((end = strchr(start, '\n')) != NULL) {
        *end = '\0';
        if (!strcmp(start, "# error: running"))
            ++refused;
        else if (strstr(start, "# error") || strstr(start, "unified offset")) {
            fprintf(stderr, "a write during a run answered: %s\n", start);
            _exit(1);
        }
        start = end + 1;
    }
    wire_len -= (size_t)(start - wire);
    memmove(wire, start, wire_len + 1U);
    return refused;
}

static bool held_running(void) { return profiles_get_status()->active || control_get_status()->enabled; }

/* One kind of run at -18.5. Every other copy of it is sent `setting 14` all the way through. */
static void held_run(unsigned n, void *result)
{
    held_t *out = result;
    unsigned kind = n / 2U;
    bool attempts = n % 2U == 0U;
    boot(0, 1.0f);
    set_offset(-185);
    if (kind == HELD_REFLOW)
        start_custom("150.0/100,200.0/90");
    else if (kind == HELD_SERIAL_BAKE)
        command("bake 150 30");
    else if (kind == HELD_PANEL_BAKE)
        app_toggle_heat_force(host_tick); /* START on the oven. */
    else
        command("tune");
    CHECK(held_running());
    clear_wire();
    unsigned paused_at = 0, i = 0;
    for (; i < HELD_CYCLES && held_running(); ++i) {
        const profile_status_t *profile = profiles_get_status();
        if (kind == HELD_REFLOW) {
            if (!paused_at && !profile->preheating && i > 100U && profiles_can_pause(host_tick)) {
                profiles_toggle_pause(host_tick);
                CHECK(profiles_get_status()->paused);
                paused_at = i;
            } else if (paused_at && i == paused_at + 80U) {
                profiles_toggle_pause(host_tick);
            }
        }
        if (kind == HELD_PANEL_BAKE && i == PANEL_BAKE_CYCLES) {
            app_toggle_heat_force(host_tick); /* STOP. */
            break;
        }
        if (i % 16U == 5U) {
            if (kind == HELD_REFLOW)
                out->states |= profile->paused ? IN_PAUSE : profile->preheating ? IN_PREHEAT : IN_PROFILE;
            else if (kind == HELD_TUNE)
                out->states |= IN_TUNE | (heat_pin() ? 0U : IN_TUNE_HEAT_OFF);
            else
                out->states |= IN_HOLD;
            if (attempts) {
                for (const char *p = out->sent % 2U ? "setting 14 30.0\n" : "setting 14 0.0\n"; *p; ++p)
                    host_usart_receive((uint8_t)*p, USART_SR_RXNE);
                ++out->sent;
            }
        }
        cycle();
        CHECK(settings_get()->unified_offset_c_x10 == -185);
        out->refused += take_refusals();
        out->pins[i] = (uint8_t)((heat_pin() ? 1 : 0) | (fan_pin() ? 2 : 0));
        out->hold[i] = control_get_status()->target_c_x10;
        out->profile[i] = profiles_get_status()->current_target_c_x10;
    }
    CHECK(i < HELD_CYCLES);
    out->count = i;
    /* The run has ended: nothing sent during it is applied now. */
    cycles(60);
    CHECK(!held_running() && settings_get()->unified_offset_c_x10 == -185);
    CHECK(take_refusals() == 0U && supervisor_stop()->cause == STOP_NONE);
    offset_to(-100); /* The same command is taken once nothing runs. */
}

static void a_run_refuses_the_offset(void)
{
    static const unsigned states[HELD_COUNT] = {IN_PREHEAT | IN_PROFILE | IN_PAUSE, IN_HOLD, IN_HOLD,
                                                IN_TUNE | IN_TUNE_HEAT_OFF};
    held_t *runs = run_parallel(2U * HELD_COUNT, sizeof(held_t), held_run);
    for (unsigned kind = 0; kind < HELD_COUNT; ++kind) {
        const held_t *tried = &runs[2U * kind], *left = &runs[2U * kind + 1U];
        CHECK(tried->states == states[kind]);
        CHECK(tried->sent > 5U && tried->refused == tried->sent && left->sent == 0U);
        /* No target and no output moved: the run is the one nothing was sent to. */
        CHECK(tried->count == left->count);
        CHECK_BYTES(tried->pins, left->pins, tried->count);
        CHECK_BYTES(tried->hold, left->hold, tried->count * sizeof tried->hold[0]);
        CHECK_BYTES(tried->profile, left->profile, tried->count * sizeof tried->profile[0]);
    }
}

/* A write read while the oven was idle and not saved yet, with a run started before it could be. */
static void a_waiting_write_is_dropped_by_a_start(void)
{
    boot(0, 1.0f);
    set_offset(-185);
    clear_wire();
    for (const char *p = "setting 14 0.0\n"; *p; ++p)
        host_usart_receive((uint8_t)*p, USART_SR_RXNE);
    for (unsigned i = 0; serial_rx_pending(); ++i) {
        CHECK(i < 200U); /* Only stops a hung test. */
        pass();
    }
    CHECK(!strstr(wire, "# ok") && !strstr(wire, "# error") && settings_get()->unified_offset_c_x10 == -185);
    app_toggle_heat_force(host_tick); /* START on the oven. */
    CHECK(control_get_status()->enabled);
    int target = control_hold_target();
    for (unsigned i = 0; !strstr(wire, "# ok") && !strstr(wire, "# error"); ++i) {
        CHECK(i < 200U);
        cycle();
    }
    CHECK(strstr(wire, "# error: running\n"));
    cycles(8);
    CHECK(settings_get()->unified_offset_c_x10 == -185 && control_get_status()->target_c_x10 == target);
    app_toggle_heat_force(host_tick);
    clear_wire();
    cycles(60);
    CHECK(!held_running() && settings_get()->unified_offset_c_x10 == -185 && !strstr(wire, "# ok"));
}

/* The SETUP row is selected when a run starts over serial. The panel leaves SETUP, and no five keys bring it back
 * while the run goes on: every order of UP, DOWN and OK, which takes in BACK and then SETUP, is tried from each kind
 * of start. A sequence that ends the run is free from then on. */
enum { PANEL_KEYS = 5, PANEL_SEQUENCES = 3 * 3 * 3 * 3 * 3, PANEL_STARTS = 3 };

static void panel_run(unsigned n, void *result)
{
    (void)result;
    static const char *const starts[PANEL_STARTS] = {"reflow", "bake 150", "tune"};
    static const uint16_t keys[] = {UP_Pin, DOWN_Pin, OK_START_Pin};
    boot(0, 1.0f);
    set_offset(-185);
    main_menu_screen();
    open_setup(tap, SET_UNIFIED_OFFSET);
    CHECK(!ui_editing());
    command(starts[n / PANEL_SEQUENCES]);
    cycles(2);
    CHECK(held_running());
    unsigned sequence = n % PANEL_SEQUENCES;
    for (unsigned i = 0; i < PANEL_KEYS && held_running(); ++i, sequence /= 3U) {
        tap(keys[sequence % 3U]);
        cycles(1);
        if (held_running() && (lcd_text(0, 0, "SETUP", false) || settings_get()->unified_offset_c_x10 != -185)) {
            fprintf(stderr, "`%s`, sequence %u: SETUP or a changed offset after key %u\n",
                    starts[n / PANEL_SEQUENCES], n % PANEL_SEQUENCES, i + 1U);
            _exit(1);
        }
    }
}

static void the_panel_cannot_reach_the_row_in_a_run(void)
{
    (void)run_parallel(PANEL_STARTS * PANEL_SEQUENCES, 1U, panel_run);
}

static void no_start_while_the_row_is_edited(void)
{
    boot(0, 1.0f);
    main_menu_screen();
    open_setup(tap, SET_UNIFIED_OFFSET);
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(ui_editing() && settings_get()->unified_offset_c_x10 == 5);
    static const char *const lines[] = {"reflow", "bake 150", "tune", "setting 14 -10.0"};
    for (unsigned i = 0; i < sizeof lines / sizeof lines[0]; ++i) {
        send(lines[i]);
        CHECK(strstr(wire, "# error: editing\n"));
        CHECK(!held_running() && !app_get_status()->tuning && !heat_pin());
        CHECK(ui_editing() && settings_get()->unified_offset_c_x10 == 5);
    }
    tap(OK_START_Pin);
    clear_wire();
    cycles(60); /* Nothing was kept for later. */
    CHECK(!ui_editing() && !held_running() && settings_get()->unified_offset_c_x10 == 5 && !strstr(wire, "# ok"));
    offset_to(-100);
}

/* ---- BAKE's setpoint by the keys ---- */

/* The page's selected SETPOINT row, with or without MAX after it. */
static bool setpoint_row(const char *text, bool max)
{
    cycles(2);
    return lcd_text(1, 0, text, true) && small_text(93U, 9U, "MAX", true) == max;
}

/* The row being edited, at this offset and this stored number. */
static void edit_setpoint(int offset, int stored)
{
    if (ui_editing())
        tap(OK_START_Pin);
    set_offset(offset);
    settings_set_hold_target_c_x10((int16_t)stored);
    app_refresh_settings_display();
    tap(OK_START_Pin);
    CHECK(ui_editing());
}

static int stored_setpoint(void) { return settings_get()->hold_target_c_x10; }

/* UP held down through its repeats: 2 s of the simulated clock, a dozen steps. The number never passes `most`. */
static void hold_up(int most)
{
    key(UP_Pin, true);
    for (unsigned i = 0; i < 200U; ++i) {
        pass();
        CHECK(stored_setpoint() <= most);
    }
    key(UP_Pin, false);
}

static void the_bake_keys_step_from_what_is_shown(void)
{
    boot_still(AMBIENT_C, AMBIENT_C);
    main_menu_screen();
    tap(UP_Pin);
    tap(OK_START_Pin); /* BAKE, on its SETPOINT row. */

    /* A number past the limit, from serial or a lower offset: UP leaves it, DOWN steps down from what is shown. */
    edit_setpoint(-185, 2500);
    CHECK(setpoint_row("SETPOINT 235.1C", true));
    tap(UP_Pin);
    hold_up(2500);
    CHECK(stored_setpoint() == 2500 && setpoint_row("SETPOINT 235.1C", true));
    tap(OK_START_Pin); /* SAVE keeps it. */
    CHECK(!ui_editing() && stored_setpoint() == 2500);
    edit_setpoint(-185, 2500);
    tap(DOWN_Pin);
    CHECK(stored_setpoint() == 2346 && setpoint_row("SETPOINT 234.6C", false));
    tap(UP_Pin); /* And up to the limit, no further. */
    CHECK(stored_setpoint() == 2351 && setpoint_row("SETPOINT 235.1C", false));
    tap(UP_Pin);
    CHECK(stored_setpoint() == 2351);

    /* From below, a held UP stops at the limit, and one DOWN shows. */
    edit_setpoint(-185, 2300);
    hold_up(2351);
    CHECK(stored_setpoint() == 2351 && setpoint_row("SETPOINT 235.1C", false));
    tap(DOWN_Pin);
    CHECK(stored_setpoint() == 2346 && setpoint_row("SETPOINT 234.6C", false));

    /* With the offset raising the limit past 260 C, or none, the setting's own 260 C stops it as before. */
    static const int offsets[] = {300, 0};
    for (unsigned n = 0; n < 2U; ++n) {
        edit_setpoint(offsets[n], 2570);
        hold_up(2600);
        CHECK(stored_setpoint() == 2600 && setpoint_row("SETPOINT 260.0C", false));
        tap(DOWN_Pin);
        CHECK(stored_setpoint() == 2595);
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int failed = test_case("the conversion round-trips and only ever rises, at every offset", conversion);
    failed |= test_case("readings, values and log rows are the board's; probe rows say SENSOR", readings_are_the_boards);
    failed |= test_case("MAIN MENU and BAKE show the board, in C and F", pages_show_the_board);
    failed |= test_case("with one probe or none the shown sides follow the average", one_probe);
    failed |= test_case("AUTO TUNE's limit on the screen is the board's", tune_page);
    failed |= test_case("a run at an offset is the run of its converted profile at 0", a_run_is_its_converted_run);
    failed |= test_case("the stops act at the same sensor temperatures at any offset", stops_stay_in_sensor_temperature);
    failed |= test_case("AUTO TUNE runs the same at any offset", auto_tune_is_the_same);
    failed |= test_case("the planner sees the converted bends", the_planner_sees_the_converted_bends);
    failed |= test_case("at -18.5 the board peaks where the profile says", the_board_peaks_where_the_profile_says);
    failed |= test_case("a profile over the limit is clipped instant by instant and tagged", over_the_limit);
    failed |= test_case("a limited setpoint is said, and the graph follows the offset", limited_setpoints_are_said);
    failed |= test_case("on a cold oven the tag comes and goes with the offset", the_tag_goes_with_the_offset);
    failed |= test_case("a first step over the limit is held to it", a_first_step_over_the_limit);
    failed |= test_case("the melting point is the profile's own", melting_is_the_profiles);
    failed |= test_case("an offset changed while cooling ends the count", a_change_while_cooling_ends_the_count);
    failed |= test_case("a run refuses a change of the offset and is not moved by the attempts", a_run_refuses_the_offset);
    failed |= test_case("a waiting write of the offset is dropped by a start", a_waiting_write_is_dropped_by_a_start);
    failed |= test_case("the panel cannot reach the row while anything runs", the_panel_cannot_reach_the_row_in_a_run);
    failed |= test_case("no start is taken while the row is being edited", no_start_while_the_row_is_edited);
    failed |= test_case("BAKE's keys step from the setpoint shown and stop at the limit", the_bake_keys_step_from_what_is_shown);
    return failed;
}
