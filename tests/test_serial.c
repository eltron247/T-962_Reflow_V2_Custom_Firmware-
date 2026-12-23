#include "app.h"
#include "commands.h"
#include "control.h"
#include "ui.h"
#include "serial_log.h"
#include "settings.h"
#include "storage.h"
#include "test.h"
#include <ctype.h>

#define HEADER "# Time, Temp0, Temp1, Temp2, Temp3, Set, Actual, Heat, Fan, ColdJ, Mode"
#define START "Starting reflow with profile: "
#define RUN_END 8000U

static char wire[4096];
static size_t wire_len;

typedef struct {
    unsigned headers, boots, resets, starts, rows, errors, dumped, overflows;
    const char *reset, *start, *stop, *replacement, *ack;
} capture_t;

static void check_uart(void)
{
    CHECK(RCC->APB2ENR & RCC_APB2ENR_USART1EN);
    CHECK(USART1->BRR == 69 && USART1->CR2 == 0 && USART1->CR3 == 0);
    CHECK((USART1->CR1 & ~USART_CR1_TXEIE) ==
          (USART_CR1_TE | USART_CR1_UE | USART_CR1_RE | USART_CR1_RXNEIE));
    CHECK(host_usart_irq_enabled && host_usart_priority == 15);
}

static void drain(void)
{
    check_uart();
    uint32_t watchdog = IWDG->KR;
    uint32_t outputs = GPIOC->ODR;
    int byte;
    while ((byte = host_usart_step()) >= 0) {
        CHECK(byte <= 255 && wire_len + 1 < sizeof wire);
        wire[wire_len++] = (char)byte;
        check_uart();
    }
    CHECK(!(USART1->CR1 & USART_CR1_TXEIE));
    CHECK(IWDG->KR == watchdog && GPIOC->ODR == outputs);
    wire[wire_len] = '\0';
}

static int number(const char *s, bool tenths)
{
    const char *p = s;
    bool negative = *p == '-';
    p += negative;
    CHECK(isdigit((unsigned char)*p));
    int value = 0;
    while (isdigit((unsigned char)*p)) {
        CHECK(value < 10000000);
        value = 10 * value + *p++ - '0';
    }
    if (tenths) {
        CHECK(*p++ == '.' && isdigit((unsigned char)*p));
        value = 10 * value + *p++ - '0';
    }
    CHECK(*p == '\0');
    return negative ? -value : value;
}

typedef struct {
    int time, heat, fan, set;
    unsigned headers;
    const char *mode;
} row_t;

static void parse_row(char *line, const row_t *expected)
{
    char *field[11] = {line};
    for (unsigned i = 1; i < 11; ++i) {
        char *comma = strchr(field[i - 1], ',');
        CHECK(comma != NULL);
        *comma = '\0';
        field[i] = comma + 1;
    }
    CHECK(strchr(field[10], ',') == NULL);
    int time = number(field[0], true);
    int left = number(field[1], true), right = number(field[2], true);
    CHECK(!strcmp(field[3], "0.0") && !strcmp(field[4], "0.0"));
    int set = number(field[5], false);
    int average = number(field[6], true);
    int heat = number(field[7], false), fan = number(field[8], false);
    int cj = number(field[9], true);
    CHECK(time >= 0 && left >= -400 && left <= 3500 && right >= -400 && right <= 3500);
    CHECK(abs(2 * average - left - right) <= 1);
    CHECK((heat == 0 || heat == 255) && (fan == 0 || fan == 255));
    CHECK(cj >= -200 && cj <= 1500);
    CHECK(!strcmp(field[10], "STANDBY") || !strcmp(field[10], "BAKE") || !strcmp(field[10], "REFLOW"));
    CHECK(strcmp(field[10], "STANDBY") || set == 0);
    if (expected) {
        CHECK(time == expected->time && !strcmp(field[10], expected->mode));
        CHECK(set == expected->set && heat == expected->heat && fan == expected->fan);
        CHECK(left == -5 && right == -3 && average == -4 && cj == -5);
    }
}

static unsigned hex_byte(const char *s)
{
    for (unsigned i = 0; i < 2; ++i)
        CHECK(isdigit((unsigned char)s[i]) || (s[i] >= 'A' && s[i] <= 'F'));
    char byte[] = {s[0], s[1], '\0'};
    return (unsigned)strtoul(byte, NULL, 16);
}

static capture_t parse_capture(const row_t *rows, unsigned row_count, unsigned expected_overflows)
{
    capture_t capture = {0};
    static char copy[sizeof wire];
    memcpy(copy, wire, wire_len + 1);
    for (char *line = copy; *line;) {
        char *end = strchr(line, '\n');
        CHECK(end != NULL && end != line);
        *end = '\0';
        if (!strcmp(line, HEADER)) {
            ++capture.headers;
        } else if (!strcmp(line, "# boot")) {
            ++capture.boots;
        } else if (!strncmp(line, "# reset ", 8)) {
            capture.reset = line;
            ++capture.resets;
        } else if (!strncmp(line, START, sizeof START - 1)) {
            capture.start = line;
            ++capture.starts;
        } else if (!strncmp(line, "# stop ", 7)) {
            if (capture.stop)
                capture.replacement = line;
            else
                capture.stop = line;
        } else if (!strncmp(line, "# ack ", 6)) {
            CHECK(capture.stop && !capture.ack);
            capture.ack = line;
        } else if (!strcmp(line, "# log event overflow")) {
            ++capture.overflows;
        } else if (!strcmp(line, "# eeprom read failed")) {
            ++capture.errors;
        } else if (!strncmp(line, "# eeprom ", 9)) {
            CHECK(strlen(line) == 36 && line[11] == ':');
            CHECK(hex_byte(line + 9) == capture.dumped);
            for (unsigned i = 12; i < 36; i += 3) {
                CHECK(line[i] == ' ' && capture.dumped < sizeof host_eeprom);
                CHECK(hex_byte(line + i + 1) == host_eeprom[capture.dumped++]);
            }
        } else {
            CHECK(capture.headers && (!rows || capture.rows < row_count));
            const row_t *expected = rows ? &rows[capture.rows] : NULL;
            if (expected) {
                CHECK(capture.headers == expected->headers);
                CHECK(capture.starts == (expected->headers >= 4U ? 1U : 0U));
            }
            parse_row(line, expected);
            ++capture.rows;
        }
        line = end + 1;
    }
    CHECK(!rows || capture.rows == row_count);
    CHECK(capture.boots == 1 && capture.resets == 1 && capture.headers >= 1);
    CHECK(capture.overflows == expected_overflows);
    return capture;
}

static void boot(uint32_t flags, bool stalled)
{
    host_tick = 0;
    host_eeprom_fail = host_eeprom_hang = 0;
    wire_len = 0;
    wire[0] = '\0';
    for (unsigned i = 0; i < sizeof host_eeprom; ++i)
        host_eeprom[i] = (uint8_t)(i * 37U + 19U);
    host_eeprom_reads = host_eeprom_writes = 0;
    host_adc[0] = 0;
    host_adc[2] = 2;
    host_adc[6] = 3119;
    host_adc_fail[2] = 0;
    RCC->CSR = flags;
    host_usart_stall(stalled);
    app_init();
    CHECK(supervisor_reset_flags() == flags);
    /* Simulate the hardware having applied the clear after the snapshot. */
    CHECK(RCC->CSR & RCC_CSR_RMVF);
    RCC->CSR = 0;
    CHECK(host_eeprom_writes == 0);
    check_uart();
}

static void task_at(uint32_t now)
{
    host_tick = now;
    app_task(now);
}

static int output(uint16_t pin) { return (GPIOC->ODR & pin) ? 255 : 0; }

typedef struct {
    unsigned conversions;
    uint32_t tick, watchdog;
    int heat, fan;
} cycle_t;

