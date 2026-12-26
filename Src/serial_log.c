#include "serial_log.h"
#include "app.h"
#include "control.h"
#include "faults.h"
#include "storage.h"
#include "temps.h"
#include <stdio.h>
#include <string.h>

#define TX_SIZE 256U
#define TX_MASK (TX_SIZE - 1U)
#define RX_SIZE 512U
#define RX_MASK (RX_SIZE - 1U)
#define RX_ERRORS (USART_SR_ORE | USART_SR_NE | USART_SR_FE | USART_SR_PE)
#define RX_BAD_BYTE (USART_SR_NE | USART_SR_FE | USART_SR_PE)
#ifndef SERIAL_READ_SR
#define SERIAL_READ_SR() (USART1->SR)
#define SERIAL_READ_DR() (USART1->DR)
#endif
#define EVENT_COUNT 32U
#define SAFETY_RESERVE 16U
#define LOG_HEADER "# Time, Temp0, Temp1, Temp2, Temp3, Set, Actual, Heat, Fan, ColdJ, Mode\n"
#define START_PREFIX "Starting reflow with profile: "

typedef enum { STANDBY, BAKE, REFLOW } log_mode_t;
typedef enum { HEADER, START, STOP, ACK, SIDES } event_kind_t;

typedef struct {
    event_kind_t kind;
    union {
        char name[sizeof(((profile_t *)0)->name) + 1U];
        struct { stop_cause_t cause; stop_side_t side; } safety;
    };
} log_event_t;

static char tx[TX_SIZE];
static volatile unsigned head, tail;
static uint8_t rx[RX_SIZE];
static volatile unsigned rx_head, rx_tail;
static uint32_t rx_last_tick;
static bool rx_open, rx_damaged;
static unsigned rx_stop_prefix;
static bool rx_stop_buffered;
static volatile bool rx_stop_pending, rx_stop_fence;
static volatile unsigned rx_stop_end;
static log_event_t events[EVENT_COUNT];
static unsigned event_head, event_tail, event_used, boot_step;
static bool event_overflow, dump_failed;
static uint16_t dump_offset;
static uint32_t mode_start, last_row;
static bool row_pending, row_standby, quiet;
static char row[80];
static log_mode_t mode;

static unsigned tx_free(void)
{
    return (tail - head - 1U) & TX_MASK;
}

static bool enqueue(const char *line, size_t len)
{
    if (len > tx_free())
        return false;

    unsigned next = head;
    for (size_t i = 0; i < len; ++i) {
        tx[next] = line[i];
        next = (next + 1U) & TX_MASK;
    }
    /* Only main writes head. Publish after copying the entire line. */
    __DMB();
    head = next;
    USART1->CR1 |= USART_CR1_TXEIE;
    return true;
}

static bool enqueue_text(const char *line)
{
    return enqueue(line, strlen(line));
}

bool serial_log_reply_line(const char *line)
{
    return !row_pending && enqueue_text(line);
}

bool serial_log_toggle_quiet(void)
{
    quiet = !quiet;
    if (quiet && row_pending && row_standby)
        row_pending = false;
    return quiet;
}

unsigned serial_rx_pending(void)
{
    unsigned count = rx_head - rx_tail;
    __DMB();
    return count;
}

uint8_t serial_rx_read(void)
{
    unsigned next = rx_tail;
    uint8_t byte = rx[next & RX_MASK];
    __DMB();
    rx_tail = next + 1U;
    return byte;
}

bool serial_rx_take_stop(void)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    bool pending = rx_stop_pending;
    rx_stop_pending = false;
    __set_PRIMASK(primask);
    return pending;
}

void serial_rx_retire_stop_fence(void)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    unsigned remaining = rx_stop_end - rx_tail;
    if (!remaining || remaining > RX_SIZE)
        rx_stop_fence = false;
    __set_PRIMASK(primask);
}

bool serial_rx_start_blocked(void)
{
    /* The reader has consumed this command's delimiter. Equality matters
     * if the stop arrived after it and every stop byte was dropped. */
    return rx_stop_fence && rx_stop_end - rx_tail <= RX_SIZE;
}

