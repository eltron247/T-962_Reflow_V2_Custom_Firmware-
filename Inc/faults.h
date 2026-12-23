#ifndef FAULTS_H
#define FAULTS_H

#include <stdint.h>
#include "supervisor.h"

typedef enum
{
    FAULT_NONE            = 0u,
    FAULT_LEFT_SENSOR     = 1u << 0,
    FAULT_RIGHT_SENSOR    = 1u << 1,
    FAULT_CJ_SENSOR       = 1u << 2,
    FAULT_OVERTEMP        = 1u << 3,
    FAULT_NO_TEMP_RISE    = 1u << 4,
    FAULT_STORAGE_INVALID = 1u << 5,
} fault_bits_t;

uint32_t faults_display_bits(const supervisor_cycle_t *cycle, stop_cause_t cause);
const char *stop_cause_name(stop_cause_t cause);
const char *stop_side_name(stop_side_t side);

#endif /* FAULTS_H */
