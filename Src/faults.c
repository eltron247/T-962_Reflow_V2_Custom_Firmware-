#include "faults.h"

uint32_t faults_display_bits(const supervisor_cycle_t *cycle, stop_cause_t cause)
{
    return (cycle->valid[0] ? 0U : FAULT_LEFT_SENSOR) |
           (cycle->valid[1] ? 0U : FAULT_RIGHT_SENSOR) |
           (cycle->cj_valid && !cycle->cj_hot ? 0U : FAULT_CJ_SENSOR) |
           (cause == STOP_OVERTEMP ? FAULT_OVERTEMP : 0U) |
           (cause == STOP_NO_RISE ? FAULT_NO_TEMP_RISE : 0U);
}