static bool receive(uint8_t byte)
{
    unsigned next = rx_head;
    unsigned free = RX_SIZE - (next - rx_tail);
    if (!free)
        return false;
    /* Reserve the final slot to mark the first byte lost to overflow. */
    rx[next & RX_MASK] = free == 1U ? 0U : byte;
    __DMB();
    rx_head = next + 1U;
    return free > 1U;
}

static void damage_line(void)
{
    receive(0U);
    rx_stop_prefix = sizeof "stop";
    rx_damaged = true;
}

bool serial_rx_before_flash(void)
{
    /* Keep RX from opening a new line between this check and flash busy.
     * SysTick remains enabled for the HAL. */
    bool enabled = NVIC_GetEnableIRQ(USART1_IRQn);
    NVIC_DisableIRQ(USART1_IRQn);
    if (rx_open && !rx_damaged)
        damage_line();
    return enabled;
}

void serial_rx_after_flash(bool was_enabled)
{
    if (was_enabled)
        NVIC_EnableIRQ(USART1_IRQn);
}

static void receive_byte(uint8_t byte)
{
    static const char stop[] = "stop";
    if (byte == '\r' || byte == '\n') {
        if (rx_stop_prefix == sizeof stop - 1U) {
            /* Mark the ordered reply in the ring independently of the
             * stop signal. A clean wire boundary can follow a lost one. */
            receive(rx_stop_buffered ? SERIAL_RX_STOP_END : SERIAL_RX_CANCEL_END);
            rx_stop_end = rx_head;
            rx_stop_fence = rx_stop_pending = true;
        } else {
            receive(byte);
        }
        rx_stop_prefix = 0;
        rx_stop_buffered = true;
        rx_open = rx_damaged = false;
    } else {
        bool buffered = receive(byte >= 0x20U && byte <= 0x7EU ? byte : 0U);
        if (rx_stop_prefix < sizeof stop - 1U && byte == stop[rx_stop_prefix]) {
            ++rx_stop_prefix;
            rx_stop_buffered = rx_stop_buffered && buffered;
        } else {
            rx_stop_prefix = sizeof stop;
        }
        rx_open = true;
    }
}

void USART1_IRQHandler(void)
{
    uint32_t sr = SERIAL_READ_SR();
    if (sr & (USART_SR_RXNE | RX_ERRORS)) {
        uint8_t byte = (uint8_t)SERIAL_READ_DR();
        uint32_t now = HAL_GetTick();
        /* The 10 s gap is the requirement. Keep the line open but damage it. */
        if (rx_open && now - rx_last_tick >= 10000U)
            damage_line();
        rx_last_tick = now;
        if ((sr & USART_SR_RXNE) && !(sr & RX_BAD_BYTE)) {
            /* Reject a line ending on an interrupt that reported a loss.
             * The missing byte after DR can also damage the next line. */
            if ((sr & USART_SR_ORE) && (byte == '\r' || byte == '\n'))
                damage_line();
            receive_byte(byte);
        }
        /* With ORE the byte in DR predates the loss, even if it ended a line. */
        if (sr & RX_ERRORS) {
            damage_line();
            rx_open = true;
        }
    }
    if (tail != head && (USART1->CR1 & USART_CR1_TXEIE) && (sr & USART_SR_TXE)) {
        USART1->DR = (uint8_t)tx[tail];
        tail = (tail + 1U) & TX_MASK;
    }
    if (tail == head)
        USART1->CR1 &= ~USART_CR1_TXEIE;
}

void serial_log_init(uint32_t now)
{
    RCC->APB2ENR |= RCC_APB2ENR_USART1EN;
    (void)RCC->APB2ENR;
    NVIC_DisableIRQ(USART1_IRQn);
    USART1->CR1 = 0U;
    USART1->CR2 = 0U;
    USART1->CR3 = 0U;
    USART1->BRR = (8000000U + 115200U / 2U) / 115200U;

    head = tail = 0;
    rx_head = rx_tail = 0;
    rx_stop_prefix = rx_stop_end = 0;
    rx_stop_pending = rx_stop_fence = false;
    rx_stop_buffered = true;
    rx_open = rx_damaged = row_pending = quiet = false;
    event_head = event_tail = event_used = boot_step = 0;
    event_overflow = dump_failed = false;
    dump_offset = 0;
    mode_start = last_row = now;
    mode = STANDBY;

    (void)SERIAL_READ_SR();
    (void)SERIAL_READ_DR();
    USART1->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE;
    NVIC_ClearPendingIRQ(USART1_IRQn);
    NVIC_SetPriority(USART1_IRQn, (1U << __NVIC_PRIO_BITS) - 1U);
    NVIC_EnableIRQ(USART1_IRQn);
}

