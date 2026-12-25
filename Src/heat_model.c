#include "heat_model.h"

/* Fixed in the code. Fitted to the first heated run (2026-12-23); see docs/CONTROL_STRATEGY.md. */
#define FAN_LOSS_PER_S 0.008f
#define ELEMENT_COLD 0.27f        /* 25 C over about 1100 K. */
#define ELEMENT_COLD_4 (ELEMENT_COLD * ELEMENT_COLD * ELEMENT_COLD * ELEMENT_COLD)

#define CYCLE_S 0.25f
#define CYCLE_FILTER 0.125f       /* sensors.c moves 1/8 of the way each cycle. */
#define PLAN_S 2.0f
#define PLAN_FILTER 0.6564f       /* The same filter over eight cycles: 1 - (7/8)^8. */

/* Steady-state Kalman gains for one 250 ms cycle. Fitting them to each oven gained nothing, and a wrong set
 * weakens the stops, so they are not settings. */
#define GAIN_ELEMENT 0.005451f
#define GAIN_CHAMBER 0.366865f
#define GAIN_PROBE 0.132782f
#define GAIN_READING 0.097816f
#define GAIN_DRIFT 0.012664f

/* At a steady temperature the power needed only falls, as the walls warm. A loss that keeps growing while
 * the readings stay put means the readings are wrong. */
#define LOST_BAND_C 5.0f
#define LOST_DRIFT 0.35f          /* C/s of new loss inside the band. Tighten once the real loss is measured. */
#define KEPT_DRIFT_S 300.0f       /* An ended run's drift fades with this time constant. */
#define MOVE_STEPS 4U             /* The power being chosen lasts 8 s, then the steady power takes over. */
#define BEND_FIRST_STEPS 2U       /* Ahead of a bend two powers are chosen: this one for 4 s, */
#define BEND_SECOND_STEPS 6U      /* the next until 12 s. */
#define PLAN_SKIP 2U              /* Nothing decided now shows in the reading sooner. */
#define PROBE_POWER 0.15f
#define CAP_OFF_STEP 1U           /* The coast check: the power for 2 s, then the heater off. */
#define COAST_STEPS 150U          /* Its end if the reading has not stopped rising: 300 s of the model. */
#define LOSS_DRIFT_RISE_C 30.0f   /* Below this rise over the room a drift says nothing about a loss. */
#define MIN_SLOTS 4               /* Cycles: one second. */

/* Derived from the constants when they load, not every cycle. The element's output as a share of full output
 * is radiated * x^4 + convected * x - offset, which is 0 cold and 1 at full-power temperature. */
static struct
{
    float per_element_tau, per_probe_tau;
    float heat_rate, per_heat_rate;
    float loss;
    float radiated, convected, offset;
} g_model;
static heat_state_t g_state;
static float g_power, g_next, g_credit; /* g_next: the second power of the last plan; else g_power again. */
/* The lost rule's band: the reading it is centred on, and the highest drift inside it. Between runs, drift is the
 * last run's, fading. One object, so that it costs one address. */
static struct { float c, drift; } g_band;
static bool g_lost, g_running;
static int8_t g_held;
static bool g_on;

static float limit(float value, float low, float high)
{
    /* Written so that a value that is not a number becomes the low limit. */
    return !(value > low) ? low : value > high ? high : value;
}

void heat_model_configure(const heat_constants_t *constants)
{
    const float cv = constants->convected;
    const float per_full = 1.0f / ((1.0f - ELEMENT_COLD_4) * (1.0f - cv) + cv * (1.0f - ELEMENT_COLD));

    g_model.per_element_tau = 1.0f / constants->element_tau_s;
    g_model.per_probe_tau = 1.0f / constants->probe_tau_s;
    g_model.heat_rate = constants->heat_rate_c_s;
    g_model.per_heat_rate = 1.0f / constants->heat_rate_c_s;
    g_model.loss = constants->loss_per_s;
    g_model.radiated = (1.0f - cv) * per_full;
    g_model.convected = cv * per_full;
    g_model.offset = (ELEMENT_COLD_4 * (1.0f - cv) + cv * ELEMENT_COLD) * per_full;
}

static float element_output(float element)
{
    float square = element * element;

    return square * square * g_model.radiated + g_model.convected * element - g_model.offset;
}

static void advance(heat_state_t *s, float power, float loss_c_s, float loss_per_s, float dt, float filter)
{
    float output = element_output(s->element);
    float chamber = s->chamber;

    s->element += dt * g_model.per_element_tau * (power - output);
    if (s->element < ELEMENT_COLD)
        s->element = ELEMENT_COLD;
    s->chamber += dt * (g_model.heat_rate * output - loss_per_s * chamber + loss_c_s);
    s->probe += dt * g_model.per_probe_tau * (chamber - s->probe);
    s->reading += filter * (s->probe - s->reading);
}

void heat_model_reset(float reading_c)
{
    g_state = (heat_state_t){ELEMENT_COLD, reading_c, reading_c, reading_c, 0.0f};
    g_power = g_next = 0.0f;
    g_band.c = reading_c;
    g_band.drift = 0.0f;
    g_lost = g_running = false;
}

