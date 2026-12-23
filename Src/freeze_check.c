#ifdef FREEZE_CHECK
#include "freeze_check.h"
#include "main.h"

static bool timing_heat;
static uint32_t heat_started_ms;

void freeze_check_heat_off(void)
{
    timing_heat = false;
}

void freeze_check_step(bool manual_heat)
{
    if (!manual_heat) {
        timing_heat = false;
        return;
    }

    uint32_t now_ms = HAL_GetTick();
    if (!timing_heat) {
        heat_started_ms = now_ms;
        timing_heat = true;
    } else if (now_ms - heat_started_ms >= 5000U) {
        /* Interrupts can still run. The main loop never reaches the watchdog feed. */
        for (;;)
            __WFI();
    }
}
#endif
