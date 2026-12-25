/* A simulated oven on the pins and the ADC, so that the whole application drives it: each side has its own
 * chamber and probe, both behind one element. Time is the simulated tick. Only interfaces that the on/off
 * firmware also had are used here, so that the overshoot test can be run against it. */
#ifndef PLANT_H
#define PLANT_H
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include "app.h"
#include "control.h"
#include "main.h"
#include "profiles.h"
#include "supervisor.h"
#include "temps.h"
#include "test.h"

typedef struct { float te, ts, rate, loss, fan_loss, kw, tw, convected; } oven_t;
#include "heat_ovens.h"
#define OVEN_COUNT (sizeof OVENS / sizeof OVENS[0])

#define AMBIENT_C 22.6f /* Also the cold junction. */
#define CJ_CODE 1992    /* Replaced at reset by the code that reads AMBIENT_C. */
#define CODE_C 0.146172f
#define ELEMENT_START 0.27f

static bool plausible(const oven_t *oven) { return oven->te >= 20.0f && oven->ts >= 1.0f && oven->ts <= 16.1f; }

/* An oven whose sides differ in more than heat: the right probe also sees the elements. */
typedef struct { float te, convected, loss, rate, lag[2], air, element, fan_loss, fan_cut[2], fan_speed, fan_tau,
                 flat, wall, error[2]; } view_t;

typedef struct
{
    const view_t *view; /* Instead of oven. */
    float walls, fan_state;
    const oven_t *oven;
    float ratio;    /* The right side's heat over the left's. */
    float mains;    /* Share of full heating power. */
    float element, chamber[2], probe[2];
    unsigned noise;
    float hottest;  /* The hotter side's chamber so far. */
    int code[2];    /* -1: follow the probe. Anything else is what the input is stuck at. */
    float gain[2];  /* The share of the probe's rise that the input reads: 1 is healthy. */
    float error[2]; /* What the input reads over the probe's rise, C, cold oven or hot: what an offset takes out. */
} plant_t;

static uint16_t plant_cj_code(void)
{
    uint16_t code = 1500;
    while (temps_cold_junction_mv_to_temp_c_x10((uint32_t)code * 3300U / 4095U) != 226 && code < 2500)
        ++code;
    CHECK(code < 2500);
    return code;
}

static uint16_t plant_code(plant_t *p, int side)
{
    if (p->code[side] >= 0)
        return (uint16_t)p->code[side];
    p->noise = p->noise * 1103515245U + 12345U;
    float noise = (((p->noise >> 16) & 0x7fffU) / 32768.0f - 0.5f) * 0.2f;
    float rise = p->probe[side] - AMBIENT_C;
    if (p->view && side == 0)
        rise = rise > p->view->flat ? rise - p->view->flat : 0.0f;
    float code = roundf((rise * p->gain[side] + p->error[side] + noise) / CODE_C);
    return code < 0.0f ? 0U : code > 4094.0f ? 4094U : (uint16_t)code;
}

static void plant_sample(plant_t *p)
{
    host_adc[0] = plant_code(p, 0);
    host_adc[2] = plant_code(p, 1);
}

static void plant_reset(plant_t *p, const oven_t *oven, float ratio, float mains)
{
    *p = (plant_t){.oven = oven, .ratio = ratio, .mains = mains, .element = ELEMENT_START,
                   .chamber = {AMBIENT_C, AMBIENT_C}, .probe = {AMBIENT_C, AMBIENT_C}, .noise = 1,
                   .hottest = AMBIENT_C, .code = {-1, -1}, .gain = {1.0f, 1.0f}};
    host_adc[6] = plant_cj_code();
    plant_sample(p);
}

