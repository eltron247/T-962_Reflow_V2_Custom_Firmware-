#include "tune.h"
#include "commands.h"
#include "settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- The sequence. Times are in 250 ms control cycles. ---- */

#define REST_CYCLES 12U
#define PULSE_RISE_C_X10 20      /* The first pulse ends when the right side has moved this far, */
#define PULSE_CYCLES 80U         /* or after this long, */
#define PAUSE_CYCLES 100U        /* and its heat is then followed with the heater off. */
#define BURST1_C_X10 800         /* Average. */
#define BURST2_C_X10 1200
#define CUT_HOT_C_X10 1200       /* No heat while either side is this hot, */
#define CUT_GAP_C_X10 400        /* or the sides are this far apart. */
#define COAST_FALL_C_X10 20      /* A coast ends this far under its peak, */
#define COAST_CYCLES 280U        /* or after this long. */
#define SLOW_PERIOD_CYCLES 40U   /* The steady stage: 3 s in every 10 */
#define SLOW_ON_CYCLES 12U
#define SLOW_CYCLES 600U         /* for 150 s. */
#define FAN_END_C_X10 700
#define FAN_CYCLES 800U
#define ROW_CYCLES 4U            /* One record row a second. */
#define TUNE_ROWS 600U
/* A side that stays within STILL of one value while the other side moves by MOVED is not following the oven, at rest
 * or later. No stop is sure to see one such probe here, because heat is cut before the sides are far apart. */
#define STUCK_STILL_C_X10 5
#define STUCK_MOVED_C_X10 150
/* The cold sample. */
#define COLD_CYCLES 240U        /* Its window: the first 60 s after switch-on. */
#define COLD_SETTLE_CYCLES 32U  /* Its first 8 s: the ADC and the filter are coming up, and only heat counts. */
#define COLD_MEASURED_CYCLES (COLD_CYCLES - COLD_SETTLE_CYCLES)
#define COLD_RISE_C_X10 5       /* A side's readings lie within this in the window. */
#define COLD_DRIFT_C_X10 10     /* After it, and until the first heat, they stay this near the window's mean. */
#define COLD_CJ_C_X10 10        /* The junction's readings lie within this in the window. */

typedef enum { OFF, REST, PULSE, PAUSE, BURST1, COAST1, SLOW, BURST2, COAST2, FAN, DONE } phase_t;

/* Each side above its own reading at rest, C x10, and the quarter-seconds of heat plus FAN_BIT. */
static struct
{
    int16_t side[2];
} g_row[TUNE_ROWS];
static uint8_t g_out[TUNE_ROWS];
#define FAN_BIT 8U

static struct
{
    phase_t phase;
    uint32_t cycle, since;
    uint16_t rows;
    uint8_t heated;
    bool cut; /* This on period of the steady stage was cut short. */
    bool stuck;
    int16_t peak, rest[2];
    int16_t still[2], other[2]; /* Where each side last moved from, and the other side then. */
    int32_t rest_sum[2];
} g_run;

static void fit_cancel(void);
static void fit_start(void);

static tune_outcome_t g_outcome;

/* The report lines of a finished fit that are still to be sent, in this order. */
enum { LINE_OLD = 1U << 0, LINE_NEW = 1U << 1, LINE_LEFT = 1U << 2, LINE_RIGHT = 1U << 3, LINE_ASSUMED = 1U << 4,
       LINE_COOLING = 1U << 5, LINE_VERDICT = 1U << 6 };
static uint8_t g_lines;

/* ---- The cold sample: the probe offsets, measured by themselves after a switch-on ---- */

/* In a cold oven the probes and the junction are all at one temperature, so what a side reads over the junction is
 * its own error. The junction is on the board, which warms in use: this holds only when the oven was off for long
 * before the switch-on. A board or chamber still warm that does not move enough cannot be told from a cold one.
 * The window's first readings are not measured: they come before the input has settled. */
static struct
{
    uint16_t cycles;
    bool heated;    /* The heater has come on since the window: what was sampled stands. */
    uint8_t why[2]; /* tune_offset_t; TUNE_OFFSET_NOW while the side still passes. */
    int16_t low[2], high[2], cj_low, cj_high;
    int32_t rise_sum[2], cj_sum;
} g_cold;