static void run(bool stalled, cycle_t cycles[RUN_END / 10U], bool compare)
{
    boot(RCC_CSR_PORRSTF | RCC_CSR_PINRSTF, stalled);
    if (!app_get_status()->display_units_f)
        app_toggle_display_units();
    profiles_select_builtin(PROFILE_BUILTIN_SN63PB37);
    unsigned boot_reads = host_eeprom_reads;
    unsigned idle_reads = 0;
    unsigned stopping_reads = 0;

    for (uint32_t now = 250U; now <= RUN_END; now += 10U) {
        /* Start the hold before all 32 EEPROM chunks can be read. */
        if (now < 1120U && now % 250U != 0U && now != 1110U)
            continue;
        if (now == 1120U) {
            app_toggle_heat_force(now);
            idle_reads = host_eeprom_reads;
            CHECK(idle_reads > boot_reads && idle_reads - boot_reads < 32U);
        }
        if (now == 2250U || now == 3250U)
            app_toggle_fan_force();
        if (now == 4120U) {
            app_toggle_heat_force(now);
            app_toggle_profile(now);
        }
        if (now == 5250U) {
            app_toggle_profile_pause(now);
            CHECK(profiles_get_status()->active && profiles_get_status()->paused);
        }
        if (now == 6250U)
            host_adc_fail[2] = 1;
        if (now == 7000U) {
            CHECK(supervisor_stop()->cause == STOP_PROBE);
            stopping_reads = host_eeprom_reads;
        }
        if (now == 7100U)
            host_adc_fail[2] = 0;

        unsigned before = host_adc_polls;
        IWDG->KR = 0;
        task_at(now);
        cycle_t actual = {host_adc_polls - before, host_tick, IWDG->KR,
                          output(HEAT_CTRL_Pin), output(FAN_CTRL_Pin)};
        CHECK(actual.tick == now);
        CHECK(actual.conversions == (now % 250U == 0 ? 3U : 0U));
        CHECK(actual.watchdog == (now % 250U == 0 ? 0xaaaaU : 0U));
        if (compare) {
            cycle_t expected = cycles[now / 10U - 1U];
            CHECK(actual.conversions == expected.conversions && actual.tick == expected.tick &&
                  actual.watchdog == expected.watchdog && actual.heat == expected.heat &&
                  actual.fan == expected.fan);
        } else {
            cycles[now / 10U - 1U] = actual;
        }
        if (now == 2000U)
            CHECK(actual.heat == 255 && actual.fan == 0);
        if (now == 6000U)
            CHECK(actual.heat == 0 && actual.fan == 0);
        if (now == 7000U)
            CHECK(actual.heat == 0 && actual.fan == 255);
        if (now >= 1120U && now < 6750U)
            CHECK(host_eeprom_reads == idle_reads);
        if (now >= 7000U && now <= 7250U)
            CHECK(host_eeprom_reads == stopping_reads);
        if (now == 7250U)
            CHECK(supervisor_acknowledge());
        check_uart();
        if (stalled) {
            CHECK(host_usart_step() == -1);
            if (now == 250U) {
                /* Stop the simulated port partway through the first line. */
                host_usart_stall(false);
                for (unsigned i = 0; i < 19U; ++i) {
                    int byte = host_usart_step();
                    CHECK(byte > 0 && byte != '\n');
                    wire[wire_len++] = (char)byte;
                }
                host_usart_stall(true);
            }
            if (now == 1110U) {
                CHECK(USART1->CR1 & USART_CR1_TXEIE);
                USART1->DR = 0xA5U;
                USART1_IRQHandler();
                CHECK(USART1->DR == 0xA5U);
            }
        } else {
            drain();
        }
    }

    host_usart_stall(false);
    drain();
    for (unsigned pass = 0; pass < 40U; ++pass) {
        task_at(RUN_END);
        drain();
    }
    CHECK(!host_eeprom_writes);
}

static void run_working(void)
{
    static cycle_t cycles[RUN_END / 10U];
    run(false, cycles, false);
    static const row_t rows[] = {
        {10, 0, 0, 0, 1, "STANDBY"},
        {8, 255, 0, 75, 2, "BAKE"},
        {18, 255, 0, 75, 2, "BAKE"},
        {28, 255, 0, 75, 2, "BAKE"},
        {8, 255, 0, 1, 4, "REFLOW"},
        {18, 0, 0, 1, 4, "REFLOW"},
        {2, 0, 255, 0, 5, "STANDBY"},
        {12, 0, 0, 0, 5, "STANDBY"},
    };
    capture_t log = parse_capture(rows, sizeof rows / sizeof rows[0], 0);
    CHECK(log.headers == 5 && log.starts == 1 && !strcmp(log.start, START "SN63PB37"));
    CHECK(!strcmp(log.reset, "# reset 0x0C000000 power-on pin"));
    CHECK(log.stop && !strcmp(log.stop, "# stop PROBE RIGHT"));
    CHECK(log.ack && !strcmp(log.ack, "# ack PROBE RIGHT"));
    CHECK(!log.replacement && !log.errors && log.dumped == 256);
}

static void run_stalled(void)
{
    static cycle_t cycles[RUN_END / 10U];
    run(false, cycles, false);
    run(true, cycles, true);
    capture_t log = parse_capture(NULL, 0, 0);
    CHECK(log.headers == 5 && log.starts == 1 && log.rows < 8);
    CHECK(log.stop && !strcmp(log.stop, "# stop PROBE RIGHT"));
    CHECK(log.ack && !strcmp(log.ack, "# ack PROBE RIGHT"));
    CHECK(!log.replacement && !log.errors && log.dumped == 256);
}

static void replacement(void)
{
    boot(RCC_CSR_PORRSTF, true);
    for (unsigned now = 100; now <= 1000; now += 10)
        task_at(now);
    supervisor_cycle_t c = {
        .valid = {true, true}, .cj_valid = true, .control_complete = true,
        .peak = {2801, 250},
    };
    CHECK(!supervisor_step(1250, &c));
    CHECK(supervisor_stop()->cause == STOP_OVERTEMP);
    c.peak[0] = 250;
    for (unsigned now = 1500; now <= 45000; now += 250)
        CHECK(!supervisor_step(now, &c));
    c.uncalibrated[1] = 200;
    CHECK(!supervisor_step(45250, &c));
    CHECK(supervisor_stop()->cause == STOP_STUCK);
    CHECK(supervisor_stop()->side == SIDE_RIGHT);
    CHECK(!supervisor_acknowledge());
    c.uncalibrated[1] = 0;
    CHECK(!supervisor_step(45500, &c));
    CHECK(supervisor_acknowledge());

    task_at(45500);
    host_usart_stall(false);
    drain();
    task_at(45500);
    drain();
    capture_t log = parse_capture(NULL, 0, 0);
    CHECK(log.stop && !strcmp(log.stop, "# stop OVERTEMP LEFT"));
    CHECK(log.replacement && !strcmp(log.replacement, "# stop STUCK RIGHT"));
    CHECK(log.ack && !strcmp(log.ack, "# ack STUCK RIGHT"));
    CHECK(log.stop < log.replacement && log.replacement < log.ack);
}

static void event_queue_pressure(void)
{
    boot(RCC_CSR_PORRSTF, true);
    for (unsigned i = 0; i < 32U; ++i)
        serial_log_profile_start(host_tick, "SAC305");
    serial_log_stop(STOP_PROBE, SIDE_RIGHT, false);
    serial_log_stop(STOP_PROBE, SIDE_RIGHT, true);
    serial_log_task(host_tick, false);
    CHECK(host_usart_step() == -1);

    host_usart_stall(false);
    drain();
    for (unsigned i = 0; i < 32U; ++i) {
        serial_log_task(host_tick, false);
        drain();
    }
    capture_t log = parse_capture(NULL, 0, 1);
    CHECK(log.stop && !strcmp(log.stop, "# stop PROBE RIGHT"));
    CHECK(log.ack && !strcmp(log.ack, "# ack PROBE RIGHT"));
    CHECK(log.stop < log.ack);
    CHECK(log.starts == 16);
}

static void boot_stops(void)
{
    safety_crash(STOP_HARDFAULT);
    boot(RCC_CSR_SFTRSTF | RCC_CSR_PINRSTF, false);
    unsigned reads = host_eeprom_reads;
    task_at(250);
    drain();
    capture_t log = parse_capture(NULL, 0, 0);
    CHECK(!strcmp(log.reset, "# reset 0x14000000 pin software"));
    CHECK(log.stop && !strcmp(log.stop, "# stop HARDFAULT BOTH"));
    CHECK(log.dumped == 0 && host_eeprom_reads == reads);

    boot(RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF | RCC_CSR_LPWRRSTF, false);
    reads = host_eeprom_reads;
    task_at(250);
    drain();
    log = parse_capture(NULL, 0, 0);
    CHECK(!strcmp(log.reset, "# reset 0xE0000000 independent-watchdog window-watchdog low-power"));
    CHECK(log.stop && !strcmp(log.stop, "# stop WATCHDOG BOTH"));
    CHECK(log.dumped == 0 && host_eeprom_reads == reads);
}

static void dump_failure(bool hang)
{
    boot(RCC_CSR_PORRSTF, false);
    unsigned reads = host_eeprom_reads;
    host_eeprom_hang = hang;
    host_eeprom_fail = !hang;

    task_at(240);
    drain();
    CHECK(host_tick == 240 && host_eeprom_reads == reads);
    task_at(250);
    drain();
    CHECK(host_eeprom_reads == reads + 1 && host_eeprom_len == 8 && host_eeprom_timeout <= 5);
    for (unsigned now = 260; now < 500; now += 10) {
        task_at(now);
        drain();
    }
    capture_t log = parse_capture(NULL, 0, 0);
    CHECK(log.errors == 1 && log.dumped == 0 && host_eeprom_reads == reads + 1 && !host_eeprom_writes);
}

static void dump_nack(void) { dump_failure(false); }
static void dump_timeout(void) { dump_failure(true); }

static void check_profile_start_name(const char *line)
{
    unsigned from = wire_len;
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
    task_at(host_tick);
    drain();
    CHECK(strstr(wire + from, line));
    app_abort_profile();
}

