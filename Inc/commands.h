#ifndef COMMANDS_H
#define COMMANDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void commands_init(void);
void commands_apply_stop(void);
void commands_task(bool eeprom_time, uint32_t flash_deadline);
bool commands_eeprom_active(void);
/* For a heat-starting command, require a line end before the current line. */
bool commands_heat_start_allowed(void);

/* The version and commit that serial `about` replies with, for the START and ABOUT screens. */
extern const char commands_version[];
extern const char commands_commit[];

/* "<prefix> model element <s> ... convected <share>" from five constants in millionths, then the suffix. */
void commands_format_model(char *out, size_t size, const char *prefix, const uint32_t *model, const char *suffix);

#endif