/* The first reason a side failed for stays. */
static void cold_fail(unsigned side, tune_offset_t why)
{
    if (g_cold.why[side] == TUNE_OFFSET_NOW)
        g_cold.why[side] = (uint8_t)why;
}

void tune_sample_reset(bool switched_on)
{
    memset(&g_cold, 0, sizeof g_cold);
    for (unsigned i = 0U; !switched_on && i < 2U; ++i)
        cold_fail(i, TUNE_OFFSET_NOT_A_SWITCH_ON);
}

void tune_sample(const tune_sample_t *now)
{
    if (g_cold.cycles >= COLD_CYCLES)
    {
        g_cold.heated = g_cold.heated || now->heat_on;
        for (unsigned i = 0U; !g_cold.heated && i < 2U; ++i)
            if (labs(now->rise_c_x10[i] * (int32_t)COLD_MEASURED_CYCLES - g_cold.rise_sum[i]) >
                COLD_DRIFT_C_X10 * (int32_t)COLD_MEASURED_CYCLES)
                cold_fail(i, TUNE_OFFSET_MOVED);
        return;
    }
    if (g_cold.cycles < COLD_SETTLE_CYCLES)
    {
        for (unsigned i = 0U; now->heat_on && i < 2U; ++i)
            cold_fail(i, TUNE_OFFSET_HEATED);
        ++g_cold.cycles;
        return;
    }
    bool first = g_cold.cycles == COLD_SETTLE_CYCLES;
    if (first || now->cj_c_x10 < g_cold.cj_low)
        g_cold.cj_low = now->cj_c_x10;
    if (first || now->cj_c_x10 > g_cold.cj_high)
        g_cold.cj_high = now->cj_c_x10;
    tune_offset_t both = !now->cj_valid || now->cj_hot                    ? TUNE_OFFSET_CJ_UNREADABLE
                         : now->cj_c_x10 > TUNE_BOARD_MAX_C_X10           ? TUNE_OFFSET_BOARD_HOT
                         : now->heat_on                                   ? TUNE_OFFSET_HEATED
                         : g_cold.cj_high - g_cold.cj_low > COLD_CJ_C_X10 ? TUNE_OFFSET_MOVED
                                                                          : TUNE_OFFSET_NOW;
    for (unsigned i = 0U; i < 2U; ++i)
    {
        int16_t rise = now->rise_c_x10[i];

        if (first || rise < g_cold.low[i])
            g_cold.low[i] = rise;
        if (first || rise > g_cold.high[i])
            g_cold.high[i] = rise;
        g_cold.rise_sum[i] += rise;
        cold_fail(i, both);
        /* A probe at the input's zero floor reads nothing that could be measured. */
        cold_fail(i, !now->valid[i]                                    ? TUNE_OFFSET_UNREADABLE
                     : now->code[i] == 0U                              ? TUNE_OFFSET_AT_FLOOR
                     : g_cold.high[i] - g_cold.low[i] > COLD_RISE_C_X10 ? TUNE_OFFSET_MOVED
                                                                        : TUNE_OFFSET_NOW);
    }
    g_cold.cj_sum += now->cj_c_x10;
    ++g_cold.cycles;
}

/* The window is not over and a side can still pass: a tune waits for it. */
static bool cold_waiting(void)
{
    return g_cold.cycles < COLD_CYCLES &&
           (g_cold.why[0] == TUNE_OFFSET_NOW || g_cold.why[1] == TUNE_OFFSET_NOW);
}

/* The offset that makes a passing side show the junction's temperature, as temps.c applies it:
 * cj - (cj + rise) * gain / 1000, from the window's means, C x10 rounded. */
static int32_t cold_offset(unsigned side, int32_t gain_x1000)
{
    int32_t part = g_cold.cj_sum * 1000 - (g_cold.cj_sum + g_cold.rise_sum[side]) * gain_x1000;
    int32_t unit = 1000 * (int32_t)COLD_MEASURED_CYCLES;

    return (part + (part < 0 ? -unit : unit) / 2) / unit;
}

void tune_cancel(void)
{
    if (g_run.phase != OFF || tune_fitting())
        g_outcome = TUNE_CUT_SHORT;
    g_run.phase = OFF;
    fit_cancel();
}