static void custom_profile_start_names(void)
{
    boot(RCC_CSR_PORRSTF, false);
    profiles_select_slot(0U);
    check_profile_start_name(START "CUSTOM 1\n");

    profiles_adjust_edit_target_c_x10(5);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    boot(RCC_CSR_PORRSTF, false);
    profiles_select_slot(0U);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1205);
    check_profile_start_name(START "CUSTOM 1\n");

    CHECK(profiles_restore_defaults() == STORAGE_SAVE_WRITTEN);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1200);
    check_profile_start_name(START "CUSTOM 1\n");

    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    check_profile_start_name(START "SAC305\n");
}

#define DAMAGED "# error: damaged line\n"
#define LONG "# error: line too long\n"
#define UNKNOWN "# error: unknown command\n"
#define RX_ERRORS (USART_SR_ORE | USART_SR_NE | USART_SR_FE | USART_SR_PE)
static const char help_reply[] =
    "# help ?\n# about\n# values\n# list profiles\n# list settings\n"
    "# select profile <id>\n# reflow\n# bake <C> [seconds]\n# stop\n# quiet\n"
    "# setting <id> <value>\n# dump profile <id>\n# export profile <id>\n"
    "# import profile <slot> t,t,...\n# import steps <slot> t/s,t/s,...\n"
    "# name profile <slot> <text>\n# backup\n# eeprom dump\n# ok\n";

static void rx(uint8_t byte, uint32_t sr)
{
    unsigned sr_reads = host_usart_sr_reads, dr_reads = host_usart_dr_reads;
    host_usart_receive(byte, sr);
    CHECK(host_usart_sr_reads == sr_reads + 1U);
    CHECK(host_usart_dr_reads == dr_reads + !!(sr & (USART_SR_RXNE | RX_ERRORS)));
    CHECK(!(USART1->SR & (USART_SR_RXNE | RX_ERRORS)));
}

static void send(const char *bytes)
{
    for (; *bytes; ++bytes)
        rx((uint8_t)*bytes, USART_SR_RXNE);
}

static void clear_wire(void)
{
    wire_len = 0;
    wire[0] = '\0';
}

static void passes(unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        task_at(host_tick);
        drain();
    }
}

static void ready(void)
{
    boot(RCC_CSR_PORRSTF, false);
    CHECK(!commands_heat_start_allowed());
    passes(40);
    CHECK(parse_capture(NULL, 0, 0).dumped == 256);
    clear_wire();
}

static void expect_reply(const char *expected)
{
    passes(25);
    CHECK(!strcmp(wire, expected));
    CHECK(serial_rx_pending() == 0);
    clear_wire();
}

static void line_rules(void)
{
    ready();
    send("hel");
    expect_reply("");
    send("p\r\n?\n");
    passes(1);
    CHECK(!commands_heat_start_allowed() && wire_len == 0);
    CHECK(serial_rx_pending() == 3);
    for (const char *p = help_reply; *p;) {
        const char *end = strchr(p, '\n') + 1;
        passes(1);
        CHECK(wire_len == (size_t)(end - help_reply));
        CHECK_BYTES(wire, help_reply, wire_len);
        CHECK(serial_rx_pending() == 3);
        p = end;
    }
    clear_wire();
    passes(1);
    CHECK(commands_heat_start_allowed() && wire_len == 0);
    expect_reply(help_reply);
    send("\r\n\n");
    expect_reply("");

    send("Help\n help\nhelp \nhelp ?\nhelp  ?\n??\nbake 150 60\n");
    expect_reply(UNKNOWN UNKNOWN UNKNOWN UNKNOWN UNKNOWN UNKNOWN UNKNOWN);
    for (unsigned i = 0; i < 250; ++i)
        send("x");
    send("\n");
    expect_reply(UNKNOWN);
    for (unsigned i = 0; i < 251; ++i)
        send("x");
    send("\n");
    expect_reply(LONG);
    for (unsigned i = 0; i < 251; ++i)
        send("x");
    send("\x18\n");
    expect_reply(DAMAGED);
    for (unsigned i = 0; i <= UINT8_MAX; ++i) {
        if ((i >= 0x20 && i <= 0x7E) || i == '\r' || i == '\n')
            continue;
        rx((uint8_t)i, USART_SR_RXNE);
        send("\n");
        expect_reply(DAMAGED);
    }
    send("hel\x18\np\n");
    expect_reply(DAMAGED UNKNOWN);

    ready();
    send("\n?");
    expect_reply("");
    send("\n");
    expect_reply(help_reply);
    CHECK(commands_heat_start_allowed());
    commands_init();
    CHECK(!commands_heat_start_allowed());
}

static void rx_faults(void)
{
    ready();
    (void)host_usart_read_dr();
    USART1->DR = '?';
    USART1->SR = USART_SR_RXNE | RX_ERRORS;
    unsigned sr_reads = host_usart_sr_reads, dr_reads = host_usart_dr_reads;
    serial_log_init(host_tick);
    CHECK(host_usart_sr_reads == sr_reads + 1U && host_usart_dr_reads == dr_reads + 1U);
    CHECK(!(host_usart_dr_cr1 & (USART_CR1_RE | USART_CR1_RXNEIE)));
    CHECK(!(USART1->SR & (USART_SR_RXNE | RX_ERRORS)));
    passes(40);
    clear_wire();
    send("\n");
    expect_reply("");
    rx('?', 0);
    send("\n");
    expect_reply("");

    const uint32_t errors[] = {USART_SR_NE, USART_SR_FE, USART_SR_PE};
    for (unsigned i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        rx('\n', errors[i]); /* Error with no new byte in DR. */
        send("\n");
        expect_reply(DAMAGED);
        send("help");
        rx('\n', USART_SR_RXNE | errors[i]); /* Bad delimiter must be discarded. */
        expect_reply("");
        send("\n");
        expect_reply(DAMAGED);
    }
    send("help");
    rx('\n', USART_SR_RXNE | USART_SR_ORE | USART_SR_FE);
    expect_reply("");
    send("\n");
    expect_reply(DAMAGED);
}

static void rx_overrun_and_full(void)
{
    ready();
    send("help");
    rx('\r', USART_SR_RXNE | USART_SR_ORE);
    send("\n");
    passes(45);
    CHECK(!strncmp(wire, help_reply, sizeof help_reply - 1));
    CHECK(!strcmp(wire + sizeof help_reply - 1, DAMAGED));
    clear_wire();

    send("help");
    rx('\n', USART_SR_ORE);
    expect_reply("");
    send("\n");
    expect_reply(DAMAGED);
    send("hel");
    rx('p', USART_SR_RXNE | USART_SR_ORE);
    send("\n");
    expect_reply(DAMAGED);

    for (unsigned i = 0; i < 506; ++i)
        send("x");
    send("\nhelp\nx\n");
    CHECK(serial_rx_pending() == 512);
    expect_reply(LONG);
    send("\n");
    expect_reply(DAMAGED);
    send("?\n");
    expect_reply(help_reply);
}

static void expect_row_reply(const char *expected)
{
    passes(25);
    char *end = strchr(wire, '\n');
    CHECK(end && !strcmp(end + 1, expected));
    *end = '\0';
    parse_row(wire, NULL);
    clear_wire();
}

static void stale_lines(void)
{
    ready();
    host_tick = 1U;
    send("hel");
    host_tick += 9999U;
    send("p\n");
    expect_row_reply(help_reply);
    host_tick += 10000U;
    send("?\n");
    expect_row_reply(help_reply);

    host_tick += 10000U;
    send("hel");
    host_tick += 10000U;
    send("p\n");
    expect_row_reply(DAMAGED);

    host_tick = UINT32_MAX - 5000U;
    send("hel");
    host_tick = 4999U;
    send("p\n");
    expect_row_reply(DAMAGED);
    send("help");
    host_tick += 10000U;
    send("\n");
    expect_row_reply(DAMAGED);
}

static void reply_pressure(void)
{
    ready();
    char full[256];
    memset(full, 'x', sizeof full);
    full[0] = '#';
    full[1] = ' ';
    full[254] = '\n';
    full[255] = '\0';
    CHECK(serial_log_reply_line(full));
    host_usart_stall(true);
    send("bake\n?");
    rx('\n', USART_SR_RXNE | USART_SR_TXE);
    CHECK(USART1->DR == '#'); /* Simultaneous RX and TX. */
    wire[wire_len++] = (char)USART1->DR;
    for (unsigned i = 0; i < 10; ++i)
        task_at(1000);
    CHECK(serial_rx_pending() == 2);
    CHECK(host_usart_step() == -1);
    host_usart_stall(false);

    /* Free TX space more slowly than a reply line needs it. */
    while (wire_len < 255U) {
        int byte = host_usart_step();
        CHECK(byte >= 0);
        wire[wire_len++] = (char)byte;
        task_at(1000);
    }
    CHECK_BYTES(wire, full, 255);
    passes(25);
    char *row = wire + 255;
    char *end = strchr(row, '\n');
    CHECK(end);
    *end = '\0';
    parse_row(row, NULL);
    CHECK(!strncmp(end + 1, UNKNOWN, sizeof UNKNOWN - 1));
    CHECK(!strcmp(end + sizeof UNKNOWN, help_reply));
    CHECK(!serial_rx_pending());
}