static void record_event(log_event_t event)
{
    /* Keep room for stops and acknowledgements despite stalled mode traffic. */
    unsigned limit = event.kind == STOP || event.kind == ACK
        ? EVENT_COUNT : EVENT_COUNT - SAFETY_RESERVE;
    if (event_used >= limit) {
        event_overflow = true;
        return;
    }
    events[event_head] = event;
    event_head = (event_head + 1U) % EVENT_COUNT;
    ++event_used;
}

void serial_log_stop(stop_cause_t cause, stop_side_t side, bool acknowledged)
{
    record_event((log_event_t){
        .kind = acknowledged ? ACK : STOP,
        .safety = {cause, side},
    });
}

void serial_log_sides_apart(void)
{
    record_event((log_event_t){.kind = SIDES});
}

void serial_log_profile_start(uint32_t now, const char *name)
{
    log_event_t event = {.kind = START};
    for (size_t i = 0; i < sizeof event.name - 1U && name[i]; ++i) {
        unsigned char c = (unsigned char)name[i];
        event.name[i] = c >= ' ' && c <= '~' ? (char)c : '?';
    }
    mode = REFLOW;
    mode_start = now;
    record_event(event);
}

static bool send_events(void)
{
    char line[128];
    /* The boot lines fit the empty buffer, so they leave before any reply. */
    while (boot_step < 4U) {
        const char *message = boot_step == 0U ? LOG_HEADER : "# boot\n";
        if (boot_step == 2U) {
            if (!storage_flash_too_small()) {
                ++boot_step;
                continue;
            }
            snprintf(line, sizeof line, "# flash %u KB, under %u: settings and profiles are not saved\n",
                     (unsigned)storage_flash_size_kb(), STORAGE_FLASH_MIN_KB);
            message = line;
        } else if (boot_step == 3U) {
            uint32_t reset = supervisor_reset_flags();
            snprintf(line, sizeof line, "# reset 0x%08lX%s%s%s%s%s%s\n", (unsigned long)reset,
                     reset & RCC_CSR_PORRSTF ? " power-on" : "",
                     reset & RCC_CSR_PINRSTF ? " pin" : "",
                     reset & RCC_CSR_SFTRSTF ? " software" : "",
                     reset & RCC_CSR_IWDGRSTF ? " independent-watchdog" : "",
                     reset & RCC_CSR_WWDGRSTF ? " window-watchdog" : "",
                     reset & RCC_CSR_LPWRRSTF ? " low-power" : "");
            message = line;
        }
        if (!enqueue_text(message))
            return false;
        ++boot_step;
    }

    while (event_used) {
        const log_event_t *event = &events[event_tail];
        switch (event->kind) {
        case HEADER:
            if (!enqueue_text(LOG_HEADER))
                return false;
            break;
        case SIDES:
            if (!enqueue_text("# sides apart\n"))
                return false;
            break;
        case START:
            snprintf(line, sizeof line, LOG_HEADER START_PREFIX "%s\n", event->name);
            if (!enqueue_text(line))
                return false;
            break;
        case STOP:
        case ACK:
            snprintf(line, sizeof line, "# %s %s %s\n", event->kind == STOP ? "stop" : "ack",
                     stop_cause_name(event->safety.cause), stop_side_name(event->safety.side));
            if (!enqueue_text(line))
                return false;
            break;
        }
        event_tail = (event_tail + 1U) % EVENT_COUNT;
        --event_used;
    }
    if (event_overflow) {
        if (!enqueue_text("# log event overflow\n"))
            return false;
        event_overflow = false;
    }
    return true;
}