void tune_begin(void)
{
    tune_cancel();
    g_outcome = TUNE_NO_RESULT;
    g_lines = 0U; /* An earlier run's unsent report goes with it. */
    memset(&g_run, 0, sizeof g_run);
    g_run.phase = REST;
}

static void record(const int16_t side[2], bool heat_was_on, bool fan_was_on)
{
    if (g_run.cycle == 0U)
        return;
    g_run.heated += heat_was_on;
    if (g_run.cycle % ROW_CYCLES != 0U)
        return;
    uint32_t row = g_run.cycle / ROW_CYCLES - 1U;
    if (row < TUNE_ROWS)
    {
        for (unsigned i = 0U; i < 2U; ++i)
            g_row[row].side[i] = g_run.cycle <= REST_CYCLES ? 0 : (int16_t)(side[i] - g_run.rest[i]);
        g_out[row] = (uint8_t)(g_run.heated | (fan_was_on ? FAN_BIT : 0U));
        g_run.rows = (uint16_t)(row + 1U);
        for (unsigned i = 0U; i < 2U; ++i)
        {
            int value = g_row[row].side[i], other = g_row[row].side[i ^ 1U];

            if (abs(value - g_run.still[i]) > STUCK_STILL_C_X10)
            {
                g_run.still[i] = (int16_t)value;
                g_run.other[i] = (int16_t)other;
            }
            else if (abs(other - g_run.other[i]) >= STUCK_MOVED_C_X10)
                g_run.stuck = true;
        }
    }
    g_run.heated = 0U;
}

void tune_cycle(const int16_t side[2], bool heat_was_on, bool fan_was_on, bool *heat, bool *fan)
{
    *heat = *fan = false;
    if (g_run.phase == OFF || g_run.phase == DONE || (g_run.phase == REST && cold_waiting()))
        return; /* A heated oven has no more to tell about its offsets, so the run has not begun. */
    record(side, heat_was_on, fan_was_on);

    uint32_t in = g_run.cycle - g_run.since;
    int average = (side[0] + side[1]) / 2;
    int gap = side[0] - side[1];
    bool cut = side[0] >= CUT_HOT_C_X10 || side[1] >= CUT_HOT_C_X10 ||
               gap >= CUT_GAP_C_X10 || gap <= -CUT_GAP_C_X10;

    bool next = false; /* Every stage is followed by the one declared after it. */
    switch (g_run.phase)
    {
    case REST:
        g_run.rest_sum[0] += side[0];
        g_run.rest_sum[1] += side[1];
        if (in + 1U >= REST_CYCLES)
        {
            g_run.rest[0] = (int16_t)(g_run.rest_sum[0] / (int32_t)REST_CYCLES);
            g_run.rest[1] = (int16_t)(g_run.rest_sum[1] / (int32_t)REST_CYCLES);
            next = true;
        }
        break;
    case PULSE:
        *heat = !cut && side[1] - g_run.rest[1] < PULSE_RISE_C_X10 && in < PULSE_CYCLES;
        next = !*heat;
        break;
    case PAUSE:
        next = in >= PAUSE_CYCLES;
        break;
    case BURST1:
    case BURST2:
        *heat = !cut && average < (g_run.phase == BURST1 ? BURST1_C_X10 : BURST2_C_X10);
        next = !*heat;
        break;
    case COAST1:
    case COAST2:
        if (average > g_run.peak)
            g_run.peak = (int16_t)average;
        next = average < g_run.peak - COAST_FALL_C_X10 || in > COAST_CYCLES;
        break;
    case SLOW:
        if (in % SLOW_PERIOD_CYCLES == 0U)
            g_run.cut = false;
        g_run.cut = g_run.cut || cut;
        next = in >= SLOW_CYCLES;
        *heat = !next && !g_run.cut && in % SLOW_PERIOD_CYCLES < SLOW_ON_CYCLES;
        break;
    case FAN:
        *fan = average >= FAN_END_C_X10 && in <= FAN_CYCLES;
        next = !*fan;
        break;
    case OFF:
    case DONE:
        break;
    }
    if (next)
    {
        g_run.phase = (phase_t)(g_run.phase + 1);
        g_run.since = g_run.cycle;
        g_run.peak = 0;
    }
    ++g_run.cycle;
}

bool tune_sequence_done(void)
{
    return g_run.phase == DONE;
}