static uint32_t rng = 0xD1A5962U;
static uint32_t random_word(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static void cadence_pass(void)
{
    uint32_t now = host_tick + 10U;
    unsigned before = host_adc_polls;
    IWDG->KR = 0;
    task_at(now);
    CHECK(host_tick == now);
    CHECK(host_adc_polls - before == (now % 250U == 0 ? 3U : 0U));
    CHECK(IWDG->KR == (now % 250U == 0 ? 0xAAAAU : 0U));
    CHECK(!output(HEAT_CTRL_Pin) && !app_get_status()->heat_output_on);
    drain();
}

static void seeded_lines(void)
{
    ready();
    uint8_t flash[sizeof host_flash], eeprom[sizeof host_eeprom];
    unsigned writes = host_flash_programs, erases = host_flash_erases, heat = host_heat_on_writes;
    unsigned rows = 0;
    settings_data_t settings;
    memcpy(flash, host_flash, sizeof flash);
    memcpy(eeprom, host_eeprom, sizeof eeprom);
    memcpy(&settings, settings_get(), sizeof settings);

    for (unsigned i = 0; i < 4096; ++i) {
        const char *expected = UNKNOWN;
        const char *base = "bake 150 60";
        unsigned index = random_word() % strlen(base);
        unsigned mutation = random_word() % 8;
        switch (mutation) {
        case 0: /* Valid diagnostic command among the mutations. */
            send("?");
            expected = help_reply;
            break;
        case 1: /* Lost or substituted character without status flags. */
        case 2:
            for (unsigned j = 0; base[j]; ++j) {
                if (j != index)
                    rx((uint8_t)base[j], USART_SR_RXNE);
                else if (mutation == 2)
                    send("x");
            }
            break;
        case 3: /* Cut text or merge with a neighbouring command. */
            for (unsigned j = 0; j <= index; ++j)
                rx((uint8_t)base[j], USART_SR_RXNE);
            if (random_word() & 1U)
                send("help");
            break;
        case 4:
            send("hel");
            rx('p', USART_SR_RXNE | (1U << (random_word() % 4)));
            expected = DAMAGED;
            break;
        case 5:
            send("help");
            rx((uint8_t)(0x7FU + random_word() % 129U), USART_SR_RXNE);
            expected = DAMAGED;
            break;
        case 6:
            for (unsigned j = 0, len = 251U + random_word() % 250U; j < len; ++j)
                rx((uint8_t)(' ' + random_word() % 95U), USART_SR_RXNE);
            expected = LONG;
            break;
        case 7:
            rx('\n', 1U << (random_word() % 4));
            expected = DAMAGED;
            break;
        }
        if (random_word() & 1U)
            cadence_pass();
        send(random_word() & 1U ? "\r\n" : "\n");
        const char *next = expected;
        for (unsigned pass = 0; pass < 24; ++pass)
            cadence_pass();
        for (char *p = wire; *p;) {
            char *end = strchr(p, '\n');
            CHECK(end && end != p);
            if (*p == '#') {
                size_t length = (size_t)(end + 1 - p);
                CHECK(!strncmp(p, next, length));
                next += length;
            } else {
                *end = '\0';
                parse_row(p, NULL);
                ++rows;
            }
            p = end + 1;
        }
        CHECK(!*next && !serial_rx_pending());
        CHECK_BYTES(settings_get(), &settings, sizeof settings);
        CHECK_BYTES(host_flash, flash, sizeof flash);
        CHECK_BYTES(host_eeprom, eeprom, sizeof eeprom);
        CHECK(host_flash_programs == writes && host_flash_erases == erases && !host_eeprom_writes);
        CHECK(host_heat_on_writes == heat);
        CHECK(rows == host_tick / 1000U);
        clear_wire();
    }
}

static void diagnostics(void)
{
    ready();
    if (!app_get_status()->display_units_f)
        app_toggle_display_units();
    task_at(250);
    drain();
    CHECK(app_get_status()->temps.left_display_x10 != app_get_status()->temps.left_c_x10);
    clear_wire();
    send("about\nvalues\nlist profiles\nlist settings\n");
    passes(50);
    CHECK(!strcmp(wire,
        "# T-962 V2 firmware v1.0 RC commit unknown\n# ok\n"
        "# left -0.5 right -0.3 actual -0.4 cold junction -0.5 set 0.0 heat 0 fan 0 mode STANDBY stop none\n# ok\n"
        "# 0 SN63PB37\n# 1 SN60PB40\n# 2 SAC305\n# 3 LOWTEMP\n# 4 NC191AX50\n"
        "# 5 CUSTOM 1\n# 6 CUSTOM 2\n# 7 CUSTOM 3\n# 8 CUSTOM 4\n"
        "# 9 CUSTOM 5\n# 10 CUSTOM 6\n# 11 CUSTOM 7\n# 12 CUSTOM 8\n# ok\n"
        "# 0 hold target C 75.0 (30.0..260.0)\n# 1 bake minutes 0 (0..720)\n"
        "# 2 deadband C 5.0 (0.5..30.0)\n# 3 cool margin C 10.0 (1.0..50.0)\n"
        "# 4 fahrenheit display 1 (0..1)\n# 5 profile fan duty % 33 (0..100)\n"
        "# 6 case fan setpoint C 37.8 (20.0..70.0)\n# 7 graph temp scale extra % 10 (0..100)\n"
        "# 8 graph time scale extra % 10 (0..100)\n# 9 left offset C 0.0 (-20.0..20.0)\n"
        "# 10 left gain 1.000 (0.800..1.200)\n# 11 right offset C 0.0 (-20.0..20.0)\n"
        "# 12 right gain 1.000 (0.800..1.200)\n# ok\n"));
    clear_wire();

    settings_set_left_calibration(812, -7);
    settings_set_right_calibration(1191, 26);
    send("list settings\n");
    passes(18);
    CHECK(strstr(wire, "# 9 left offset C -0.7 (-20.0..20.0)\n"
                       "# 10 left gain 0.812 (0.800..1.200)\n"
                       "# 11 right offset C 2.6 (-20.0..20.0)\n"
                       "# 12 right gain 1.191 (0.800..1.200)\n# ok\n"));
    clear_wire();
}

static void live_values(void)
{
    ready();
    app_toggle_heat_force(0);
    passes(1);
    task_at(250);
    drain();
    clear_wire();
    send("values\n");
    expect_reply("# left -0.5 right -0.3 actual -0.4 cold junction -0.5 set 75.0 heat 255 fan 0 mode BAKE stop none\n# ok\n");

    app_toggle_heat_force(250);
    app_toggle_profile(250);
    task_at(750);
    drain();
    clear_wire();
    send("values\n");
    passes(4);
    char expected[60];
    const profile_status_t *profile = profiles_get_status();
    CHECK(profile->current_target_c_x10 > 0 && profile->current_target_c_x10 != profile->aim_c_x10);
    snprintf(expected, sizeof expected, "set %d.%d heat %d fan %d mode REFLOW stop none\n# ok\n",
             profile->current_target_c_x10 / 10, profile->current_target_c_x10 % 10,
             output(HEAT_CTRL_Pin), output(FAN_CTRL_Pin));
    CHECK(strstr(wire, expected));
    clear_wire();

    host_adc_fail[2] = 1;
    task_at(1000);
    drain();
    clear_wire();
    send("values\n");
    passes(4);
    CHECK(strstr(wire, "# left -0.5 right invalid actual invalid cold junction -0.5"));
    CHECK(strstr(wire, "mode REFLOW stop none\n# ok\n"));
    clear_wire();
    task_at(1250);
    task_at(1500);
    drain();
    CHECK(strstr(wire, "# stop PROBE RIGHT\n"));
    clear_wire();
    send("values\n");
    expect_reply("# left -0.5 right invalid actual invalid cold junction -0.5 set 0.0 heat 0 fan 255 mode STANDBY stop PROBE RIGHT\n# ok\n");
    host_adc_fail[2] = 0;
    host_adc_fail[6] = 1;
    task_at(1750);
    drain();
    clear_wire();
    send("values\n");
    passes(4);
    CHECK(strstr(wire, "# left invalid right invalid actual invalid cold junction invalid "));
}

static void diagnostic_grammar(void)
{
    ready();
    static const char *const invalid[] = {
        "about x\n", "values \n", "list\n", "list Profiles\n", "list profiles 1\n",
        "list settings x\n", "backup \n", "eeprom\n", "eeprom dump x\n", "quiet x\n",
        "dump profile\n", "dump profile \n", "dump profile  0\n", "dump profile +0\n",
        "dump profile -0\n", "dump profile 0 \n", "dump profile 1 2\n", "dump profile 13\n",
        "export profile\n", "export profile 0x1\n", "export profile 1.0\n", "export profile -1\n",
        "export profile 4294967296\n", "export profile 184467440737095516160\n",
    };
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        send(invalid[i]);
        passes(5);
        CHECK(!strncmp(wire, "# error: ", 9));
        CHECK(strchr(wire, '\n') == wire + wire_len - 1);
        clear_wire();
    }
    send("dump profile 0000\n");
    expect_reply("# profile SN63PB37 STEPS\n# step 1 110.0 C 90 s\n# step 2 140.0 C 90 s\n"
                 "# step 3 205.0 C 35 s\n# step 4 170.0 C 50 s\n# ok\n");
}

