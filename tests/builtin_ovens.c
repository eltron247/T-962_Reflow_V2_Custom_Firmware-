/* The five built-ins on the simulated ovens of heat_ovens.h against the five of commit cb77c17, run as custom steps:
 * the control code is the same for both. A comparison for docs/PROFILES.md, not part of make test:
 *
 *     make build/host/builtin_ovens && build/host/builtin_ovens
 *
 * It exits 1 if a built-in started cold stops, with the oven's own constants, for anything but the oven's sides or
 * its heat. It prints where one stops more often than the curve that had its place, but does not judge that. The
 * second table pauses each curve at many instants and the third starts each on an oven still warm from a hold; both
 * are for reading and judge nothing. Time is the simulated tick; a run ends when the profile completes or the
 * supervisor stops it. */
#include "parallel.h"
#include "plant.h"
#include "settings.h"

typedef struct
{
    const char *name;
    uint8_t count;
    uint16_t values[10]; /* Target in 0.1 C and seconds, for each step. */
} curve_t;

static curve_t NEW[PROFILE_BUILTIN_COUNT]; /* Read from the firmware's table. */
#define BUILTINS 5U

static const curve_t OLD[BUILTINS] = {
    {"SN63PB37", 4, {1100, 90, 1400, 90, 2050, 35, 1700, 50}},
    {"SN60PB40", 4, {1100, 90, 1450, 90, 2100, 40, 1700, 50}},
    {"SAC305", 4, {1200, 90, 1500, 90, 2150, 45, 1800, 60}},
    {"LOWTEMP", 4, {1000, 90, 1300, 90, 1800, 50, 1500, 50}},
    {"NC191AX50", 5, {1000, 30, 1500, 90, 1830, 30, 2150, 60, 1830, 30}},
};

static void read_table(void)
{
    CHECK(PROFILE_BUILTIN_COUNT == BUILTINS);
    profiles_init();
    for (unsigned id = 0; id < BUILTINS; ++id) {
        const profile_t *profile = profiles_get_by_id(id);
        NEW[id] = (curve_t){.name = profile->name, .count = (uint8_t)profile->count};
        memcpy(NEW[id].values, profile->values, sizeof NEW[id].values);
    }
}

static const float RATIOS[] = {1.15f, 1.25f, 1.4f};
static const float MAINS[] = {0.81f, 1.0f, 1.15f}; /* 0.81: the line voltage 10% low. */
static unsigned plausible_ovens[OVEN_COUNT], plausible_count;
#define OVENS_RUN 26U
#define RUNS (OVENS_RUN * 3U * 3U)

static void load_own_constants(const oven_t *oven)
{
    const float given[HEAT_CONSTANTS] = {oven->te, oven->ts < 2.2f ? 2.2f : oven->ts, oven->rate, oven->loss,
                                         oven->convected};
    uint32_t millionths[HEAT_CONSTANTS];
    for (unsigned i = 0; i < HEAT_CONSTANTS; ++i)
        millionths[i] = (uint32_t)(given[i] * 1000000.0f + 0.5f);
    CHECK(settings_set_heat_model(millionths));
}

/* Starts the old or the new curve of this id on the oven as it is. */
static void start_curve(bool new, unsigned id)
{
    if (new) {
        profiles_select_builtin((profile_builtin_id_t)id);
    } else {
        profiles_select_slot(0);
        profile_t *custom = (profile_t *)profiles_get_profile();
        *custom = (profile_t){.name = "OLD", .kind = PROFILE_STEPS, .count = OLD[id].count};
        memcpy(custom->values, OLD[id].values, sizeof OLD[id].values);
    }
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
}

/* Puts the application on this oven, cold, and starts the curve. */
static void start(plant_t *p, const oven_t *oven, float ratio, float mains, bool own, bool new, unsigned id)
{
    plant_reset(p, oven, ratio, mains);
    app_init();
    if (own)
        load_own_constants(oven);
    start_curve(new, id);
}

