#ifndef SERIAL_LOG_H
#define SERIAL_LOG_H

#include "supervisor.h"

void serial_log_init(uint32_t now);
void serial_log_stop(stop_cause_t cause, stop_side_t side, bool acknowledged);
void serial_log_profile_start(uint32_t now, const char *name);
void serial_log_mode_update(uint32_t now);
void serial_log_task(uint32_t now, bool eeprom_time);
void USART1_IRQHandler(void);

#endif