static void seed_serial_profiles(profile_t slots[PROFILE_CUSTOM_SLOTS])
{
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
        slots[i] = *profiles_get_by_id(PROFILE_BUILTIN_COUNT + i);
    slots[0] = (profile_t){.name = " #ok, trailing  ", .count = 5,
                          .values = {305, 5, 405, 5, 335, 5, 410, 14, 320, 16}};
    slots[1] = (profile_t){.name = "RAW TOO LONG", .count = 1, .values = {1303, 471}};
    slots[2] = (profile_t){.name = "GRID TOO LONG", .count = 2, .values = {1333, 465, 2222, 5}};
    slots[3] = (profile_t){.name = "EXACT 470", .count = 2, .values = {1250, 450, 1350, 20}};
    slots[4] = (profile_t){.name = "SHORT CURVE", .kind = PROFILE_CURVE, .count = 3,
                          .values = {1, 260, 38}};
    slots[7] = (profile_t){.name = "FULL CURVE 18 CHAR", .kind = PROFILE_CURVE, .count = 48};
    for (unsigned i = 0; i < PROFILE_MAX_VALUES; ++i)
        slots[7].values[i] = 260U - i;
    CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, slots, NULL) == STORAGE_SAVE_WRITTEN);
    profiles_init();
}

static const char *curve_values(const char *csv, uint16_t out[PROFILE_MAX_VALUES])
{
    for (unsigned i = 0; i < PROFILE_MAX_VALUES; ++i) {
        CHECK(isdigit((unsigned char)*csv));
        char *end;
        unsigned long value = strtoul(csv, &end, 10);
        CHECK(value <= 260 && end - csv <= 3);
        CHECK(*end == (i == PROFILE_MAX_VALUES - 1U ? '\n' : ','));
        out[i] = (uint16_t)value;
        csv = end + 1;
    }
    return csv;
}

static void check_export(const char *command, unsigned slot, uint16_t out[PROFILE_MAX_VALUES])
{
    send(command);
    passes(4);
    char prefix[24];
    snprintf(prefix, sizeof prefix, "import profile %u ", slot);
    CHECK(!strncmp(wire, prefix, strlen(prefix)));
    CHECK(!strcmp(curve_values(wire + strlen(prefix), out), "# ok\n"));
    clear_wire();
}

static void export_pressure(void)
{
    ready();
    profile_t slots[PROFILE_CUSTOM_SLOTS];
    seed_serial_profiles(slots);
    char full[256];
    memset(full, 'x', sizeof full - 2U);
    full[254] = '\n';
    full[255] = '\0';
    CHECK(serial_log_reply_line(full));
    host_usart_stall(true);
    send("export profile 12\nabout\n");
    task_at(0);
    task_at(0);
    CHECK(serial_rx_pending() == sizeof "about\n" - 1U);
    host_usart_stall(false);
    drain();
    CHECK(!strcmp(wire, full));
    clear_wire();

    passes(1);
    uint16_t out[PROFILE_MAX_VALUES];
    CHECK(!strncmp(wire, "import profile 8 ", sizeof "import profile 8 " - 1U));
    CHECK(*curve_values(wire + sizeof "import profile 8 " - 1U, out) == '\0');
    CHECK_BYTES(out, slots[7].values, sizeof out);
    CHECK(serial_rx_pending() == sizeof "about\n" - 1U);
    clear_wire();
    passes(4);
    CHECK(!strcmp(wire, "# ok\n# T-962 V2 firmware v1.0 RC commit unknown\n# ok\n"));
}

static void profile_exports(void)
{
    ready();
    profile_t slots[PROFILE_CUSTOM_SLOTS];
    seed_serial_profiles(slots);
    CHECK(profiles_set_step(0, 2000, 120));
    send("dump profile 5\ndump profile 9\n");
    expect_reply("# profile  #ok, trailing   STEPS\n# step 1 30.5 C 5 s\n# step 2 40.5 C 5 s\n"
                 "# step 3 33.5 C 5 s\n# step 4 41.0 C 14 s\n# step 5 32.0 C 16 s\n# ok\n"
                 "# profile SHORT CURVE CURVE\n# point 0 s 1 C\n# point 10 s 260 C\n# point 20 s 38 C\n# ok\n");

    uint16_t out[PROFILE_MAX_VALUES];
    const uint16_t short_steps[PROFILE_MAX_VALUES] = {25, 31, 41, 34, 41, 32};
    check_export("export profile 5\n", 1U, out);
    CHECK_BYTES(out, short_steps, sizeof out);
    check_export("export profile 8\n", 4U, out);
    CHECK(out[0] == 25U && out[45] == 125U && out[46] == 130U && out[47] == 135U);
    check_export("export profile 0\n", 1U, out);
    CHECK(out[0] == 25U && out[1] == 34U && out[9] == 110U && out[18] == 140U &&
          out[21] == 189U && out[22] == 205U && out[23] == 198U && out[27] == 170U && out[28] == 0U);
    check_export("export profile 9\n", 5U, out);
    CHECK_BYTES(out, slots[4].values, sizeof out);
    check_export("export profile 12\n", 8U, out);
    CHECK_BYTES(out, slots[7].values, sizeof out);
    send("export profile 6\nexport profile 7\n");
    expect_reply("# error: longer than 470 s, use backup\n# error: longer than 470 s, use backup\n");
    CHECK(profiles_get_profile()->values[0] == 2000U);
}

static void backup_roundtrip(void)
{
    ready();
    profile_t slots[PROFILE_CUSTOM_SLOTS], decoded[PROFILE_CUSTOM_SLOTS] = {0};
    seed_serial_profiles(slots);
    CHECK(profiles_set_step(0, 1999, 111));
    settings_data_t before = *settings_get();
    unsigned writes = host_flash_programs, erases = host_flash_erases, heat = host_heat_on_writes;
    uint32_t outputs = GPIOC->ODR;
    uint8_t flash[sizeof host_flash];
    memcpy(flash, host_flash, sizeof flash);

    send("backup\n");
    passes(1);
    for (unsigned i = 0; i < 16U; ++i) {
        size_t start = wire_len;
        passes(1);
        CHECK(strchr(wire + start, '\n') == wire + wire_len - 1);
        CHECK(wire_len - start <= 251U);
    }
    passes(2);
    CHECK_BYTES(settings_get(), &before, sizeof before);
    CHECK_BYTES(host_flash, flash, sizeof flash);
    CHECK(host_flash_programs == writes && host_flash_erases == erases && !host_eeprom_writes);
    CHECK(GPIOC->ODR == outputs && heat == host_heat_on_writes);
    CHECK(profiles_get_profile()->values[0] == 1999 && profiles_get_profile()->values[1] == 111);

    const char *p = wire;
    for (unsigned slot = 1; slot <= PROFILE_CUSTOM_SLOTS; ++slot) {
        profile_t *profile = &decoded[slot - 1U];
        char prefix[24];
        snprintf(prefix, sizeof prefix, "import profile %u ", slot);
        if (!strncmp(p, prefix, strlen(prefix))) {
            profile->kind = PROFILE_CURVE;
            p = curve_values(p + strlen(prefix), profile->values);
            while (profile->count < PROFILE_MAX_VALUES && profile->values[profile->count])
                ++profile->count;
        } else {
            snprintf(prefix, sizeof prefix, "import steps %u ", slot);
            CHECK(!strncmp(p, prefix, strlen(prefix)));
            p += strlen(prefix);
            do {
                unsigned whole, decimal, seconds;
                int used = 0;
                CHECK(sscanf(p, "%u.%1u/%u%n", &whole, &decimal, &seconds, &used) == 3);
                CHECK(profile->count < PROFILE_MAX_STEPS && used > 0);
                unsigned i = 2U * profile->count++;
                profile->values[i] = whole * 10U + decimal;
                profile->values[i + 1U] = seconds;
                p += used;
                CHECK(*p == ',' || *p == '\n');
            } while (*p++ == ',');
        }
        snprintf(prefix, sizeof prefix, "name profile %u ", slot);
        CHECK(!strncmp(p, prefix, strlen(prefix)));
        p += strlen(prefix);
        const char *end = strchr(p, '\n');
        CHECK(end && end - p <= PROFILE_NAME_LENGTH);
        memcpy(profile->name, p, end - p);
        p = end + 1;
    }
    CHECK(!strcmp(p, "# ok\n"));
    CHECK_BYTES(decoded, slots, sizeof decoded);
    CHECK(profiles_restore_defaults() == STORAGE_SAVE_WRITTEN);
    CHECK(strcmp(profiles_get_by_id(5)->name, decoded[0].name));
    CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, decoded, NULL) == STORAGE_SAVE_WRITTEN);
    profiles_init();
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
        CHECK_BYTES(profiles_get_by_id(PROFILE_BUILTIN_COUNT + i), &slots[i], sizeof slots[i]);
}