void tune_end(void)
{
    if (g_run.phase == DONE)
        fit_start();
    else if (g_run.phase != OFF)
        g_outcome = TUNE_CUT_SHORT;
    g_run.phase = OFF;
}

/* ---- The fit: damped least squares (Levenberg-Marquardt) over the record. ---- */

/* The average of the two sides, up to where the fan first runs, fitted by the five constants the heater model
 * loads, with a wall mass held fixed to take up what that model leaves to its drift. */
enum { P_TE, P_LAG, P_RATE, P_LOSS, P_CV, PARAMS }; /* heat_constants_t order. */
#define SETS (PARAMS + 1U)

#define ITERATIONS 18U
#define TRIES 5U
#define ACCEPT ((float)(TUNE_ACCEPT_C_X10 * TUNE_ACCEPT_C_X10) / 100.0f) /* The error in C, squared. */
#define SAVE_TRIES 40U

/* Rows handled per call, so that a call stays well inside a control cycle: with and without slopes. */
#define SLOPE_ROWS 12U
#define TRY_ROWS 72U

/* The fit searches the ranges the model loads (settings.c), so that its error is the error of what it saves.
 * Loss and convected share stay off zero, which a relative step could not leave. */
static const float g_low[PARAMS] = {12, 2.2f, 1.5f, .0001f, .02f};
static const float g_high[PARAMS] = {45, 40, 5.5f, .015f, .6f};

typedef struct
{
    float x, air, wall, probe, reading;
} sim_t;

static sim_t g_sim[SETS];
/* The normal equations: the matrix, with the right-hand side as its last column. */
static float g_normal[PARAMS][PARAMS + 1U], g_work[PARAMS][PARAMS + 1U];

typedef enum { IDLE, PASS, SOLVE, SAVE } step_t;

static struct
{
    step_t step;
    uint8_t iterations, tries, save_tries;
    bool slopes;
    uint16_t row, rows;
    float lambda, cost, total;
    float p[PARAMS], q[PARAMS];
} g_fit;

typedef enum { SAVED, TOO_ROUGH, PROBE_STUCK, NOT_SAVED } verdict_t;

static struct
{
    verdict_t verdict;
    float mean;
    uint32_t old_model[HEAT_CONSTANTS], new_model[HEAT_CONSTANTS];
    tune_measured_t measured;
} g_result;

static float limit(float value, float low, float high)
{
    return !(value > low) ? low : value > high ? high : value;
}

static void fit_cancel(void)
{
    g_fit.step = IDLE; /* A finished fit's report lines stay: serial still gets them. */
}

bool tune_fitting(void)
{
    return g_fit.step != IDLE;
}

static void pass_begin(bool slopes)
{
    g_fit.step = PASS;
    g_fit.slopes = slopes;
    g_fit.row = 0U;
    g_fit.total = 0.0f;
    for (unsigned j = 0U; j < SETS; ++j)
        g_sim[j] = (sim_t){.x = 0.27f};
    if (slopes)
        memset(g_normal, 0, sizeof g_normal);
}

/* How the fan stage cooled, from its rows: the average's fall and the widest gap between the sides' rises. */
static void measure_cooling(uint16_t from)
{
    int gap = 0, fall = 0;

    for (unsigned row = from; row < g_run.rows; ++row)
        if (abs(g_row[row].side[0] - g_row[row].side[1]) > gap)
            gap = abs(g_row[row].side[0] - g_row[row].side[1]);
    int span = (int)g_run.rows - 1 - (int)from; /* Seconds. */
    if (span > 0)
        fall = (g_row[from].side[0] + g_row[from].side[1] - g_row[g_run.rows - 1U].side[0] -
                g_row[g_run.rows - 1U].side[1]) * 5; /* C x100. */
    g_result.measured.gap_c_x10 = (int16_t)gap;
    g_result.measured.fall_c_s_x100 = (int16_t)(fall > 0 ? (fall + span / 2) / span : 0);
}

static void fit_start(void)
{
    uint16_t rows = 0U;

    while (rows < g_run.rows && !(g_out[rows] & FAN_BIT))
        ++rows;
    measure_cooling(rows);
    g_fit.rows = rows; /* Never few: the steady stage alone lasts 150 s. */
    /* From the built-in constants, whatever is stored now. */
    for (unsigned i = 0U; i < PARAMS; ++i)
        g_fit.p[i] = (float)settings_default_heat_model()[i] * 1e-6f;
    g_fit.lambda = 0.05f;
    g_fit.iterations = 0U;
    pass_begin(true);
}

