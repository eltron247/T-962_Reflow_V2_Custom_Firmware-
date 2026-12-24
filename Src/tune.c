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

/* The report lines of a finished fit that are still to be sent. */
enum { LINE_OLD = 1U << 0, LINE_NEW = 1U << 1, LINE_VERDICT = 1U << 2 };
static uint8_t g_lines;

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
    if (g_run.phase == OFF || g_run.phase == DONE)
        return;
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

static void fit_start(void)
{
    uint16_t rows = 0U;

    while (rows < g_run.rows && !(g_out[rows] & FAN_BIT))
        ++rows;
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

/* Keeps the old constants unless all five new ones are saved, by the same path as every other change. */
static void save(void)
{
    memcpy(g_result.old_model, settings_get_heat_model(), sizeof g_result.old_model);
    if (g_result.verdict == SAVED)
    {
        /* Range checked and all or nothing, as for constants set by hand. */
        settings_save_result_t result = settings_set_heat_model(g_result.new_model) ? settings_save()
                                                                                    : SETTINGS_SAVE_FAILED;
        if (result == SETTINGS_SAVE_FAILED)
        {
            (void)settings_set_heat_model(g_result.old_model);
            if (++g_fit.save_tries < SAVE_TRIES)
                return;
            g_result.verdict = NOT_SAVED;
        }
    }
    static const tune_outcome_t outcomes[] = {TUNE_SAVED, TUNE_TOO_ROUGH, TUNE_PROBE_STUCK, TUNE_NOT_SAVED};
    g_outcome = outcomes[g_result.verdict];
    g_lines = LINE_OLD | LINE_NEW | LINE_VERDICT;
    g_fit.step = IDLE;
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
    case LINE_VERDICT:
        error_text(error);
        snprintf(out, size, "# tune %s, fit error %s C\n", verdicts[g_result.verdict], error);
        return true;
    default:
        return false;
    }
}
