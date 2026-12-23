#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    STOP_NONE, STOP_OVERTEMP, STOP_ABOVE_TARGET, STOP_NO_RISE,
    STOP_STUCK, STOP_DISAGREE, STOP_PROBE, STOP_CJ, STOP_TIME,
    STOP_WATCHDOG, STOP_NMI, STOP_HARDFAULT, STOP_MEMMANAGE,
    STOP_BUSFAULT, STOP_USAGEFAULT, STOP_ERROR, STOP_CANNOT_FOLLOW
} stop_cause_t;

typedef enum { SIDE_BOTH, SIDE_LEFT, SIDE_RIGHT, SIDE_CJ } stop_side_t;

typedef struct {
    stop_cause_t cause;
    stop_side_t side;
    bool ready;
} supervisor_stop_t;

typedef struct {
    int16_t calibrated[2], uncalibrated[2], peak[2];
    bool valid[2], cj_valid, cj_hot;
    bool heating, cannot_follow, heat_request, fan_request, control_complete;
    int16_t target;
} supervisor_cycle_t;

bool supervisor_init(uint32_t now);
uint32_t supervisor_reset_flags(void);
void safety_factory_reset(void);
void supervisor_begin_run(uint32_t now, int16_t target, uint32_t bake_ms);
void supervisor_begin_profile(uint32_t now, int16_t target, uint32_t length_ms,
                              int16_t peak_target);
void supervisor_set_profile_paused(uint32_t now, bool paused);
void supervisor_end_run(void);
bool supervisor_step(uint32_t now, const supervisor_cycle_t *cycle);
typedef enum { FLASH_RESERVED, FLASH_LATE, FLASH_REFUSED } flash_reservation_t;
flash_reservation_t supervisor_flash_status(uint32_t now, uint32_t worst_case_ms);
bool supervisor_reserve_flash_time(uint32_t now, uint32_t worst_case_ms);
const supervisor_stop_t *supervisor_stop(void);
bool supervisor_acknowledge(void);
void safety_early_heat_off(void);
void safety_crash(stop_cause_t reason);

#endif