static bool going(void) { return app_get_status()->control_enabled && supervisor_stop()->cause == STOP_NONE; }

typedef struct
{
    float peak_error; /* The highest shown average less the curve's peak. */
    float lag;        /* The most the shown average was under the setpoint, up to the peak time. */
    float side;       /* The hotter side's highest chamber temperature less the curve's peak. */
    uint8_t cause;
} result_t;

static float peak_of(const curve_t *curve)
{
    unsigned peak = 0;
    for (unsigned i = 0; i < curve->count; ++i)
        peak = curve->values[2 * i] > peak ? curve->values[2 * i] : peak;
    return peak * 0.1f;
}

/* Index: constants (built-in, the oven's own), set (old, new), profile, oven and ratio and line voltage. */
static void oven_run(unsigned index, void *out)
{
    result_t *result = out;
    unsigned one = index % RUNS;
    unsigned id = index / RUNS % BUILTINS;
    bool new = index / (RUNS * BUILTINS) % 2U;
    bool own = index / (RUNS * BUILTINS * 2U);
    const curve_t *curve = new ? &NEW[id] : &OLD[id];
    plant_t p;
    start(&p, &OVENS[plausible_ovens[one / 9U]], RATIOS[one / 3U % 3U], MAINS[one % 3U], own, new, id);
    const profile_status_t *profile = profiles_get_status();

    uint32_t peak_ms = 0, at_ms = 0;
    for (unsigned i = 0; i < curve->count; ++i) {
        at_ms += curve->values[2 * i + 1] * 1000U;
        if (curve->values[2 * i] * 0.1f >= peak_of(curve))
            peak_ms = at_ms;
    }
    float top = -1000.0f, lag = 0.0f;
    for (unsigned k = 0; going(); ++k) {
        CHECK(k < 14400); /* Only stops a hung simulation. */
        plant_cycle(&p);
        float shown = shown_average();
        top = shown > top ? shown : top;
        if (profile->active && !profile->preheating && profile->elapsed_ms <= peak_ms) {
            float behind = profile->current_target_c_x10 * 0.1f - shown;
            lag = behind > lag ? behind : lag;
        }
    }
    CHECK(profile->completed || supervisor_stop()->cause != STOP_NONE);
    *result = (result_t){top - peak_of(curve), lag, p.hottest - peak_of(curve), supervisor_stop()->cause};
}

static const char *cause_name(unsigned cause)
{
    return cause == STOP_NO_RISE ? "NO_RISE" : cause == STOP_ABOVE_TARGET ? "ABOVE_TARGET" :
           cause == STOP_DISAGREE ? "DISAGREE" : cause == STOP_CANNOT_FOLLOW ? "CANNOT_FOLLOW" : "OTHER";
}

static int ascending(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x > y ? 1 : x < y ? -1 : 0;
}

