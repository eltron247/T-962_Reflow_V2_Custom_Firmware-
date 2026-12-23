#ifndef FREEZE_CHECK_H
#define FREEZE_CHECK_H

#ifdef FREEZE_CHECK
#include <stdbool.h>

void freeze_check_heat_off(void);
void freeze_check_step(bool manual_heat);
#endif

#endif