/* The oven for 250 ms with these outputs. */
static void view_advance(plant_t *p, bool heat_on, bool fan_on)
{
    const view_t *o = p->view;
    const float cold = ELEMENT_START * ELEMENT_START * ELEMENT_START * ELEMENT_START;
    const float full = (1.0f - cold) * (1.0f - o->convected) + o->convected * (1.0f - ELEMENT_START);
    const float dt = 0.0625f;

    for (int step = 0; step < 4; ++step) {
        float x = p->element;
        float output = ((x * x * x * x - cold) * (1.0f - o->convected) + o->convected * (x - ELEMENT_START)) / full;
        p->element += dt * ((heat_on ? p->mains : 0.0f) - output) / o->te;
        if (p->element < ELEMENT_START)
            p->element = ELEMENT_START;
        p->fan_state += dt * ((fan_on ? 1.0f : 0.0f) - p->fan_state) / o->fan_tau;
        float air = p->chamber[0] - AMBIENT_C;
        air += dt * (o->rate * output - (o->loss + p->fan_state * o->fan_loss) * air - o->wall * (air - p->walls));
        p->walls += dt * (air - p->walls) / 150.0f;
        p->chamber[0] = AMBIENT_C + air;
        float seen[2] = {air, o->air * air + o->element * output};
        for (int side = 0; side < 2; ++side) {
            float probe = p->probe[side] - AMBIENT_C;
            probe += dt * (seen[side] * (1.0f - p->fan_state * o->fan_cut[side]) - probe) *
                     (1.0f + p->fan_state * o->fan_speed) / o->lag[side];
            p->probe[side] = AMBIENT_C + probe;
            if (p->probe[side] > p->hottest)
                p->hottest = p->probe[side];
        }
    }
}

static void plant_advance(plant_t *p, bool heat_on, bool fan_on)
{
    if (p->view) {
        view_advance(p, heat_on, fan_on);
        return;
    }
    const oven_t *o = p->oven;
    const float cold = ELEMENT_START * ELEMENT_START * ELEMENT_START * ELEMENT_START;
    const float full = (1.0f - cold) * (1.0f - o->convected) + o->convected * (1.0f - ELEMENT_START);
    const float share[2] = {2.0f / (1.0f + p->ratio), 2.0f * p->ratio / (1.0f + p->ratio)};
    const float lag[2] = {o->ts * 1.2f, o->ts * 0.85f};
    const float dt = 0.0625f;

    for (int step = 0; step < 4; ++step) {
        float x = p->element;
        float output = ((x * x * x * x - cold) * (1.0f - o->convected) + o->convected * (x - ELEMENT_START)) / full;
        p->element += dt * ((heat_on ? p->mains : 0.0f) - output) / o->te;
        if (p->element < ELEMENT_START)
            p->element = ELEMENT_START;
        float before[2] = {p->chamber[0], p->chamber[1]};
        for (int side = 0; side < 2; ++side) {
            p->chamber[side] += dt * (o->rate * share[side] * output -
                                      (o->loss + (fan_on ? o->fan_loss : 0.0f)) * (before[side] - AMBIENT_C) -
                                      o->kw * (before[side] - before[!side]));
            p->probe[side] += dt * (p->chamber[side] - p->probe[side]) / lag[side];
            if (p->chamber[side] > p->hottest)
                p->hottest = p->chamber[side];
        }
    }
}

static bool heat_pin(void) { return (GPIOC->ODR & HEAT_CTRL_Pin) != 0U; }
static bool fan_pin(void) { return (GPIOC->ODR & FAN_CTRL_Pin) != 0U; }

/* One control cycle: the application reads the probes and sets the outputs, then the oven runs on them. */
static void plant_cycle(plant_t *p)
{
    plant_sample(p);
    host_tick += 250U;
    app_task(host_tick);
    CHECK(!heat_pin() || !fan_pin());
    plant_advance(p, heat_pin(), fan_pin());
}

static float shown_average(void) { return app_get_status()->temps.oven_avg_c_x10 * 0.1f; }

static void start_hold_at(int target_c)
{
    app_adjust_hold_target_c_x10((int16_t)(target_c * 10 - control_hold_target()));
    app_toggle_heat_force(host_tick);
}
#endif