static void simulated_ovens(void)
{
    result_t *all = run_parallel(2U * 2U * BUILTINS * RUNS, sizeof *all, oven_run);
    bool good = true;
    printf("  constants id set profile        stopped(cause:count) peak error med/min/max   lag med/max  "
           "hot side med/max\n");
    for (unsigned own = 0; own <= 1; ++own) {
        for (unsigned id = 0; id < BUILTINS; ++id) {
            unsigned stopped[2] = {0, 0};
            const result_t *before = all + (own * 2U * BUILTINS + id) * RUNS;
            const result_t *after = before + BUILTINS * RUNS;
            for (unsigned new = 0; new <= 1; ++new) {
                const curve_t *curve = new ? &NEW[id] : &OLD[id];
                const result_t *r = new ? after : before;
                float error[RUNS], lag[RUNS], side[RUNS], hottest = -1000.0f;
                unsigned causes[STOP_CANNOT_FOLLOW + 1] = {0}, clean = 0, unexplained = 0;
                unsigned unexplained_at[STOP_CANNOT_FOLLOW + 1][3][3] = {{{0}}};
                for (unsigned i = 0; i < RUNS; ++i) {
                    ++causes[r[i].cause];
                    hottest = r[i].side > hottest ? r[i].side : hottest;
                    if (r[i].cause == STOP_NONE) {
                        error[clean] = r[i].peak_error;
                        lag[clean] = r[i].lag;
                        side[clean++] = r[i].side;
                        continue;
                    }
                    /* The oven's own limits: sides 40% apart, or too little heat at this line voltage. */
                    const oven_t *oven = &OVENS[plausible_ovens[i / 9U]];
                    float reach = AMBIENT_C + oven->rate * MAINS[i % 3U] / oven->loss;
                    bool sides = (r[i].cause == STOP_ABOVE_TARGET || r[i].cause == STOP_DISAGREE) &&
                                 RATIOS[i / 3U % 3U] > 1.3f;
                    bool weak = (r[i].cause == STOP_NO_RISE || r[i].cause == STOP_CANNOT_FOLLOW) &&
                                reach < peak_of(curve) + 5.0f;
                    if (!sides && !weak) {
                        ++unexplained;
                        ++unexplained_at[r[i].cause][i / 3U % 3U][i % 3U];
                    }
                }
                stopped[new] = RUNS - clean;
                CHECK(clean > 0);
                qsort(error, clean, sizeof *error, ascending);
                qsort(lag, clean, sizeof *lag, ascending);
                qsort(side, clean, sizeof *side, ascending);
                char stops[96] = "none";
                unsigned used = 0;
                for (unsigned cause = 1; cause <= STOP_CANNOT_FOLLOW; ++cause)
                    if (causes[cause])
                        used += (unsigned)snprintf(stops + used, sizeof stops - used, "%s:%u ", cause_name(cause),
                                                   causes[cause]);
                printf("  %-9s %u  %-3s %-14s %-36s %5.1f/%6.1f/%4.1f  %5.1f/%5.1f  %5.1f/%5.1f  "
                       "unexplained %u\n", own ? "own" : "built-in", id, new ? "new" : "old", curve->name, stops,
                       error[clean / 2], error[0], error[clean - 1], lag[clean / 2], lag[clean - 1],
                       side[clean / 2], hottest, unexplained);
                for (unsigned cause = 1; cause <= STOP_CANNOT_FOLLOW; ++cause)
                    for (unsigned ratio = 0; ratio < 3; ++ratio)
                        for (unsigned line = 0; line < 3; ++line)
                            if (unexplained_at[cause][ratio][line])
                                printf("      unexplained: %u %s at side ratio %.2f, line %.2f\n",
                                       unexplained_at[cause][ratio][line], cause_name(cause), RATIOS[ratio],
                                       MAINS[line]);
                /* With the oven's own constants a new built-in stops for the oven's limits only. */
                if (own && new)
                    good &= unexplained == 0;
            }
            /* The same oven, sides and line voltage, run with the old curve and with the new one. */
            unsigned only_new[3] = {0}, only_old[3] = {0};
            for (unsigned i = 0; i < RUNS; ++i) {
                only_new[i / 3U % 3U] += after[i].cause != STOP_NONE && before[i].cause == STOP_NONE;
                only_old[i / 3U % 3U] += after[i].cause == STOP_NONE && before[i].cause != STOP_NONE;
            }
            printf("    paired, by side ratio 1.15/1.25/1.40: only the new curve stopped %u/%u/%u, only the old "
                   "%u/%u/%u\n", only_new[0], only_new[1], only_new[2], only_old[0], only_old[1], only_old[2]);
            /* For reading: it does not fail the run. */
            if (stopped[1] > stopped[0])
                printf("    MORE STOPS: %s stops %u times, %s %u\n", NEW[id].name, stopped[1], OLD[id].name,
                       stopped[0]);
        }
    }
    CHECK(good);
}

