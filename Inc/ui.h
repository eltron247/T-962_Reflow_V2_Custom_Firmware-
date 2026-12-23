#ifndef UI_H
#define UI_H

#include <stdbool.h>
#include <stdint.h>
#include "settings.h"

void ui_init(bool factory_reset, settings_save_result_t reset_result);
void ui_task(uint32_t now_ms);
void ui_run_finished(bool bake);

#endif /* UI_H */