void heat_model_run(bool running)
{
    if (running != g_running)
    {
        /* Drift acts only in a run: idle, it pulls the model away from the probes until the element estimate reads
         * hot. It is set aside, and the next run starts from what is left of it: learning it again on a warm oven
         * looks like heat going missing. It is also where the new run's lost rule starts counting from. */
        if (running)
        {
            g_state.drift = g_band.drift;
            g_band.c = g_state.reading;
            g_power = g_next = 0.0f;
            g_lost = false;
        }
        else
        {
            g_band.drift = g_state.drift;
            g_state.drift = 0.0f;
        }
    }
    g_running = running;
}

void heat_model_observe(bool heat_on, bool fan_on, float ambient_c, bool readable, float reading_c)
{
    float loss = fan_on ? g_model.loss + FAN_LOSS_PER_S : g_model.loss;

    advance(&g_state, heat_on ? 1.0f : 0.0f, loss * ambient_c + g_state.drift, loss, CYCLE_S, CYCLE_FILTER);
    if (!readable)
        return;

    float error = reading_c - g_state.reading;
    g_state.element = limit(g_state.element + GAIN_ELEMENT * error, ELEMENT_COLD, 1.02f);
    g_state.chamber += GAIN_CHAMBER * error;
    g_state.probe += GAIN_PROBE * error;
    g_state.reading += GAIN_READING * error;
    /* With the fan on, what the readings say is not learned as drift or judged: one fan loss cannot follow a real
     * fan, whose cooling changes as the walls give up their heat, and drift learned against it unwinds as a lost
     * model. */
    if (!g_running || fan_on)
    {
        if (!g_running)
            g_band.drift *= 1.0f - CYCLE_S / KEPT_DRIFT_S;
        return;
    }
    /* A drift beyond the heat rate would mean that full power could not hold the oven at all. */
    g_state.drift = limit(g_state.drift + GAIN_DRIFT * error, -g_model.heat_rate, g_model.heat_rate);

    float moved = reading_c - g_band.c;
    if (moved > LOST_BAND_C || moved < -LOST_BAND_C)
    {
        g_band.c = reading_c;
        g_band.drift = g_state.drift;
    }
    else if (g_state.drift > g_band.drift)
        g_band.drift = g_state.drift;
    else if (g_band.drift - g_state.drift > LOST_DRIFT)
        g_lost = true;
}

/* The highest reading the model expects if this power lasts 2 s and the heater then stays off. */
static float coast_top(float power, float given, float loss)
{
    heat_state_t s = g_state;
    float top = s.reading;

    for (unsigned i = 0U; i < COAST_STEPS; ++i)
    {
        float chamber = s.chamber;

        advance(&s, i < CAP_OFF_STEP ? power : 0.0f, given, loss, PLAN_S, PLAN_FILTER);
        if (s.reading > top)
            top = s.reading;
        /* The elements are cooling: once the chamber has stopped rising and lies under the probe, and the probe
         * under the reading, nothing raises the reading again. */
        else if (i >= CAP_OFF_STEP && s.chamber <= chamber && s.chamber <= s.probe && s.probe <= s.reading)
            break;
    }
    return top;
}

/* The two powers that bring the reading closest to the targets, by one least-squares step from the last two, each
 * held within 0 to 1. Only the first is applied; the second is where the next plan starts from. */
static void plan_bend(const int16_t target_c_x10[HEAT_PLAN_POINTS], float given, float loss, float steady)
{
    float base = g_power > 0.5f ? g_power - PROBE_POWER : g_power;
    float next = g_next > 0.5f ? g_next - PROBE_POWER : g_next;
    heat_state_t low = g_state, first = g_state, second = g_state;
    /* Sums of the products of the two slopes (a, b, c) and of each slope with the error (d, e). */
    float a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f, e = 0.0f;

    for (unsigned i = 0U; i < HEAT_PLAN_POINTS; ++i)
    {
        float now = i < BEND_FIRST_STEPS ? base : i < BEND_SECOND_STEPS ? next : steady;

        advance(&low, now, given, loss, PLAN_S, PLAN_FILTER);
        advance(&first, i < BEND_FIRST_STEPS ? now + PROBE_POWER : now, given, loss, PLAN_S, PLAN_FILTER);
        advance(&second, i >= BEND_FIRST_STEPS && i < BEND_SECOND_STEPS ? now + PROBE_POWER : now, given, loss,
                PLAN_S, PLAN_FILTER);
        if (i < PLAN_SKIP)
            continue;
        float error = low.reading - target_c_x10[i] * 0.1f;
        float slope = first.reading - low.reading, later = second.reading - low.reading;
        a += slope * slope;
        b += slope * later;
        c += later * later;
        d += slope * error;
        e += later * error;
    }
    if (!(a > 1e-6f && c > 1e-6f))
    {
        g_power = g_next = 0.0f;
        return;
    }
    /* In units of PROBE_POWER from base and next. Slopes too alike to tell apart move both together. */
    float det = a * c - b * b;
    float x = -(d + e) / (a + 2.0f * b + c), y = x;

    if (det > 1e-4f * a * c)
    {
        x = (b * e - c * d) / det;
        y = (b * d - a * e) / det;
    }
    /* With a bound in the way the best is on an edge: try each power held at its bound with the other solved for,
     * and keep the better. */
    float power[2] = {limit(base + PROBE_POWER * x, 0.0f, 1.0f), 0.0f};
    float after[2] = {0.0f, limit(next + PROBE_POWER * y, 0.0f, 1.0f)};
    float cost[2];

    x = (power[0] - base) / PROBE_POWER;
    after[0] = limit(next - PROBE_POWER * (e + b * x) / c, 0.0f, 1.0f);
    y = (after[1] - next) / PROBE_POWER;
    power[1] = limit(base - PROBE_POWER * (d + b * y) / a, 0.0f, 1.0f);
    for (unsigned i = 0U; i < 2U; ++i)
    {
        x = (power[i] - base) / PROBE_POWER;
        y = (after[i] - next) / PROBE_POWER;
        cost[i] = x * (a * x + 2.0f * (b * y + d)) + y * (c * y + 2.0f * e);
    }
    unsigned best = cost[1] < cost[0];
    g_power = power[best];
    g_next = after[best];
}