/* ---- Pauses ---- */

#define PAUSE_TIMES 23U /* The pause is asked for 10, 20 ... 230 s after the start. */

/* Index: set (old, new), profile, oven, pause time. The result is the stop of a run that did pause. */
static void pause_run(unsigned index, void *out)
{
    uint8_t *cause = out;
    unsigned at = index % PAUSE_TIMES, one = index / PAUSE_TIMES % OVENS_RUN;
    unsigned id = index / (PAUSE_TIMES * OVENS_RUN) % BUILTINS;
    bool new = index / (PAUSE_TIMES * OVENS_RUN * BUILTINS);
    plant_t p;
    start(&p, &OVENS[plausible_ovens[one]], 1.25f, 1.0f, true, new, id);
    for (unsigned k = 0; k < (at + 1U) * 40U && going(); ++k)
        plant_cycle(&p);
    if (!going() || !profiles_can_pause(host_tick))
        return;
    app_toggle_profile_pause(host_tick);
    CHECK(profiles_get_status()->paused);
    for (unsigned k = 0; k < 400 && supervisor_stop()->cause == STOP_NONE; ++k)
        plant_cycle(&p);
    if (supervisor_stop()->cause == STOP_NONE)
        app_toggle_profile_pause(host_tick);
    for (unsigned k = 0; going(); ++k) {
        CHECK(k < 14400);
        plant_cycle(&p);
    }
    *cause = supervisor_stop()->cause;
}

static void pauses(void)
{
    uint8_t *all = run_parallel(2U * BUILTINS * OVENS_RUN * PAUSE_TIMES, sizeof *all, pause_run);
    printf("  a 100 s pause; own constants, side ratio 1.25, line 1.00, %u ovens, asked for at 10 to %u s\n",
           OVENS_RUN, PAUSE_TIMES * 10U);
    for (unsigned id = 0; id < BUILTINS; ++id)
        for (unsigned new = 0; new <= 1; ++new) {
            unsigned stops = 0, ovens = 0, first = PAUSE_TIMES, last = 0, causes[STOP_CANNOT_FOLLOW + 1] = {0};
            for (unsigned one = 0; one < OVENS_RUN; ++one) {
                bool any = false;
                for (unsigned at = 0; at < PAUSE_TIMES; ++at) {
                    uint8_t cause = all[((new * BUILTINS + id) * OVENS_RUN + one) * PAUSE_TIMES + at];
                    if (cause == STOP_NONE)
                        continue;
                    any = true;
                    ++stops;
                    ++causes[cause];
                    first = at < first ? at : first;
                    last = at > last ? at : last;
                }
                ovens += any;
            }
            printf("    %-3s %-14s %3u stops on %2u ovens", new ? "new" : "old", new ? NEW[id].name : OLD[id].name,
                   stops, ovens);
            if (stops)
                printf(", pauses at %u to %u s:", (first + 1U) * 10U, (last + 1U) * 10U);
            for (unsigned cause = 1; cause <= STOP_CANNOT_FOLLOW; ++cause)
                if (causes[cause])
                    printf(" %s:%u", cause_name(cause), causes[cause]);
            printf("\n");
        }
}

/* ---- A warm oven ---- */

/* The sweep of "a run started on a warm oven" in test_heat_model.c, with every curve: a 150 C hold that ends well, a
 * gap with the heater off, then the curve. The drift the hold learned is kept, as the firmware does after such a run.
 * The fan's loss varies too. */
static const float FAN_LOSSES[] = {0.008f, 0.010f, 0.022f};
static const unsigned GAPS_S[] = {10, 60, 300, 1200};
#define FANS 3U
#define GAPS 4U
#define WARM_RUNS (RUNS * FANS)

typedef struct { uint8_t cause; bool counted; } warm_t;

