#ifndef SERIAL_LOG_H
#define SERIAL_LOG_H

#include "supervisor.h"

void serial_log_init(uint32_t now);
void serial_log_stop(stop_cause_t cause, stop_side_t side, bool acknowledged);
void serial_log_profile_start(uint32_t now, const char *name);
void serial_log_sides_apart(void);
void serial_log_mode_update(uint32_t now);
void serial_log_task(uint32_t now, bool eeprom_time);
/* Queue one whole, newline-terminated reply line, or retry on another pass. */
bool serial_log_reply_line(const char *line);
bool serial_log_toggle_quiet(void);
typedef enum { SERIAL_DUMP_WAIT, SERIAL_DUMP_SENT, SERIAL_DUMP_FAILED } serial_dump_result_t;
serial_dump_result_t serial_log_dump_chunk(uint16_t offset, bool command);
/* Consume from main only, within the sampled pending count. */
enum { SERIAL_RX_STOP_END = 1, SERIAL_RX_CANCEL_END };
unsigned serial_rx_pending(void);
uint8_t serial_rx_read(void);
bool serial_rx_take_stop(void);
void serial_rx_retire_stop_fence(void);
bool serial_rx_start_blocked(void);
bool serial_rx_before_flash(void);
void serial_rx_after_flash(bool was_enabled);
void USART1_IRQHandler(void);

#endif