float heat_model_plan(float ambient_c, const int16_t target_c_x10[HEAT_PLAN_POINTS], int16_t cap_c_x10, bool bend)
{
    float last = target_c_x10[HEAT_PLAN_POINTS - 1U] * 0.1f;
    float rise = (last - target_c_x10[HEAT_PLAN_POINTS - 6U] * 0.1f) * 0.1f;
    float loss = g_model.loss, drift = g_state.drift;
    /* Climbing to a peak, heat that goes missing is taken to grow with the rise over the room, as a loss does. */
    if (cap_c_x10 != 0 && drift < 0.0f && g_state.chamber - ambient_c > LOSS_DRIFT_RISE_C)
    {
        loss -= drift / (g_state.chamber - ambient_c);
        drift = 0.0f;
    }
    float given = loss * ambient_c + drift;
    /* The power assumed after the move leaves the missing heat out: the move itself then supplies it, early. */
    float steady = limit((g_model.loss * last - given + (rise > 0.0f ? rise : 0.0f)) * g_model.per_heat_rate,
                         0.0f, 1.0f);
    if (bend)
    {
        plan_bend(target_c_x10, given, loss, steady);
        return g_power;
    }
    /* Two rollouts around the last answer give the error and its slope, then one least-squares step. */
    float base = g_power > 0.5f ? g_power - PROBE_POWER : g_power;
    heat_state_t low = g_state, high = g_state;
    float slope_error = 0.0f, slope_slope = 0.0f;

    for (unsigned i = 0U; i < HEAT_PLAN_POINTS; ++i)
    {
        advance(&low, i < MOVE_STEPS ? base : steady, given, loss, PLAN_S, PLAN_FILTER);
        advance(&high, i < MOVE_STEPS ? base + PROBE_POWER : steady, given, loss, PLAN_S, PLAN_FILTER);
        if (i < PLAN_SKIP)
            continue;
        float error = low.reading - target_c_x10[i] * 0.1f;
        float slope = high.reading - low.reading;
        slope_error += slope * error;
        slope_slope += slope * slope;
    }
    g_power = slope_slope > 1e-6f ? limit(base - PROBE_POWER * slope_error / slope_slope, 0.0f, 1.0f) : 0.0f;
    if (cap_c_x10 != 0)
    {
        float cap = cap_c_x10 * 0.1f, top = coast_top(g_power, given, loss);

        if (top > cap)
        {
            float off = coast_top(0.0f, given, loss);

            g_power = off < cap ? g_power * (cap - off) / (top - off) : 0.0f;
        }
    }
    g_next = g_power;
    return g_power;
}

bool heat_model_lost(void) { return g_lost; }
void heat_model_forget_drift(void) { g_band.drift = 0.0f; }
const heat_state_t *heat_model_state(void) { return &g_state; }
float heat_model_element_rise(void) { return g_model.heat_rate * element_output(g_state.element); }

void heat_modulate_reset(void)
{
    g_credit = 0.0f;
    g_held = MIN_SLOTS;
    g_on = false;
}

bool heat_modulate(float power)
{
    bool on;

    if (!(power > 0.01f) || power >= 0.99f)
    {
        /* Full and off wait out the minimum period too, or a new plan could cut a period short. */
        on = g_held < MIN_SLOTS ? g_on : power >= 0.99f;
        g_credit = 0.0f;
    }
    else
    {
        g_credit += power;
        on = g_held < MIN_SLOTS ? g_on : g_on ? g_credit > 0.0f : g_credit >= MIN_SLOTS * (1.0f - power);
        if (on)
            g_credit -= 1.0f;
        g_credit = limit(g_credit, -2.0f * MIN_SLOTS, 2.0f * MIN_SLOTS);
    }
    if (on != g_on)
        g_held = 0;
    if (g_held < MIN_SLOTS)
        ++g_held;
    g_on = on;
    return on;
}
