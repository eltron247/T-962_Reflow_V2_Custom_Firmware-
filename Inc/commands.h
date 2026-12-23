#ifndef COMMANDS_H
#define COMMANDS_H

#include <stdbool.h>
#include <stdint.h>

void commands_init(void);
void commands_apply_stop(void);
void commands_task(bool eeprom_time, uint32_t flash_deadline);
bool commands_eeprom_active(void);
/* For a heat-starting command, require a line end before the current line. */
bool commands_heat_start_allowed(void);

#endif