/* One second of one candidate oven; returns its predicted reading above rest. */
static float simulate(const float *p, sim_t *m, float u)
{
    /* heat_model.c's element output: 0 when cold at 0.27, 1 at the temperature full power holds. */
    const float cold = 0.27f, cold4 = cold * cold * cold * cold;
    float cv = p[P_CV], square = m->x * m->x;
    float q = ((square * square - cold4) * (1.0f - cv) + cv * (m->x - cold)) /
              (1.0f - cold4 - cv * (cold - cold4));
    float air = m->air;

    m->x += (u - q) / p[P_TE];
    if (m->x < 0.27f)
        m->x = 0.27f;
    m->air += p[P_RATE] * q - p[P_LOSS] * air - 0.004f * (air - m->wall);
    m->wall += (air - m->wall) * (1.0f / 150.0f);
    m->probe += (air - m->probe) / p[P_LAG];
    m->reading += 0.414f * (m->probe - m->reading); /* sensors.c's filter over four cycles. */
    return m->reading;
}

static void pass_row(void)
{
    unsigned sets = g_fit.slopes ? SETS : 1U;
    const float *base = g_fit.slopes ? g_fit.p : g_fit.q;
    float u = (g_out[g_fit.row] & (FAN_BIT - 1U)) * 0.25f;
    float out[SETS];

    for (unsigned j = 0U; j < sets; ++j)
    {
        float p[PARAMS];

        memcpy(p, base, sizeof p);
        if (j != 0U)
            p[j - 1U] *= 1.02f;
        out[j] = simulate(p, &g_sim[j], u);
    }

    float residual = out[0] - (g_row[g_fit.row].side[0] + g_row[g_fit.row].side[1]) * 0.05f;
    g_fit.total += residual * residual;
    if (!g_fit.slopes)
        return;
    float slope[PARAMS + 1U];
    for (unsigned i = 0U; i < PARAMS; ++i)
        slope[i] = (out[i + 1U] - out[0]) * 50.0f; /* Per unit of relative change. */
    slope[PARAMS] = -residual;
    for (unsigned i = 0U; i < PARAMS; ++i)
        for (unsigned j = 0U; j <= PARAMS; ++j)
            g_normal[i][j] += slope[i] * slope[j];
}

/* Solves (A + lambda diag(A + 1)) step = b by Gauss-Jordan, then takes the step relative to each parameter.
 * The matrix is positive definite, so it needs no pivoting. */
static void solve(void)
{
    memcpy(g_work, g_normal, sizeof g_work);
    for (unsigned i = 0U; i < PARAMS; ++i)
        g_work[i][i] += g_fit.lambda * (g_work[i][i] + 1.0f);
    for (unsigned i = 0U; i < PARAMS; ++i)
    {
        float inverse = 1.0f / g_work[i][i];

        for (unsigned j = 0U; j <= PARAMS; ++j)
            g_work[i][j] *= inverse;
        for (unsigned h = 0U; h < PARAMS; ++h)
        {
            float factor = h == i ? 0.0f : g_work[h][i];

            for (unsigned j = 0U; j <= PARAMS; ++j)
                g_work[h][j] -= factor * g_work[i][j];
        }
    }
    for (unsigned i = 0U; i < PARAMS; ++i)
    {
        float step = limit(g_work[i][PARAMS], -0.4f, 0.5f);

        g_fit.q[i] = limit(g_fit.p[i] * (1.0f + step + step * step * 0.5f), g_low[i], g_high[i]);
    }
}

static void fit_done(void)
{
    g_result.mean = g_fit.cost / (float)g_fit.rows;
    for (unsigned i = 0U; i < HEAT_CONSTANTS; ++i)
        g_result.new_model[i] = (uint32_t)(g_fit.p[i] * 1e6f + 0.5f);
    g_result.verdict = g_run.stuck ? PROBE_STUCK : !(g_result.mean <= ACCEPT) ? TOO_ROUGH : SAVED;
    g_fit.save_tries = 0U;
    g_fit.step = SAVE;
}

