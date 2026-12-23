#include "faults.h"

uint32_t faults_display_bits(const supervisor_cycle_t *cycle, stop_cause_t cause)
{
    return (cycle->valid[0] ? 0U : FAULT_LEFT_SENSOR) |
           (cycle->valid[1] ? 0U : FAULT_RIGHT_SENSOR) |
           (cycle->cj_valid && !cycle->cj_hot ? 0U : FAULT_CJ_SENSOR) |
           (cause == STOP_OVERTEMP ? FAULT_OVERTEMP : 0U) |
           (cause == STOP_NO_RISE ? FAULT_NO_TEMP_RISE : 0U);
}

const char *stop_cause_name(stop_cause_t cause)
{
    static const char *const causes[] = {
        [STOP_NONE] = "none", [STOP_OVERTEMP] = "OVERTEMP", [STOP_ABOVE_TARGET] = "ABOVE_TARGET",
        [STOP_NO_RISE] = "NO_RISE", [STOP_STUCK] = "STUCK", [STOP_DISAGREE] = "DISAGREE",
        [STOP_PROBE] = "PROBE", [STOP_CJ] = "CJ", [STOP_TIME] = "TIME",
        [STOP_WATCHDOG] = "WATCHDOG", [STOP_NMI] = "NMI", [STOP_HARDFAULT] = "HARDFAULT",
        [STOP_MEMMANAGE] = "MEMMANAGE", [STOP_BUSFAULT] = "BUSFAULT",
        [STOP_USAGEFAULT] = "USAGEFAULT", [STOP_ERROR] = "ERROR",
        [STOP_CANNOT_FOLLOW] = "CANNOT_FOLLOW",
    };
    return causes[cause];
}

const char *stop_side_name(stop_side_t side)
{
    static const char *const sides[] = {
        [SIDE_BOTH] = "BOTH", [SIDE_LEFT] = "LEFT", [SIDE_RIGHT] = "RIGHT", [SIDE_CJ] = "CJ",
    };
    return sides[side];
}