static void backup_snapshot(void)
{
    ready();
    profiles_select_slot(0);
    send("backup\n");
    passes(2);
    CHECK(profiles_set_step(0, 1900, 30));
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    profiles_select_slot(7);
    task_at(250);
    CHECK(profiles_set_step(0, 2010, 32));
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    passes(20);
    CHECK(strstr(wire, "import steps 8 120.0/90,150.0/90,215.0/45,180.0/60\n"
                       "name profile 8 CUSTOM 8\n# ok\n"));
    clear_wire();
    send("backup\n");
    passes(20);
    CHECK(strstr(wire, "import steps 8 201.0/32,150.0/90,215.0/45,180.0/60\n"));
}

static const char *check_dump_chunk(const char *p, unsigned offset)
{
    CHECK(!strncmp(p, "# eeprom ", 9));
    CHECK(hex_byte(p + 9) == offset && p[11] == ':');
    for (unsigned i = 0; i < 8; ++i) {
        CHECK(p[12 + 3 * i] == ' ');
        CHECK(hex_byte(p + 13 + 3 * i) == host_eeprom[offset + i]);
    }
    CHECK(p[36] == '\n');
    return p + 37;
}

static void command_eeprom(void)
{
    boot(RCC_CSR_PORRSTF, false);
    passes(2);
    clear_wire();
    send("eeprom dump\n");
    passes(1);
    CHECK(*check_dump_chunk(wire, 16U) == '\0');
    clear_wire();
    unsigned reads = host_eeprom_reads;
    static char full[256];
    memset(full, 'x', 254);
    full[254] = '\n';
    CHECK(serial_log_reply_line(full));
    host_usart_stall(true);
    task_at(209);
    CHECK(host_eeprom_reads == reads);
    host_usart_stall(false);
    drain();
    clear_wire();

    task_at(210);
    drain();
    CHECK(host_eeprom_reads == reads && !wire_len);
    task_at(250);
    drain();
    CHECK(host_eeprom_reads == reads + 1 && host_eeprom_len == 8 && host_eeprom_timeout <= 5U);
    passes(32);
    const char *p = wire;
    for (unsigned offset = 0; offset < 256; offset += 8)
        p = check_dump_chunk(p, offset);
    CHECK(!strcmp(p, "# ok\n") && host_eeprom_reads == reads + 32 && !host_eeprom_writes);
    clear_wire();
    passes(1);
    CHECK(*check_dump_chunk(wire, 24U) == '\0');
}

static void command_eeprom_errors(void)
{
    ready();
    unsigned reads = host_eeprom_reads;
    app_toggle_heat_force(0);
    passes(1);
    clear_wire();
    send("eeprom dump\n");
    passes(2);
    CHECK(!strcmp(wire, "# error: running\n"));
    clear_wire();
    app_toggle_heat_force(0);
    app_toggle_profile(0);
    passes(1);
    clear_wire();
    send("eeprom dump\n");
    expect_reply("# error: running\n");
    app_abort_profile();
    passes(1);
    clear_wire();
    CHECK(host_eeprom_reads == reads);

    send("eeprom dump\n");
    passes(2);
    CHECK(*check_dump_chunk(wire, 0) == '\0');
    clear_wire();
    host_eeprom_fail = 1;
    expect_reply("# error: eeprom read failed\n");
    CHECK(host_eeprom_reads == reads + 2 && !host_eeprom_writes);
    host_eeprom_fail = 0;
    send("eeprom dump\n");
    passes(2);
    CHECK(*check_dump_chunk(wire, 0) == '\0');
    app_toggle_heat_force(0);
    passes(3);
    CHECK(strstr(wire, "# error: running\n"));
    CHECK(host_eeprom_reads == reads + 3);
}

static void quiet_logging(void)
{
    ready();
    unsigned writes = host_flash_programs, erases = host_flash_erases;
    send("quiet\n");
    expect_reply("# quiet on\n# ok\n");
    task_at(1000);
    drain();
    CHECK(!wire_len);

    app_toggle_heat_force(1000);
    task_at(2000);
    drain();
    CHECK(!strncmp(wire, HEADER "\n", sizeof HEADER));
    char *row = strchr(wire, '\n') + 1;
    CHECK(strstr(row, ",BAKE\n"));
    clear_wire();

    app_toggle_heat_force(2000);
    app_toggle_profile(2000);
    task_at(3000);
    drain();
    CHECK(strstr(wire, START) && strstr(wire, ",REFLOW\n"));
    clear_wire();
    host_adc_fail[2] = 1;
    task_at(3250);
    task_at(3500);
    task_at(4000);
    drain();
    CHECK(strstr(wire, "# stop PROBE RIGHT\n") && !strstr(wire, ",STANDBY\n"));
    clear_wire();

    send("quiet\n");
    expect_reply("# quiet off\n# ok\n");
    task_at(5000);
    drain();
    CHECK(strstr(wire, ",STANDBY\n"));
    CHECK(host_flash_programs == writes && host_flash_erases == erases && !host_eeprom_writes);
    clear_wire();

    send("quiet\n");
    expect_reply("# quiet on\n# ok\n");
    ready();
    task_at(1000);
    drain();
    CHECK(strstr(wire, ",STANDBY\n"));
}

static void quiet_pressure(void)
{
    ready();
    char full[256];
    memset(full, 'x', sizeof full - 2);
    full[254] = '\n';
    full[255] = '\0';
    CHECK(serial_log_reply_line(full));
    host_usart_stall(true);
    send("quiet\n");
    task_at(1000);
    task_at(1000);
    host_usart_stall(false);
    drain();
    CHECK(!strcmp(wire, full));
    clear_wire();
    expect_reply("# quiet on\n# ok\n");
}

#define NOT_SAVED "# error: not saved\n"

static void command(const char *input, const char *reply)
{
    send(input);
    expect_reply(reply);
}

static void serial_button(uint16_t pin, bool pressed)
{
    if (pressed)
        GPIOB->IDR &= ~pin;
    else
        GPIOB->IDR |= pin;
    for (unsigned i = 0; i < 4; ++i) {
        task_at(host_tick + 10U);
        drain();
    }
}

static void serial_tap(uint16_t pin)
{
    serial_button(pin, true);
    serial_button(pin, false);
}

/* Advance through real app passes until the terminator arrives. */
static void timed_write(const char *input, const char *reply)
{
    send(input);
    for (unsigned i = 0; !strstr(wire, reply) && i < 32U; ++i) {
        task_at(host_tick + 10U);
        drain();
    }
    CHECK(strstr(wire, reply) && !serial_rx_pending());
    clear_wire();
}

static void write_grammar(void)
{
    ready();
    static const char *const bad[] = {
        "setting 0 75.\n", "setting 0 .5\n", "setting 0 +75\n", "setting 1 1.0\n",
        "setting 4 -0\n", "setting 9 -20.1\n", "setting 10 1.0000\n",
        "setting 0 4294967371\n", "setting 6 70.1\n", "setting 13 1\n",
        "select profile 13\n", "select profile +1\n", "select profile 1 \n",
        "import profile 1 1,0,2\n", "import profile 1 1,261\n", "import profile 1 1,\n",
        "import profile 1 1,,2\n", "import profile 1 1, 2\n", "import profile 1 1,0\n",
        "import profile 0 1,2\n", "import steps 1 29.9/5\n", "import steps 1 260.1/5\n",
        "import steps 1 30.00/5\n", "import steps 1 30/4\n", "import steps 1 30/601\n",
        "import steps 1 30/5,30/5,30/5,30/5,30/5,30/5,30/5,30/5,30/5\n",
        "import profile 1 1,2,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,"
        "0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\n",
        "name profile 1 \n", "name profile 1 1234567890123456789\n",
    };
    unsigned erases = host_flash_erases, heat = host_heat_on_writes;
    settings_data_t settings = *settings_get();
    profile_t slot = *profiles_get_by_id(5);
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        send(bad[i]);
        passes(5);
        CHECK(!strncmp(wire, "# error: ", 9) && strchr(wire, '\n') == wire + wire_len - 1U);
        clear_wire();
    }
    command("setting 4 1", "");
    command("\x18\n", DAMAGED);
    CHECK(host_flash_erases == erases && host_heat_on_writes == heat);
    CHECK_BYTES(settings_get(), &settings, sizeof settings);
    CHECK_BYTES(profiles_get_by_id(5), &slot, sizeof slot);
    command("setting 0 75\nsetting 9 -2.1\nsetting 10 1.025\nsetting 4 1\n",
            "# ok\n# ok\n# ok\n# ok\n");
    CHECK(settings_get()->hold_target_c_x10 == 750 && settings_get()->left_offset_c_x10 == -21);
    CHECK(settings_get()->left_gain_x1000 == 1025 && app_get_status()->display_units_f);
    CHECK(app_get_status()->control_target_display_x10 == 1670);
    command("select profile 5\n", "Selected profile 5: CUSTOM 1\n# ok\n");
    CHECK(settings_get_last_profile_id() == 5 && !strcmp(profiles_get_profile()->name, "CUSTOM 1"));
    CHECK(host_heat_on_writes == heat && !output(HEAT_CTRL_Pin));
    CHECK(!profiles_get_status()->active && !control_get_status()->enabled);
    ready();
    CHECK(settings_get_last_profile_id() == 5 && settings_get()->left_gain_x1000 == 1025);
}