static void pass_done(void)
{
    if (g_fit.slopes)
    {
        g_fit.cost = g_fit.total;
        g_fit.tries = 0U;
        g_fit.step = SOLVE;
        return;
    }
    if (g_fit.total < g_fit.cost)
    {
        bool converged = g_fit.cost - g_fit.total < 0.001f * g_fit.cost;

        memcpy(g_fit.p, g_fit.q, sizeof g_fit.p);
        g_fit.cost = g_fit.total;
        g_fit.lambda *= 0.3f;
        if (converged || ++g_fit.iterations >= ITERATIONS)
            fit_done();
        else
            pass_begin(true);
    }
    else
    {
        g_fit.lambda *= 4.0f;
        if (++g_fit.tries >= TRIES)
            fit_done();
        else
            g_fit.step = SOLVE;
    }
}

static void set_offsets(const int16_t c_x10[2])
{
    const settings_data_t *settings = settings_get();

    settings_set_left_calibration(settings->left_gain_x1000, c_x10[0]);
    settings_set_right_calibration(settings->right_gain_x1000, c_x10[1]);
}

/* What the cold sample makes of each offset: replaced only by a side that passed, only within the setting's range,
 * and only together with the constants. */
static void judge_offsets(void)
{
    const settings_data_t *settings = settings_get();
    const int32_t gain[2] = {settings->left_gain_x1000, settings->right_gain_x1000};
    tune_measured_t *measured = &g_result.measured;

    measured->old_c_x10[0] = settings->left_offset_c_x10;
    measured->old_c_x10[1] = settings->right_offset_c_x10;
    for (unsigned i = 0U; i < 2U; ++i)
    {
        tune_offset_t why = (tune_offset_t)g_cold.why[i];
        int32_t offset = measured->old_c_x10[i];

        if (why == TUNE_OFFSET_NOW)
        {
            int32_t found = cold_offset(i, gain[i]);

            if (found < -TUNE_OFFSET_MAX_C_X10 || found > TUNE_OFFSET_MAX_C_X10)
                why = TUNE_OFFSET_TOO_FAR;
            else if (g_result.verdict != SAVED)
                why = TUNE_OFFSET_KEPT;
            else
                offset = found;
        }
        measured->why[i] = (uint8_t)why;
        measured->new_c_x10[i] = (int16_t)offset;
    }
}

/* Keeps the old constants and offsets unless all of them are saved, by the same path as every other change. */
static void save(void)
{
    tune_measured_t *measured = &g_result.measured;

    memcpy(g_result.old_model, settings_get_heat_model(), sizeof g_result.old_model);
    judge_offsets();
    if (g_result.verdict == SAVED)
    {
        /* Range checked and all or nothing, as for constants set by hand. */
        settings_save_result_t result = SETTINGS_SAVE_FAILED;

        if (settings_set_heat_model(g_result.new_model))
        {
            set_offsets(measured->new_c_x10);
            result = settings_save();
        }
        if (result == SETTINGS_SAVE_FAILED)
        {
            (void)settings_set_heat_model(g_result.old_model);
            set_offsets(measured->old_c_x10);
            if (++g_fit.save_tries < SAVE_TRIES)
                return;
            g_result.verdict = NOT_SAVED;
            judge_offsets();
        }
    }
    static const tune_outcome_t outcomes[] = {TUNE_SAVED, TUNE_TOO_ROUGH, TUNE_PROBE_STUCK, TUNE_NOT_SAVED};
    g_outcome = outcomes[g_result.verdict];
    g_lines = LINE_OLD | LINE_NEW | LINE_LEFT | LINE_RIGHT | LINE_COOLING | LINE_VERDICT;
    if (measured->why[0] == TUNE_OFFSET_NOW || measured->why[1] == TUNE_OFFSET_NOW)
        g_lines |= LINE_ASSUMED;
    g_fit.step = IDLE;
}

const tune_measured_t *tune_measured(void)
{
    return &g_result.measured;
}

const char *tune_offset_reason(tune_offset_t why)
{
    static const char *const reasons[] = {
        [TUNE_OFFSET_NOW] = "",
        [TUNE_OFFSET_KEPT] = "",
        [TUNE_OFFSET_NOT_A_SWITCH_ON] = "not a switch-on",
        [TUNE_OFFSET_HEATED] = "heated too soon",
        [TUNE_OFFSET_MOVED] = "reading moved",
        [TUNE_OFFSET_BOARD_HOT] = "board over 35c",
        [TUNE_OFFSET_UNREADABLE] = "probe unreadable",
        [TUNE_OFFSET_CJ_UNREADABLE] = "cj unreadable",
        [TUNE_OFFSET_AT_FLOOR] = "at zero floor",
        [TUNE_OFFSET_TOO_FAR] = "over 20c off",
    };
    return reasons[why];
}