/* Index: constants, set (old, new), profile, gap, then fan and the oven, sides and line voltage. */
static void warm_run(unsigned index, void *out)
{
    warm_t *result = out;
    unsigned one = index % WARM_RUNS, of_oven = one % RUNS;
    unsigned gap = index / WARM_RUNS % GAPS;
    unsigned id = index / (WARM_RUNS * GAPS) % BUILTINS;
    bool new = index / (WARM_RUNS * GAPS * BUILTINS) % 2U;
    bool own = index / (WARM_RUNS * GAPS * BUILTINS * 2U);
    oven_t oven = OVENS[plausible_ovens[of_oven / 9U]];
    oven.fan_loss = FAN_LOSSES[one / RUNS];
    plant_t p;
    plant_reset(&p, &oven, RATIOS[of_oven / 3U % 3U], MAINS[of_oven % 3U]);
    app_init();
    if (own)
        load_own_constants(&oven);
    host_adc_flicker = 1;
    start_hold_at(150);
    for (unsigned k = 0; k < 2400 && supervisor_stop()->cause == STOP_NONE; ++k)
        plant_cycle(&p);
    if (supervisor_stop()->cause != STOP_NONE)
        return; /* The hold has to have ended well. */
    app_toggle_heat_force(host_tick);
    for (unsigned k = 0; k < 4U * GAPS_S[gap]; ++k)
        plant_cycle(&p);
    if (supervisor_stop()->cause != STOP_NONE)
        return;
    start_curve(new, id);
    for (unsigned k = 0; going(); ++k) {
        CHECK(k < 14400); /* Only stops a hung simulation. */
        plant_cycle(&p);
    }
    CHECK(profiles_get_status()->completed || supervisor_stop()->cause != STOP_NONE);
    *result = (warm_t){supervisor_stop()->cause, true};
}

static void warm_starts(void)
{
    warm_t *all = run_parallel(2U * 2U * BUILTINS * GAPS * WARM_RUNS, sizeof *all, warm_run);
    printf("  after a 150 C hold that ended well, drift kept, by the gap after the hold: NO_RISE, all stops, stops at "
           "side ratio 1.15 or 1.25 / runs\n");
    printf("  constants id set profile       ");
    for (unsigned gap = 0; gap < GAPS; ++gap)
        printf("  %13u s  ", GAPS_S[gap]);
    printf("\n");
    for (unsigned own = 0; own <= 1; ++own)
        for (unsigned id = 0; id < BUILTINS; ++id)
            for (unsigned new = 0; new <= 1; ++new) {
                printf("  %-9s %u  %-3s %-14s", own ? "own" : "built-in", id, new ? "new" : "old",
                       new ? NEW[id].name : OLD[id].name);
                for (unsigned gap = 0; gap < GAPS; ++gap) {
                    const warm_t *r = all + (((own * 2U + new) * BUILTINS + id) * GAPS + gap) * WARM_RUNS;
                    unsigned runs = 0, lost = 0, stops = 0, even = 0;
                    for (unsigned i = 0; i < WARM_RUNS; ++i) {
                        runs += r[i].counted;
                        lost += r[i].counted && r[i].cause == STOP_NO_RISE;
                        stops += r[i].counted && r[i].cause != STOP_NONE;
                        even += r[i].counted && r[i].cause != STOP_NONE && RATIOS[i % RUNS / 3U % 3U] < 1.3f;
                    }
                    CHECK(runs > 0);
                    printf("  %3u,%4u,%4u/%u", lost, stops, even, runs);
                }
                printf("\n");
            }
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    read_table();
    for (unsigned i = 0; i < OVEN_COUNT; ++i)
        if (plausible(&OVENS[i]))
            plausible_ovens[plausible_count++] = i;
    CHECK(plausible_count == OVENS_RUN);
    int failed = test_case("built-ins on the simulated ovens against the five before", simulated_ovens);
    failed |= test_case("a pause at any instant, old and new curves", pauses);
    failed |= test_case("a start on a warm oven, old and new curves", warm_starts);
    return failed;
}
