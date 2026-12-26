#ifndef CONTROL_H
#define CONTROL_H

#include "profiles.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint8_t enabled;
    int16_t target_c_x10;
    int16_t deadband_c_x10;
    int16_t cool_margin_c_x10;
    int16_t control_temp_c_x10;
    uint8_t heat_request;      /* This cycle's on/off answer. The only heat modulation. */
    uint8_t fan_request;
    uint8_t heat_duty_percent; /* The planned power, for display and logs. */
    uint8_t model_lost;        /* The readings no longer fit the heat applied. */
} control_status_t;

void control_init(void);
void control_start_hold(int16_t target_override_c_x10);
/* A tuning run: heat and fan follow the sequence in tune.c instead of the hold rules. */
void control_start_tune(void);
/* The elements give most of what this rise needs, so a profile's clock may start. */
bool control_preheated(float rise_c_s);
/* The hold's setpoint as the controller and the stops take it: sensor temperature. */
int16_t control_hold_target(void);
/* The same as shown: the number the user asked for, or the highest the sensors' limit allows when it is over it. */
int16_t control_hold_shown_c_x10(void);
bool control_hold_limited(void);
void control_set_enabled(uint8_t enabled);
void control_update(int16_t left_c_x10,
                    int16_t right_c_x10,
                    int16_t cj_c_x10,
                    uint32_t fault_bits,
                    uint8_t fault_critical,
                    const profile_status_t *profile);
/* What the heater and fan really do from now until the next control_update. */
void control_outputs_applied(bool heat_on, bool fan_on);
const control_status_t *control_get_status(void);

#endif /* CONTROL_H */