tune_outcome_t tune_outcome(uint32_t found[HEAT_CONSTANTS])
{
    if (found != NULL && g_outcome >= TUNE_SAVED && g_outcome <= TUNE_NOT_SAVED)
        memcpy(found, g_result.new_model, sizeof g_result.new_model);
    return g_outcome;
}

void tune_fit_task(bool may_save)
{
    switch (g_fit.step)
    {
    case PASS:
    {
        unsigned rows = g_fit.slopes ? SLOPE_ROWS : TRY_ROWS;

        while (rows-- > 0U && g_fit.row < g_fit.rows)
        {
            pass_row();
            ++g_fit.row;
        }
        if (g_fit.row >= g_fit.rows)
            pass_done();
        break;
    }
    case SOLVE:
        solve();
        pass_begin(false);
        break;
    case SAVE:
        if (may_save)
            save();
        break;
    case IDLE:
        break;
    }
}

/* ---- The report ---- */

/* The fit error, C to two decimals, without the float formatter. */
static void error_text(char out[12])
{
    uint32_t square = (uint32_t)(limit(g_result.mean, 0.0f, 100000.0f) * 10000.0f);
    unsigned root = 0U; /* In hundredths of a degree. */

    for (unsigned bit = 1U << 14; bit != 0U; bit >>= 1)
        if ((root | bit) * (root | bit) <= square)
            root |= bit;
    snprintf(out, 12, "%u.%02u", root / 100U, root % 100U);
}

static void tenths_text(char out[12], int tenths)
{
    snprintf(out, 12, "%s%d.%d", tenths < 0 ? "-" : "", abs(tenths) / 10, abs(tenths) % 10);
}

static void offset_line(char *out, size_t size, unsigned side)
{
    const tune_measured_t *measured = &g_result.measured;
    const char *name = side ? "right" : "left";
    const char *why = tune_offset_reason((tune_offset_t)measured->why[side]);
    char old[12], fresh[12];

    tenths_text(old, measured->old_c_x10[side]);
    tenths_text(fresh, measured->new_c_x10[side]);
    if (measured->why[side] == TUNE_OFFSET_NOW)
        snprintf(out, size, "# tune offset %s %s now %s C\n", name, old, fresh);
    else
        snprintf(out, size, "# tune offset %s %s kept%s%s\n", name, old, *why ? ": " : "", why);
}

bool tune_report_pending(void)
{
    return g_lines != 0U;
}

bool tune_report(char *out, size_t size)
{
    static const char *const verdicts[] = {
        "saved", "kept old: error over 2.5 C", "kept old: a probe stuck", "not saved",
    };
    uint8_t line = g_lines & (uint8_t)-g_lines;
    char error[12];

    g_lines &= (uint8_t)~line;
    switch (line)
    {
    case LINE_OLD:
        commands_format_model(out, size, "# tune old", g_result.old_model, "\n");
        return true;
    case LINE_NEW:
        commands_format_model(out, size, "# tune new", g_result.new_model, "\n");
        return true;
    case LINE_LEFT:
    case LINE_RIGHT:
        offset_line(out, size, line == LINE_RIGHT);
        return true;
    case LINE_ASSUMED:
        snprintf(out, size,
                 "# tune offsets assume the oven was switched off for at least 2 hours before this switch-on\n");
        return true;
    case LINE_COOLING:
    {
        char gap[12];
        int fall = g_result.measured.fall_c_s_x100;

        tenths_text(gap, g_result.measured.gap_c_x10);
        /* The tune's fan stage is never pulsed. */
        snprintf(out, size, "# tune cooling: fan 100 %%, fall %d.%02d C/s, sides up to %s C apart\n", fall / 100,
                 fall % 100, gap);
        return true;
    }
    case LINE_VERDICT:
        error_text(error);
        snprintf(out, size, "# tune %s, fit error %s C\n", verdicts[g_result.verdict], error);
        return true;
    default:
        return false;
    }
}
