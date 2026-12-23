#include "app.h"
#include "serial_log.h"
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
    CHECK((USART1->CR1 & ~USART_CR1_TXEIE) == (USART_CR1_TE | USART_CR1_UE));
    CHECK(!(USART1->CR1 & (USART_CR1_RE | USART_CR1_RXNEIE)));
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
    check_profile_start_name(START "CUSTOM\n");

    profiles_adjust_edit_target_c_x10(5);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    boot(RCC_CSR_PORRSTF, false);
    CHECK(profiles_get_profile()->steps[0].target_c_x10 == 1205);
    check_profile_start_name(START "CUSTOM\n");

    CHECK(profiles_restore_defaults() == STORAGE_SAVE_WRITTEN);
    CHECK(profiles_get_profile()->steps[0].target_c_x10 == 1200);
    check_profile_start_name(START "CUSTOM\n");

    /* Inject an invalid working count into RAM. The failed save keeps it
     * in the session copy, so selecting that copy exercises the fallback.
     */
    profile_t *working = (profile_t *)profiles_get_profile();
    working->step_count = 0;
    CHECK(profiles_save() == STORAGE_SAVE_FAILED);
    profiles_select_saved();
    CHECK(profiles_get_profile()->step_count == 4);
    check_profile_start_name(START "CUSTOM\n");

    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    check_profile_start_name(START "SAC305\n");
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
    failed |= test_case("serial names custom profiles CUSTOM and built-in SAC305", custom_profile_start_names);
    return failed;
}