static void serial_replay(void)
{
    ready();
    static profile_t slots[PROFILE_CUSTOM_SLOTS];
    static char backup[sizeof wire];
    for (unsigned seed = 0; seed < 4U; ++seed) {
        memset(slots, 0, sizeof slots);
        for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
            profile_t *profile = &slots[i];
            unsigned name_len = i == 7U ? 18U : 1U + random_word() % 18U;
            memset(profile->name, ' ', name_len);
            for (unsigned j = 1; j + 1U < name_len; ++j)
                profile->name[j] = ' ' + random_word() % 95U;
            profile->kind = i % 2U ? PROFILE_CURVE : PROFILE_STEPS;
            if (profile->kind == PROFILE_CURVE) {
                profile->count = i == 7U ? 48U : 2U + random_word() % 47U;
                for (unsigned j = 0; j < profile->count; ++j)
                    profile->values[j] = 1U + random_word() % 260U;
            } else {
                profile->count = 1U + random_word() % 8U;
                for (unsigned j = 0; j < profile->count; ++j) {
                    profile->values[2U * j] = 300U + random_word() % 2301U;
                    profile->values[2U * j + 1U] = 5U + random_word() % 596U;
                }
            }
        }
        CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, slots, NULL) == STORAGE_SAVE_WRITTEN);
        profiles_init();
        send("backup\n");
        passes(25);
        strcpy(backup, wire);
        clear_wire();
        CHECK(app_factory_reset() == SETTINGS_SAVE_WRITTEN);
        CHECK(memcmp(profiles_get_by_id(5), &slots[0], sizeof slots[0]));
        char *p = backup;
        for (unsigned i = 0; i < 16U; ++i) {
            char *end = strchr(p, '\n');
            CHECK(end && end > p && p[0] != '#');
            char next = end[1];
            end[1] = '\0';
            timed_write(p, "# ok\n");
            end[1] = next;
            if (i == 14U) {
                send("export profile 12\n");
                passes(4);
                CHECK(!strncmp(wire, p, end - p + 1) && !strcmp(wire + (end - p + 1), "# ok\n"));
                clear_wire();
            }
            p = end + 1;
        }
        CHECK(!strcmp(p, "# ok\n"));
        profiles_init();
        for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
            CHECK_BYTES(profiles_get_by_id(i + 5U), &slots[i], sizeof slots[i]);
        task_at(host_tick + 250U);
        drain();
        clear_wire();
    }
}

static void cross_deadline(void)
{
    host_tick = 80U;
    host_flash_on_read = NULL;
}

static void write_timing(void)
{
    ready();
    send("import profile 1 100,120\nabout\n");
    passes(1);
    host_flash_on_read = cross_deadline;
    task_at(79U); /* Preflight early, final writer check late. */
    drain();
    CHECK(host_tick == 80U && !wire_len && serial_rx_pending() == 6U && !host_flash_erases);
    CHECK(profiles_get_by_id(5)->kind == PROFILE_STEPS);
    passes(2);
    CHECK(!wire_len && !host_flash_erases);
    unsigned polls = host_adc_polls;
    task_at(249U);
    CHECK(host_adc_polls == polls && !host_flash_erases);
    task_at(250U);
    CHECK(host_adc_polls == polls + 3U && host_flash_erases == 1U && !wire_len);
    expect_reply("# ok\n# T-962 V2 firmware v1.0 RC commit unknown\n# ok\n");
    CHECK(profiles_get_by_id(5)->values[0] == 100U);

    task_at(350U);
    send("import profile 1 130,140\n");
    passes(32);
    CHECK(!wire_len && host_flash_erases == 1U);
    passes(3);
    CHECK(!strcmp(wire, NOT_SAVED) && host_flash_erases == 1U);
    CHECK(profiles_get_by_id(5)->values[0] == 100U);

    task_at(500U);
    CHECK(supervisor_reserve_flash_time(500U, 400U));
    task_at(530U); /* Early in the pass, late only for the watchdog reservation. */
    drain();
    clear_wire();
    send("import profile 1 130,140\n");
    passes(3);
    CHECK(!wire_len && host_flash_erases == 1U);
    task_at(750U);
    expect_reply("# ok\n");
    CHECK(profiles_get_by_id(5)->values[0] == 130U);
}

static void write_refusals(void)
{
    ready();
    command("select profile 5\n", "Selected profile 5: CUSTOM 1\n# ok\n");
    command("import profile 1 25,100,130\n", "# ok\n");
    profile_t old = *profiles_get_profile();
    settings_data_t settings = *settings_get();
    static uint8_t flash[sizeof host_flash];

    for (unsigned refusal = 0; refusal < 9U; ++refusal) {
        task_at(host_tick + 250U);
        drain();
        clear_wire();
        memcpy(flash, host_flash, sizeof flash);
        const char *expected = NOT_SAVED;
        switch (refusal) {
        case 0:
            profiles_start(host_tick, 250);
            expected = "# error: running\n";
            break;
        case 1:
            profiles_start(host_tick, 250);
            profiles_toggle_pause(host_tick);
            CHECK(profiles_get_status()->paused);
            expected = "# error: running\n";
            break;
        case 2:
            control_set_enabled(1U);
            expected = "# error: running\n";
            break;
        case 3:
            HEAT_CTRL_GPIO_Port->ODR |= HEAT_CTRL_Pin;
            expected = "# error: running\n";
            break;
        case 4: RCC->CR &= ~RCC_CR_HSIRDY; break;
        case 5: CHECK(supervisor_reserve_flash_time(host_tick, 500U)); break;
        case 6: host_flash_fail_unlock = 1; break;
        case 7: host_flash_fail_erase = 1; break;
        case 8: host_flash_fail_program = host_flash_programs + 2U; break;
        }
        send("name profile 1 rejected\n");
        passes(3);
        CHECK(!strcmp(wire, expected));
        CHECK_BYTES(profiles_get_profile(), &old, sizeof old);
        CHECK_BYTES(profiles_get_by_id(5), &old, sizeof old);
        CHECK_BYTES(settings_get(), &settings, sizeof settings);
        if (refusal != 8U)
            CHECK_BYTES(host_flash, flash, sizeof flash);
        profiles_init();
        profiles_select_id(5);
        CHECK_BYTES(profiles_get_profile(), &old, sizeof old);
        profiles_abort();
        control_set_enabled(0U);
        HEAT_CTRL_GPIO_Port->ODR &= ~HEAT_CTRL_Pin;
        RCC->CR |= RCC_CR_HSIRDY;
        host_flash_fail_unlock = host_flash_fail_erase = 0;
        host_flash_fail_program = 0;
        clear_wire();
    }

    task_at(host_tick + 250U);
    drain();
    clear_wire();
    host_flash_fail_erase = 1;
    command("setting 4 1\nselect profile 2\n", NOT_SAVED NOT_SAVED);
    CHECK_BYTES(settings_get(), &settings, sizeof settings);
    CHECK_BYTES(profiles_get_profile(), &old, sizeof old);
    CHECK(!app_get_status()->display_units_f);
    settings_init();
    CHECK_BYTES(settings_get(), &settings, sizeof settings);

    boot(RCC_CSR_IWDGRSTF, false);
    passes(5);
    clear_wire();
    memcpy(flash, host_flash, sizeof flash);
    unsigned lcd = host_lcd_writes;
    command("setting 4 1\nname profile 1 ignored\n", NOT_SAVED NOT_SAVED);
    CHECK(host_lcd_writes == lcd);
    CHECK_BYTES(host_flash, flash, sizeof flash);
    CHECK_BYTES(settings_get(), &settings, sizeof settings);
}

static void write_rx_during_erase(void)
{
    host_tick += 1U; /* Multiple missed SysTicks collapse into one pending interrupt. */
    DWT->CYCCNT += 74U * (SystemCoreClock / 1000U);
    rx('s', USART_SR_RXNE | USART_SR_ORE); /* A byte in DR and one lost during the stall. */
    send("etting 4 1\nname profile 2 intact\n");
}