static void decimal(char out[8], int16_t value)
{
    unsigned magnitude = (unsigned)(value < 0 ? -value : value);
    snprintf(out, 8, "%s%u.%u", value < 0 ? "-" : "", magnitude / 10U, magnitude % 10U);
}

static void format_row(uint32_t now, const profile_status_t *profile)
{
    static const char *const mode_names[] = {"STANDBY", "BAKE", "REFLOW"};
    const app_temps_t *temps = &app_get_status()->temps;
    char left[8], right[8], average[8], cj[8];
    int sum = temps->left_c_x10 + temps->right_c_x10;
    /* Board temperatures, all but the cold junction's. */
    int target = mode == REFLOW ? temps_board_setpoint_c_x10(profile->current_target_c_x10) :
                 mode == BAKE ? control_hold_shown_c_x10() : 0;
    unsigned long elapsed = now - mode_start;
    int16_t mean = (int16_t)((sum + (sum < 0 ? -1 : 1)) / 2);
    decimal(left, app_shown_side_c_x10(temps->left_c_x10, mean));
    decimal(right, app_shown_side_c_x10(temps->right_c_x10, mean));
    decimal(average, temps_board_c_x10(mean));
    decimal(cj, temps->cj_c_x10);
    snprintf(row, sizeof row, "%lu.%lu,%s,%s,0.0,0.0,%d,%s,%u,%u,%s,%s\n",
             elapsed / 1000U, elapsed / 100U % 10U, left, right,
             (target + (target < 0 ? -5 : 5)) / 10, average,
             HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin ? 255U : 0U,
             FAN_CTRL_GPIO_Port->ODR & FAN_CTRL_Pin ? 255U : 0U, cj, mode_names[mode]);
}

serial_dump_result_t serial_log_dump_chunk(uint16_t offset, bool command)
{
    static const char hex[] = "0123456789ABCDEF";
    uint8_t data[STORAGE_DUMP_CHUNK_BYTES];
    char line[] = "# eeprom AA:" " xx xx xx xx xx xx xx xx\n";
    if (row_pending || tx_free() < sizeof line - 1U)
        return SERIAL_DUMP_WAIT;

    /* The ISR can only free TX space. This chunk or its error will fit. */
    if (!storage_read_dump_chunk(offset, data)) {
        enqueue_text(command ? "# error: eeprom read failed\n" : "# eeprom read failed\n");
        return SERIAL_DUMP_FAILED;
    }
    line[9] = hex[offset >> 4];
    line[10] = hex[offset & 15U];
    for (unsigned i = 0; i < sizeof data; ++i) {
        line[13U + 3U * i] = hex[data[i] >> 4];
        line[14U + 3U * i] = hex[data[i] & 15U];
    }
    enqueue(line, sizeof line - 1U);
    return SERIAL_DUMP_SENT;
}

void serial_log_mode_update(uint32_t now)
{
    const profile_status_t *profile = profiles_get_status();
    log_mode_t current = profile->active ? REFLOW :
                         control_get_status()->enabled ? BAKE : STANDBY;
    if (current != mode) {
        mode = current;
        mode_start = now;
        record_event((log_event_t){.kind = HEADER});
    }
}

void serial_log_task(uint32_t now, bool eeprom_time)
{
    bool events_sent = send_events();
    uint32_t row_periods = (now - last_row) / 1000U;
    if (row_periods) {
        last_row += row_periods * 1000U;
        /* Keep the latest due row when TX is busy. Give it room to catch up. */
        if (!quiet || mode != STANDBY) {
            format_row(now, profiles_get_status());
            row_standby = mode == STANDBY;
            row_pending = true;
        }
    }
    if (events_sent && row_pending)
        row_pending = !enqueue_text(row);
    if (events_sent && !row_pending && eeprom_time && mode == STANDBY &&
        supervisor_stop()->cause == STOP_NONE && !dump_failed &&
        dump_offset < STORAGE_EEPROM_TOTAL_SIZE_BYTES) {
        serial_dump_result_t result = serial_log_dump_chunk(dump_offset, false);
        if (result == SERIAL_DUMP_SENT)
            dump_offset += STORAGE_DUMP_CHUNK_BYTES;
        dump_failed = result == SERIAL_DUMP_FAILED;
    }
}
