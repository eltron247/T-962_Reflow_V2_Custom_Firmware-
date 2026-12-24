#ifndef UI_H
#define UI_H

#include <stdbool.h>
#include <stdint.h>
#include "settings.h"

void ui_init(bool factory_reset, settings_save_result_t reset_result);
void ui_task(uint32_t now_ms);
void ui_run_finished(bool bake); /* A profile's or a timed bake's end. */
void ui_tune_finished(void);     /* The tuning sequence's end. */
bool ui_editing(void);
void ui_serial_profile_changed(uint8_t id, bool selection, bool selected_changed);
void ui_serial_settings_changed(void);
void ui_serial_run_changed(bool reflow, bool started);

#endif /* UI_H */
