#ifndef HEAT_MODEL_H
#define HEAT_MODEL_H

#include <stdbool.h>
#include <stdint.h>

/* A thermal model of the oven, corrected by the probes, and a planner that uses it to choose heater power.
 * See docs/CONTROL_STRATEGY.md for the equations, where the numbers come from and what they leave open. */

#define HEAT_PLAN_STEP_MS 2000U
#define HEAT_PLAN_POINTS 20U /* The plan looks 40 s ahead. */
#define HEAT_CONSTANTS 5U    /* The members of heat_constants_t. */

/* The five numbers that describe one oven. They are stored in the settings and can be replaced over serial. */
typedef struct
{
    float element_tau_s;
    float probe_tau_s;
    float heat_rate_c_s; /* Chamber rise at full element output, before losses. */
    float loss_per_s;
    float convected;     /* Share of full output not radiated. */
} heat_constants_t;

typedef struct
{
    float element; /* Element temperature as a fraction of its full-power absolute temperature. */
    float chamber; /* C, where the elements heat it */
    float probe;   /* C, the thermocouple itself */
    float reading; /* C, after the firmware's own ADC filter */
    float drift;   /* C/s the model cannot explain: board load, mains voltage, an unmodelled loss */
} heat_state_t;

/* Derives what the other functions use. Call before them and again whenever the constants change. */
void heat_model_configure(const heat_constants_t *constants);
void heat_model_reset(float reading_c);
/* True while a run may still heat. Idle and cooling, the model keeps following the oven, so a warm start
 * begins from the right state, but learns no drift and applies none. The last run's drift is kept aside, fading,
 * and the next run starts from it. */
void heat_model_run(bool running);
/* Advance one control cycle with what the outputs really did since the last one. */
void heat_model_observe(bool heat_on, bool fan_on, float ambient_c, bool readable, float reading_c);
/* target_c_x10[i] is the wanted reading (i + 1) * HEAT_PLAN_STEP_MS from now. cap_c_x10, when not 0, is the
 * highest reading the oven may coast to once the heater is off. bend chooses two powers one after the other instead
 * of one, for a curve about to rise less steeply; cap_c_x10 must then be 0. Returns the power for now, 0 to 1. */
float heat_model_plan(float ambient_c, const int16_t target_c_x10[HEAT_PLAN_POINTS], int16_t cap_c_x10, bool bend);
/* Drops the drift kept from the last run: what a run that ended in a stop learned is not trusted. Only between
 * runs, after heat_model_run(false). */
void heat_model_forget_drift(void);
/* The readings have disagreed with the heat applied for longer than any real oven explains. */
bool heat_model_lost(void);
const heat_state_t *heat_model_state(void);
/* The chamber rise the elements are giving now, before losses, C/s. */
float heat_model_element_rise(void);

/* Turns power into whole on and off periods of at least one second, carrying the remainder forward. */
bool heat_modulate(float power);
void heat_modulate_reset(void);

#endif