static void write_rx_and_recheck(void)
{
    ready();
    host_flash_during_erase = write_rx_during_erase;
    send("import profile 1 25,100,130\n");
    uint32_t before = host_tick;
    passes(2);
    CHECK(host_tick == before + 74U);
    host_flash_during_erase = NULL;
    passes(6);
    CHECK(!strcmp(wire, "# ok\n" DAMAGED) && !settings_get()->display_units_f);
    CHECK(!strcmp(profiles_get_by_id(6)->name, "CUSTOM 2"));
    task_at(250U);
    drain();
    expect_reply("# ok\n" DAMAGED "# ok\n");
    CHECK(!strcmp(profiles_get_by_id(6)->name, "intact"));

    task_at(350U);
    send("name profile 2 blocked\n");
    passes(2);
    CHECK(!wire_len);
    app_toggle_heat_force(host_tick);
    passes(4);
    CHECK(strstr(wire, "# error: running\n"));
    CHECK(!strcmp(profiles_get_by_id(6)->name, "intact"));
}

static void write_editor_and_buttons(void)
{
    ready();
    command("select profile 5\n", "Selected profile 5: CUSTOM 1\n# ok\n");
    task_at(110U);
    drain();
    serial_tap(OK_START_Pin); /* Custom list. */
    serial_tap(OK_START_Pin); /* RUN/EDIT/BACK. */
    serial_tap(DOWN_Pin);
    serial_tap(OK_START_Pin); /* Open editor at POINT. */
    CHECK(!ui_editing());
    serial_tap(DOWN_Pin); /* TEMP */
    serial_tap(DOWN_Pin); /* TIME */
    profiles_set_edit_step(3U);
    task_at(host_tick + 250U);
    drain();
    clear_wire();
    unsigned lcd = host_lcd_writes;
    send("import profile 1 55,65,0\n");
    passes(2);
    CHECK(host_lcd_writes == lcd && profiles_get_edit_step() == 1U);
    passes(1);
    CHECK(host_lcd_writes > lcd && !strcmp(wire, "# ok\n"));
    CHECK(profiles_get_status()->step_count == 1U && app_get_status()->profile_step_count == 1U);
    clear_wire();

    /* TIME became BACK on a curve. Return to the menu and open the editor. */
    task_at(host_tick + 30U);
    serial_tap(OK_START_Pin);
    CHECK(!ui_editing());
    serial_tap(OK_START_Pin);
    serial_tap(DOWN_Pin); /* TEMP */
    serial_tap(OK_START_Pin);
    CHECK(ui_editing());
    clear_wire();
    command("name profile 1 blocked\n", "# error: editing\n");
    serial_tap(UP_Pin);
    serial_tap(OK_START_Pin);
    CHECK(!ui_editing());
    CHECK(profiles_get_by_id(5)->kind == PROFILE_CURVE && profiles_get_by_id(5)->count == 2);
    CHECK(profiles_get_by_id(5)->values[0] == 56 && profiles_get_by_id(5)->values[1] == 65);

    uint32_t cycle = host_tick + 250U;
    task_at(cycle);
    task_at(cycle + 90U);
    drain();
    clear_wire();
    send("name profile 1 still blocked\n");
    passes(2);
    CHECK(!wire_len);
    serial_tap(OK_START_Pin); /* Enter TEMP edit while the save is waiting. */
    CHECK(ui_editing() && !strcmp(wire, "# error: editing\n"));
    CHECK(!strcmp(profiles_get_by_id(5)->name, "CUSTOM 1"));
    serial_tap(OK_START_Pin);

    /* A pending OK must not act on a new custom menu. */
    task_at(host_tick + 250U);
    drain();
    clear_wire();
    send("select profile 6\n");
    passes(1);
    GPIOB->IDR &= ~OK_START_Pin;
    passes(2);
    uint8_t menu[sizeof host_lcd];
    memcpy(menu, host_lcd, sizeof menu);
    for (unsigned i = 0; i < 10; ++i)
        task_at(host_tick + 10U);
    CHECK_BYTES(host_lcd, menu, sizeof menu);
    serial_button(OK_START_Pin, false);

    /* Selecting a built-in from this menu uses the normal start guard. */
    task_at(host_tick + 250U);
    drain();
    clear_wire();
    send("select profile 2\n");
    passes(1);
    passes(3);
    CHECK(profiles_get_profile() == profiles_get_by_id(2));
    unsigned heat = host_heat_on_writes;
    serial_tap(OK_START_Pin);
    CHECK(!profiles_get_status()->active && host_heat_on_writes == heat);
    for (unsigned i = 0; i < 42; ++i)
        task_at(host_tick + 10U);
    serial_tap(OK_START_Pin);
    CHECK(profiles_get_status()->active);
}

static void write_post_graph(void)
{
    ready();
    command("quiet\nselect profile 5\nimport profile 1 1,1\n",
            "# quiet on\n# ok\nSelected profile 5: CUSTOM 1\n# ok\n# ok\n");
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
    for (unsigned i = 0; i < 42U; ++i) {
        task_at(host_tick + 250U);
        drain();
    }
    CHECK(profiles_get_status()->completed && !profiles_get_status()->active);
    clear_wire();
    uint8_t graph[sizeof host_lcd];
    memcpy(graph, host_lcd, sizeof graph);
    send("name profile 1 renamed\n");
    passes(2);
    CHECK_BYTES(host_lcd, graph, sizeof graph);
    passes(1);
    CHECK(memcmp(host_lcd, graph, sizeof graph));
    CHECK(!strcmp(wire, "# ok\n"));
    task_at(host_tick + 30U);
    serial_tap(DOWN_Pin);
    serial_tap(OK_START_Pin);
    serial_tap(OK_START_Pin);
    CHECK(ui_editing());
}

static void write_stop_precedence(void)
{
    ready();
    send("setting 4 1\n");
    passes(2);
    CHECK(app_get_status()->display_units_f && !wire_len);
    supervisor_cycle_t hot = {
        .valid = {true, true}, .cj_valid = true,
        .peak = {3000, 3000}, .control_complete = true,
    };
    supervisor_step(host_tick, &hot);
    CHECK(supervisor_stop()->cause == STOP_OVERTEMP);
    passes(1);
    unsigned lcd = host_lcd_writes;
    passes(2);
    CHECK(host_lcd_writes == lcd && !strcmp(wire, "# stop OVERTEMP LEFT\n# ok\n"));
}

int main(void)
{
    int failed = test_case("serial stream, Celsius, modes, pause, stop, ack and EEPROM", run_working);
    failed |= test_case("stalled TX preserves control cycles, outputs, feeds and whole lines", run_stalled);
    failed |= test_case("a full TX ring retains the original and replacement stop and ack", replacement);
    failed |= test_case("event overflow preserves room for stop and ack and logs one overflow", event_queue_pressure);
    failed |= test_case("reset reasons and stops latched at boot", boot_stops);
    failed |= test_case("EEPROM read error is reported once", dump_nack);
    failed |= test_case("EEPROM timeout is bounded and reported once", dump_timeout);
    failed |= test_case("serial names custom profiles CUSTOM 1 and built-in SAC305", custom_profile_start_names);
    failed |= test_case("serial line boundaries, grammar, lengths and one reply line per pass", line_rules);
    failed |= test_case("USART clears stale state and discards bad or stale DR", rx_faults);
    failed |= test_case("USART overrun order, RX overflow marker and recovery", rx_overrun_and_full);
    failed |= test_case("partial lines expire at 10 seconds, including tick wrap", stale_lines);
    failed |= test_case("TX stall protects whole replies and gives rows priority", reply_pressure);
    failed |= test_case("4096 seeded serial mutations preserve control cadence and stored data", seeded_lines);
    failed |= test_case("about, Celsius diagnostics and both lists", diagnostics);
    failed |= test_case("values reflect active modes, outputs and invalid sensors", live_values);
    failed |= test_case("read-only grammar rejects extra, missing and invalid arguments", diagnostic_grammar);
    failed |= test_case("profile dumps and curve export preserve points and rounded step endpoints", profile_exports);
    failed |= test_case("maximum curve export retries as one line under TX pressure", export_pressure);
    failed |= test_case("backup decodes and restores every slot bit for bit without mutating the oven", backup_roundtrip);
    failed |= test_case("backup uses one slot-table snapshot across operator saves", backup_snapshot);
    failed |= test_case("command EEPROM bytes, backpressure, time gate and boot separation", command_eeprom);
    failed |= test_case("command EEPROM refuses active runs and reports failures", command_eeprom_errors);
    failed |= test_case("quiet suppresses standby rows and preserves runs, events and reset behavior", quiet_logging);
    failed |= test_case("quiet drops a pending standby row under TX pressure", quiet_pressure);
    failed |= test_case("serial write grammar and settings persistence", write_grammar);
    failed |= test_case("seeded serial backup factory reset replay and full-curve export", serial_replay);
    failed |= test_case("serial flash deadline, deferred lines and bounded passes", write_timing);
    failed |= test_case("serial flash refuses safely and rolls back both records", write_refusals);
    failed |= test_case("serial reception during flash and run recheck", write_rx_and_recheck);
    failed |= test_case("serial redraw, held keys, and edits preserve the replacement", write_editor_and_buttons);
    failed |= test_case("serial replacement retires the completed run graph", write_post_graph);
    failed |= test_case("latched STOP takes precedence over a queued serial redraw", write_stop_precedence);
    return failed;
}
