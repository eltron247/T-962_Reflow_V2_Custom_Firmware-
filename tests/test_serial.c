#include "app.h"
#include "commands.h"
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
    return failed;
}
