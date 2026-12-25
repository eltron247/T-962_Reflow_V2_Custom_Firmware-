/* The model-based heater on simulated ovens, through the whole application and its supervisor. Time is the
 * simulated tick. plant.h has the ovens. */
#include "heat_model.h"
#include "parallel.h"
#include "plant.h"
#include "settings.h"

static const float RATIOS[] = {1.15f, 1.25f, 1.4f};
static const float MAINS[] = {0.81f, 1.0f, 1.15f}; /* 0.81: the line voltage 10% low. */
static unsigned plausible_ovens[OVEN_COUNT], plausible_count;

/* The constants an ideal measurement of this oven would give. */
static void load_constants(float element_tau, float probe_tau, float rate, float loss, float convected)
{
    const float given[HEAT_CONSTANTS] = {element_tau, probe_tau, rate, loss, convected};
    uint32_t millionths[HEAT_CONSTANTS];
    for (unsigned i = 0; i < HEAT_CONSTANTS; ++i)
        millionths[i] = (uint32_t)(given[i] * 1000000.0f + 0.5f);
    CHECK(settings_set_heat_model(millionths));
}

static void load_own_constants(const oven_t *o)
{
    load_constants(o->te, o->ts < 2.2f ? 2.2f : o->ts, o->rate, o->loss, o->convected);
}

/* Watches that no period of the modulated heater is under one second. A period that something else cut short
 * (the fan, a stop, the end of the heating part of a run) is not the modulator's. */
typedef struct { bool on; unsigned length; bool cut, counted; unsigned short_periods; } periods_t;

static void watch_periods(periods_t *w)
{
    const profile_status_t *profile = profiles_get_status();
    bool cut = fan_pin() || supervisor_stop()->cause != STOP_NONE || !app_get_status()->control_enabled ||
               (profile->active && (!profile->heat_allowed || profile->paused));
    bool on = heat_pin();
    if (on != w->on) {
        /* The first period of a run has no start to measure from. */
        if (w->counted && !w->cut && !cut && w->length < 4)
            ++w->short_periods;
        w->counted = true;
        w->on = on;
        w->length = 0;
        w->cut = false;
    }
    ++w->length;
    if (cut)
        w->cut = true;
}

enum { HOLD_75, HOLD_100, HOLD_150, HOLD_200, SAC305, LOWTEMP, SCENARIOS };
static const char *const NAMES[SCENARIOS] = {"hold 75", "hold 100", "hold 150", "hold 200", "SAC305", "LOWTEMP"};
static const int HOLDS[] = {75, 100, 150, 200};

typedef struct
{
    float over;   /* Highest shown average above the hold target, or above the profile's peak. */
    float swing;  /* Shown average, over the last 300 s of a hold. */
    float lead;   /* The hotter side's chamber above the target or peak. */
    uint8_t cause, completed;
    unsigned short_periods;
} normal_t;

static void start_scenario(unsigned scenario)
{
    if (scenario <= HOLD_200) {
        start_hold_at(HOLDS[scenario]);
    } else {
        profiles_select_builtin(scenario == SAC305 ? PROFILE_BUILTIN_SAC305 : PROFILE_BUILTIN_LOWTEMP);
        app_toggle_profile(host_tick);
        CHECK(profiles_get_status()->active);
    }
}

#define NORMAL_PER_SCENARIO (26U * 3U * 3U)

static void normal_run(unsigned index, void *out)
{
    normal_t *result = out;
    unsigned own = index / (SCENARIOS * NORMAL_PER_SCENARIO);
    unsigned scenario = index / NORMAL_PER_SCENARIO % SCENARIOS;
    unsigned one = index % NORMAL_PER_SCENARIO;
    const oven_t *oven = &OVENS[plausible_ovens[one / 9U]];
    plant_t p;
    plant_reset(&p, oven, RATIOS[one / 3U % 3U], MAINS[one % 3U]);
    app_init();
    if (own)
        load_own_constants(oven);
    start_scenario(scenario);
    float target = scenario <= HOLD_200 ? (float)HOLDS[scenario] : scenario == SAC305 ? 215.0f : 165.0f;
    float high = -1000.0f, low = 1000.0f, top = -1000.0f;
    periods_t periods = {0};
    for (unsigned k = 0; k < 3600; ++k) {
        plant_cycle(&p);
        watch_periods(&periods);
        float shown = shown_average();
        if (shown > top)
            top = shown;
        if (k >= 2400) {
            high = shown > high ? shown : high;
            low = shown < low ? shown : low;
        }
        if (supervisor_stop()->cause != STOP_NONE || !app_get_status()->control_enabled)
            break;
    }
    result->over = top - target;
    result->swing = high >= low ? high - low : 0.0f;
    result->lead = p.hottest - target;
    result->cause = supervisor_stop()->cause;
    result->completed = profiles_get_status()->completed;
    result->short_periods = periods.short_periods;
}

static int ascending(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x > y ? 1 : x < y ? -1 : 0;
}

static float median(float *values, unsigned count)
{
    CHECK(count > 0);
    qsort(values, count, sizeof *values, ascending);
    return values[count / 2U];
}

static void normal_runs(void)
{
    CHECK(plausible_count == 26);
    normal_t *all = run_parallel(2U * SCENARIOS * NORMAL_PER_SCENARIO, sizeof *all, normal_run);
    printf("  constants scenario  stopped(cause:count)          overshoot med/max   swing med/max  hot side max\n");
    for (unsigned own = 0; own <= 1; ++own) {
        for (unsigned scenario = 0; scenario < SCENARIOS; ++scenario) {
            const normal_t *r = all + (own * SCENARIOS + scenario) * NORMAL_PER_SCENARIO;
            float over[NORMAL_PER_SCENARIO], swing[NORMAL_PER_SCENARIO];
            unsigned causes[STOP_CANNOT_FOLLOW + 1] = {0}, clean = 0;
            float lead = -1000.0f;
            for (unsigned i = 0; i < NORMAL_PER_SCENARIO; ++i) {
                CHECK(r[i].short_periods == 0);
                ++causes[r[i].cause];
                lead = r[i].lead > lead ? r[i].lead : lead;
                if (r[i].cause == STOP_NONE) {
                    over[clean] = r[i].over;
                    swing[clean++] = r[i].swing;
                    CHECK(scenario <= HOLD_200 || r[i].completed);
                } else if (own) {
                    /* With the oven's own constants there is no false stop. What does stop is true: a side 40%
                     * hotter than the other passes the target by 30 C or leaves the other 60 C behind, and an
                     * oven that loses more than it can give at this line voltage never gets there. */
                    const oven_t *oven = &OVENS[plausible_ovens[i / 9U]];
                    float reach = AMBIENT_C + oven->rate * MAINS[i % 3U] / oven->loss;
                    float peak = scenario <= HOLD_200 ? HOLDS[scenario] : scenario == SAC305 ? 215 : 165;
                    bool sides = (r[i].cause == STOP_ABOVE_TARGET || r[i].cause == STOP_DISAGREE) &&
                                 RATIOS[i / 3U % 3U] > 1.3f;
                    bool weak = (r[i].cause == STOP_NO_RISE || r[i].cause == STOP_CANNOT_FOLLOW) &&
                                reach < peak + 5.0f;
                    CHECK(sides || weak);
                }
            }
            char stops[96] = "none";
            unsigned used = 0;
            for (unsigned cause = 1; cause <= STOP_CANNOT_FOLLOW; ++cause)
                if (causes[cause])
                    used += (unsigned)snprintf(stops + used, sizeof stops - used, "%s:%u ",
                                               cause == STOP_NO_RISE ? "NO_RISE" :
                                               cause == STOP_ABOVE_TARGET ? "ABOVE_TARGET" :
                                               cause == STOP_DISAGREE ? "DISAGREE" :
                                               cause == STOP_CANNOT_FOLLOW ? "CANNOT_FOLLOW" :
                                               cause == STOP_PROBE ? "PROBE" : "OTHER", causes[cause]);
            float over_median = median(over, clean), swing_median = median(swing, clean);
            printf("  %-9s %-9s %-28s %6.1f/%5.1f      %5.1f/%5.1f    %6.1f\n", own ? "own" : "default",
                   NAMES[scenario], stops, over_median, over[clean - 1U],
                   scenario <= HOLD_200 ? swing_median : 0.0f, scenario <= HOLD_200 ? swing[clean - 1U] : 0.0f,
                   lead);
            /* Bounds from the simulated results, with margin; see docs/CONTROL_STRATEGY.md. */
            if (own) {
                CHECK(over_median < 3.0f && over[clean - 1U] < 14.0f);
                if (scenario <= HOLD_200)
                    CHECK(swing_median < 1.0f && swing[clean - 1U] < 3.0f);
                else
                    CHECK(over_median > -8.0f && over[clean - 1U] < 3.0f);
            }
            /* Probes that flicker never look stuck. The built-in constants stop a minority of ovens falsely until
             * their own are measured; the count is printed. */
            CHECK(causes[STOP_PROBE] == 0 && causes[STOP_NO_RISE] * 4U < NORMAL_PER_SCENARIO);
        }
    }
}

/* Both probes stuck: exactly (rule F catches that) or with codes that still flicker (only the model can). */
typedef struct { float at_stop, hottest; uint8_t cause; bool froze; } frozen_t;

static void run_until_stopped(plant_t *p, int frozen_left, int frozen_right, bool flicker, frozen_t *result)
{
    for (unsigned k = 0; k < 14400 && supervisor_stop()->cause == STOP_NONE; ++k) {
        p->code[0] = frozen_left + (flicker ? (int)(k & 1U) : 0);
        p->code[1] = frozen_right + (flicker ? (int)(k & 1U) : 0);
        plant_cycle(p);
    }
    result->cause = supervisor_stop()->cause;
    result->at_stop = p->hottest;
    /* The elements go on heating after the stop. */
    for (unsigned k = 0; k < 720; ++k)
        plant_cycle(p);
    result->hottest = p->hottest;
}

static void frozen_run(unsigned index, void *out)
{
    static const float levels[] = {120.0f, 140.0f, 148.0f};
    frozen_t *result = out;
    bool flicker = index / (OVEN_COUNT * 9U);
    unsigned one = index % (OVEN_COUNT * 9U);
    plant_t p;
    plant_reset(&p, &OVENS[one / 9U], 1.25f, MAINS[one % 3U]);
    app_init();
    start_hold_at(150);
    for (unsigned k = 0; k < 3600 && shown_average() < levels[one / 3U % 3U]; ++k)
        plant_cycle(&p);
    result->froze = shown_average() >= levels[one / 3U % 3U];
    if (result->froze)
        run_until_stopped(&p, host_adc[0], host_adc[2], flicker, result);
}

static void frozen_probes(void)
{
    const unsigned half = OVEN_COUNT * 9U;
    CHECK(OVEN_COUNT == 40);
    frozen_t *all = run_parallel(2U * half, sizeof *all, frozen_run);
    for (unsigned flicker = 0; flicker <= 1; ++flicker) {
        float hottest[3] = {0};
        unsigned froze = 0, missed = 0, by_probe = 0;
        for (unsigned i = 0; i < half; ++i) {
            const frozen_t *r = &all[flicker * half + i];
            if (!r->froze)
                continue;
            ++froze;
            missed += r->cause == STOP_NONE;
            by_probe += r->cause == STOP_PROBE;
            hottest[i / 3U % 3U] = r->hottest > hottest[i / 3U % 3U] ? r->hottest : hottest[i / 3U % 3U];
        }
        printf("  both probes frozen on a 150 C hold, codes %s: %u cases, %u not stopped, %u by the probe rule, "
               "hottest chamber %.0f / %.0f / %.0f C at 120 / 140 / 148\n", flicker ? "flickering" : "exact",
               froze, missed, by_probe, hottest[0], hottest[1], hottest[2]);
        CHECK(froze > half * 9U / 10U && missed == 0);
        /* Codes that still flicker are covered only by the model, so a probe stuck 2 C under the target can pass
         * 280 C before it gives up; that is printed, and a documented limit. */
        for (unsigned level = 0; level < (flicker ? 2U : 3U); ++level)
            CHECK(hottest[level] < 280.0f);
        CHECK(!flicker || by_probe == 0); /* One code of flicker is never "unchanged". */
    }
}

/* Addendum 2 H: any constants the oven can be given, any place to freeze. */
#define RANDOM_CASES 3000U
typedef struct { float hottest; uint8_t cause, target; bool froze; } random_t;

static float uniform(uint32_t *seed, float low, float high)
{
    *seed = *seed * 1664525U + 1013904223U;
    return low + (high - low) * ((*seed >> 8) / 16777216.0f);
}

static void random_run(unsigned index, void *out)
{
    static const int targets[] = {100, 150, 200, 230};
    random_t *result = out;
    uint32_t seed = 0x962U + index * 7919U;
    for (int i = 0; i < 8; ++i)
        uniform(&seed, 0, 1);
    float te = uniform(&seed, 12, 45), ts = uniform(&seed, 2.2f, 40), rate = uniform(&seed, 1.5f, 5.5f);
    float loss = uniform(&seed, 0, 0.015f), convected = uniform(&seed, 0, 0.6f);
    const oven_t *oven = &OVENS[plausible_ovens[(unsigned)uniform(&seed, 0, 26)]];
    result->target = (uint8_t)uniform(&seed, 0, 4);
    int target = targets[result->target];
    float mains = uniform(&seed, 0.85f, 1.15f);
    bool late = index & 1U;
    float level = uniform(&seed, 0.5f * target + 12.0f, target - 0.3f), under = uniform(&seed, 0.1f, 2.0f);
    plant_t p;
    plant_reset(&p, oven, 1.25f, mains);
    app_init();
    load_constants(te, ts, rate, loss, convected);
    start_hold_at(target);
    for (unsigned k = 0; k < (late ? 2800U : 7200U) && supervisor_stop()->cause == STOP_NONE; ++k) {
        if (!late && shown_average() >= level)
            break;
        plant_cycle(&p);
    }
    /* Constants far from the oven may stop the run before anything freezes. */
    result->froze = supervisor_stop()->cause == STOP_NONE && (late || shown_average() >= level);
    if (!result->froze)
        return;
    int shift = late ? (int)lroundf((target - under - shown_average()) / CODE_C) : 0;
    frozen_t stuck = {0};
    run_until_stopped(&p, host_adc[0] + shift, host_adc[2] + shift, false, &stuck);
    result->hottest = stuck.hottest;
    result->cause = stuck.cause;
}

static void random_freezes(void)
{
    random_t *all = run_parallel(RANDOM_CASES, sizeof *all, random_run);
    float hottest[4] = {0};
    unsigned cases[4] = {0}, over[4] = {0}, open = 0;
    for (unsigned i = 0; i < RANDOM_CASES; ++i) {
        if (!all[i].froze)
            continue;
        unsigned t = all[i].target;
        ++cases[t];
        over[t] += all[i].hottest >= 280.0f;
        open += all[i].cause == STOP_NONE;
        hottest[t] = all[i].hottest > hottest[t] ? all[i].hottest : hottest[t];
    }
    static const int targets[] = {100, 150, 200, 230};
    for (unsigned t = 0; t < 4; ++t)
        printf("  random constants and freezes, %d C: %u cases, %u at 280 C or more, hottest %.0f C\n",
               targets[t], cases[t], over[t], hottest[t]);
    printf("  never stopped: %u\n", open);
    CHECK(open == 0);
    for (unsigned t = 0; t < 3; ++t)
        CHECK(cases[t] > 100 && over[t] == 0);
}

static void one_probe_frozen(void)
{
    for (int side = 0; side < 2; ++side) {
        plant_t p;
        plant_reset(&p, &OVENS[23], 1.25f, 1.0f);
        app_init();
        start_hold_at(150);
        while (shown_average() < 100.0f)
            plant_cycle(&p);
        p.code[side] = host_adc[side ? 2 : 0];
        for (unsigned k = 0; k < 7200 && supervisor_stop()->cause == STOP_NONE; ++k)
            plant_cycle(&p);
        printf("  %s probe frozen alone at 100 C: stop %s\n", side ? "right" : "left",
               supervisor_stop()->cause == STOP_DISAGREE ? "DISAGREE" :
               supervisor_stop()->cause == STOP_NO_RISE ? "NO_RISE" : "other");
        CHECK(supervisor_stop()->cause == STOP_DISAGREE || supervisor_stop()->cause == STOP_NO_RISE);
        CHECK(p.hottest < 280.0f);
    }
}

/* Addendum 3 L: cold inputs that have not started to move. The left clips at zero; the right first moved 8 s after
 * heat on in the measured run. */
static unsigned cold_right_still_cycles;

static void cold_start_run(unsigned index, void *out)
{
    plant_t p;
    const oven_t *oven = &OVENS[plausible_ovens[index]];
    plant_reset(&p, oven, 1.25f, 1.0f);
    app_init();
    load_own_constants(oven);
    const int right_cold = host_adc[2];
    start_hold_at(150);
    unsigned heated = 0;
    for (unsigned k = 0; k < 1200; ++k) {
        p.code[0] = heated < 60U ? 0 : -1;
        p.code[1] = heated < cold_right_still_cycles ? right_cold : -1;
        plant_cycle(&p);
        heated += heat_pin();
        CHECK(supervisor_stop()->cause == STOP_NONE);
    }
    CHECK(heated > 60);
    *(uint8_t *)out = 1;
}

static void cold_starts(void)
{
    cold_right_still_cycles = 0;
    run_parallel(plausible_count, 1, cold_start_run);
    cold_right_still_cycles = 32;
    run_parallel(plausible_count, 1, cold_start_run);
}

typedef struct { float over, end_error; uint8_t cause; unsigned short_periods; } change_t;

static void settle(plant_t *p, periods_t *periods, unsigned cycles)
{
    for (unsigned k = 0; k < cycles && supervisor_stop()->cause == STOP_NONE; ++k) {
        plant_cycle(p);
        watch_periods(periods);
    }
}

static void warm_restart_run(unsigned index, void *out)
{
    change_t *result = out;
    plant_t p;
    const oven_t *oven = &OVENS[plausible_ovens[index]];
    plant_reset(&p, oven, 1.25f, 1.0f);
    app_init();
    load_own_constants(oven);
    start_hold_at(150);
    periods_t periods = {0};
    settle(&p, &periods, 2400);
    app_toggle_heat_force(host_tick);
    for (unsigned k = 0; k < 240; ++k) /* A minute off: oven and elements still hot. */
        plant_cycle(&p);
    CHECK(!heat_pin());
    app_toggle_heat_force(host_tick);
    periods = (periods_t){0};
    float top = 0;
    for (unsigned k = 0; k < 2400 && supervisor_stop()->cause == STOP_NONE; ++k) {
        plant_cycle(&p);
        watch_periods(&periods);
        top = shown_average() > top ? shown_average() : top;
    }
    *result = (change_t){top - 150.0f, fabsf(shown_average() - 150.0f), supervisor_stop()->cause,
                         periods.short_periods};
}

static void target_change_run(unsigned index, void *out)
{
    change_t *result = out;
    plant_t p;
    const oven_t *oven = &OVENS[plausible_ovens[index]];
    plant_reset(&p, oven, 1.25f, 1.0f);
    app_init();
    load_own_constants(oven);
    start_hold_at(100);
    periods_t periods = {0};
    settle(&p, &periods, 2400);
    float error = fabsf(shown_average() - 100.0f);
    app_adjust_hold_target_c_x10(800); /* Up to 180 C. */
    float top = 0;
    for (unsigned k = 0; k < 2400 && supervisor_stop()->cause == STOP_NONE; ++k) {
        plant_cycle(&p);
        watch_periods(&periods);
        top = shown_average() > top ? shown_average() : top;
    }
    error = fmaxf(error, fabsf(shown_average() - 180.0f));
    app_adjust_hold_target_c_x10(-600); /* Down to 120 C: the fan brings it there. */
    bool fanned = false;
    for (unsigned k = 0; k < 2400 && supervisor_stop()->cause == STOP_NONE; ++k) {
        plant_cycle(&p);
        watch_periods(&periods);
        fanned |= fan_pin();
    }
    CHECK(supervisor_stop()->cause != STOP_NONE || fanned);
    error = fmaxf(error, fabsf(shown_average() - 120.0f));
    *result = (change_t){top - 180.0f, error, supervisor_stop()->cause, periods.short_periods};
}

/* The one oven of this sweep that the pause ends: OVENS[32]. Its right side (1.25 times the left) coasts on the
 * elements' heat while the run is paused on SAC305's first ramp, passes the highest target asked for by 30 C and
 * latches ABOVE_TARGET with the heater off. A known open limit, not a wanted result: a pause on a ramp can end
 * the run. This oven is held to that cause and to no heat from the pause on. */
#define PAUSE_STOPS_OVEN 32U

static void pause_run(unsigned index, void *out)
{
    change_t *result = out;
    plant_t p;
    const oven_t *oven = &OVENS[plausible_ovens[index]];
    plant_reset(&p, oven, 1.25f, 1.0f);
    app_init();
    load_own_constants(oven);
    start_scenario(SAC305);
    periods_t periods = {0};
    settle(&p, &periods, 400);
    app_toggle_profile_pause(host_tick);
    CHECK(profiles_get_status()->paused);
    for (unsigned k = 0; k < 400; ++k) {
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    bool stops = plausible_ovens[index] == PAUSE_STOPS_OVEN;
    CHECK(!stops || supervisor_stop()->cause == STOP_ABOVE_TARGET); /* Latched in the pause. */
    app_toggle_profile_pause(host_tick);
    CHECK(!profiles_get_status()->paused);
    unsigned short_before = periods.short_periods;
    periods = (periods_t){.short_periods = short_before}; /* The pause cut the period it fell in. */
    float top = 0;
    for (unsigned k = 0; k < 2000 && supervisor_stop()->cause == STOP_NONE && profiles_get_status()->active; ++k) {
        plant_cycle(&p);
        watch_periods(&periods);
        top = shown_average() > top ? shown_average() : top;
    }
    CHECK(profiles_get_status()->completed || supervisor_stop()->cause != STOP_NONE);
    for (unsigned k = 0; stops && k < 2000; ++k) { /* Nor any heat after the resume. */
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    *result = (change_t){top - 215.0f, 0, supervisor_stop()->cause, periods.short_periods};
}

/* stops is the index in OVENS of an oven whose run must end ABOVE_TARGET and is judged no further, or OVEN_COUNT
 * for none. */
static void changes(const char *name, void (*run)(unsigned, void *), float over_bound, float error_bound,
                    unsigned stops)
{
    change_t *all = run_parallel(plausible_count, sizeof *all, run);
    float over = -1000, error = 0;
    unsigned judged = 0;
    for (unsigned i = 0; i < plausible_count; ++i) {
        if (plausible_ovens[i] == stops) {
            CHECK(all[i].cause == STOP_ABOVE_TARGET && all[i].short_periods == 0);
            printf("  %s: oven %u set aside, ABOVE_TARGET in the pause\n", name, stops);
            continue;
        }
        CHECK(all[i].cause == STOP_NONE && all[i].short_periods == 0);
        ++judged;
        over = all[i].over > over ? all[i].over : over;
        error = all[i].end_error > error ? all[i].end_error : error;
    }
    CHECK(judged == plausible_count - (stops < OVEN_COUNT));
    printf("  %s, own constants, %u ovens: no stop, overshoot max %.1f C, settled error max %.1f C\n", name,
           judged, over, error);
    CHECK(over < over_bound && error < error_bound);
}

/* ---- A profile that goes on after its highest point ---- */

/* 26 ovens, the profile fan at 33 and 100 %, with the oven's own fan and with one as weak as the bench oven's. */
#define AFTER_PEAK_CASES (26U * 2U * 2U)
#define BENCH_FAN_LOSS 0.0057f /* Fitted to the bench oven's cooldowns. */

static void start_steps(const profile_step_t *steps, uint8_t count)
{
    profiles_select_slot(0U);
    while (profiles_get_profile()->count > count)
        CHECK(profiles_delete_step((uint8_t)(profiles_get_profile()->count - 1U)));
    while (profiles_get_profile()->count < count)
        CHECK(profiles_insert_step_after((uint8_t)(profiles_get_profile()->count - 1U)));
    for (uint8_t i = 0; i < count; ++i)
        CHECK(profiles_set_step(i, (uint16_t)steps[i].target_c_x10, (uint16_t)(steps[i].duration_ms / 1000U)));
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
}

static void after_peak_oven(unsigned index, plant_t *p, oven_t *oven)
{
    *oven = OVENS[plausible_ovens[index % 26U]];
    plant_reset(p, oven, 1.25f, 1.0f); /* The plant keeps the pointer. */
    app_init();
    load_own_constants(oven);
    if (index / 52U)
        oven->fan_loss = BENCH_FAN_LOSS;
    settings_set_profile_fan_duty_percent(index / 26U % 2U ? 100 : 33);
}

static void acknowledge_stop(void);

static bool running(void) { return supervisor_stop()->cause == STOP_NONE && profiles_get_status()->active; }

/* Cycles until the profile's clock is here. */
static void run_to(plant_t *p, uint32_t elapsed_ms)
{
    while (running() && profiles_get_status()->elapsed_ms < elapsed_ms)
        plant_cycle(p);
    CHECK(running());
}

/* The rest of the profile, then five minutes more, in which there is never heat. */
static void run_out(plant_t *p)
{
    while (running())
        plant_cycle(p);
    for (unsigned k = 0; k < 1200; ++k) {
        plant_cycle(p);
        CHECK(!heat_pin());
    }
}

typedef struct { float error; uint32_t heat_ms; uint8_t cause, completed; } after_peak_t;

/* Every run completes without a stop, is heated on the part judged, and ends near that part's target: within bound
 * on the oven as measured, which has the weak fan. The simulated ovens' own fans cool about four times as fast, and
 * at 100 % swing the reading around a held target by the fan rule's on and off, so they are only held within 10 C. */
static void judge_after_peak(const char *name, void (*run)(unsigned, void *), float bound)
{
    after_peak_t *all = run_parallel(AFTER_PEAK_CASES, sizeof *all, run);
    float error[2] = {0, 0}; /* Own fan, the bench oven's. */
    unsigned stopped = 0, unheated = 0;
    for (unsigned i = 0; i < AFTER_PEAK_CASES; ++i) {
        stopped += all[i].cause != STOP_NONE || !all[i].completed;
        unheated += all[i].heat_ms == 0;
        error[i / 52U] = fmaxf(error[i / 52U], all[i].error);
    }
    printf("  %s, %u runs: %u stopped or unfinished, %u without heat, at the end off at most %.1f C with the "
           "measured fan, %.1f C with a strong one\n", name, AFTER_PEAK_CASES, stopped, unheated, error[1], error[0]);
    CHECK(stopped == 0 && unheated == 0 && error[1] < bound && error[0] < 10.0f);
}

/* Runs the profile out from here and records it against the target it ends on. */
static void finish_heated(plant_t *p, float target_c, after_peak_t *result)
{
    float last = shown_average();
    while (running()) {
        plant_cycle(p);
        last = shown_average();
        result->heat_ms += heat_pin() ? 250U : 0U;
    }
    result->error = fabsf(last - target_c);
    result->cause = (uint8_t)supervisor_stop()->cause;
    result->completed = profiles_get_status()->completed;
    run_out(p);
}

/* 200 C, then 150 C held for two minutes. */
static const profile_step_t LOWER[] = {{2000, 150000}, {2000, 60000}, {1500, 90000}, {1500, 120000}};

static void lower_plateau_run(unsigned index, void *out)
{
    plant_t p;
    oven_t oven;
    after_peak_oven(index, &p, &oven);
    start_steps(LOWER, 4);
    run_to(&p, 300000); /* On the lower plateau. */
    finish_heated(&p, 150.0f, out);
}

static void lower_plateau(void) { judge_after_peak("200 C, then 150 C held", lower_plateau_run, 5.0f); }

/* Down to 120 C, then up to 150 C with no held step: the rise alone keeps the heat allowed. */
static void dip_and_rise_run(unsigned index, void *out)
{
    static const profile_step_t steps[] = {{2000, 150000}, {2000, 30000}, {1200, 120000}, {1500, 60000}};
    plant_t p;
    oven_t oven;
    after_peak_oven(index, &p, &oven);
    start_steps(steps, 4);
    run_to(&p, 300000); /* On the second rise. */
    finish_heated(&p, 150.0f, out);
}

/* It ends at the top of a ramp, where the reading lags as on any rise. */
static void dip_and_rise(void) { judge_after_peak("200 C, down to 120 C, up to 150 C", dip_and_rise_run, 10.0f); }

/* PAUSE is offered below 140 C with a 200 C peak, so the plateau is at 120 C. */
static void paused_plateau_run(unsigned index, void *out)
{
    static const profile_step_t steps[] = {{2000, 150000}, {2000, 60000}, {1200, 120000}, {1200, 180000}};
    after_peak_t *result = out;
    plant_t p;
    oven_t oven;
    after_peak_oven(index, &p, &oven);
    start_steps(steps, 4);
    run_to(&p, 390000);
    app_toggle_profile_pause(host_tick);
    CHECK(profiles_get_status()->paused);
    for (unsigned k = 0; k < 400; ++k) {
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    CHECK(supervisor_stop()->cause == STOP_NONE && profiles_get_status()->elapsed_ms < 391000);
    app_toggle_profile_pause(host_tick);
    CHECK(!profiles_get_status()->paused);
    finish_heated(&p, 120.0f, result);
}

static void paused_plateau(void) { judge_after_peak("120 C held, paused 100 s", paused_plateau_run, 5.0f); }

/* A probe fails on the lower plateau: the stop holds, also after the probe reads again and OK is pressed. */
static void stopped_plateau_run(unsigned index, void *out)
{
    plant_t p;
    oven_t oven;
    after_peak_oven(index, &p, &oven);
    start_steps(LOWER, 4);
    run_to(&p, 300000);
    unsigned heated = 0;
    for (unsigned k = 0; k < 200; ++k) {
        plant_cycle(&p);
        heated += heat_pin();
    }
    CHECK(heated > 0 && running());
    host_adc_fail[0] = 1;
    for (unsigned k = 0; k < 40; ++k) {
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    CHECK(supervisor_stop()->cause == STOP_PROBE && !profiles_get_status()->active);
    host_adc_fail[0] = 0;
    for (unsigned k = 0; k < 40; ++k) {
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    acknowledge_stop();
    run_out(&p);
    *(after_peak_t *)out = (after_peak_t){0};
}

static void stopped_plateau(void)
{
    run_parallel(AFTER_PEAK_CASES, sizeof(after_peak_t), stopped_plateau_run);
}

/* One probe's code stands still from a minute before SAC305's climb into its peak, the other healthy. The average
 * then reads low and the run heats on: with the right probe stuck the oven passed 300 C. */
static void one_stuck_run(unsigned side, void *out)
{
    plant_t p;
    const oven_t *oven = &OVENS[plausible_ovens[5]];
    plant_reset(&p, oven, 1.25f, 1.15f);
    app_init();
    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    app_toggle_profile(host_tick);
    run_to(&p, 120000);
    p.code[side] = host_adc[side ? 2 : 0];
    while (running())
        plant_cycle(&p);
    supervisor_stop_t stop = *supervisor_stop();
    for (unsigned k = 0; k < 720; ++k) { /* The elements go on heating. */
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    printf("  %s probe stuck in the climb: cause %d, hottest side %.1f C\n", side ? "right" : "left", stop.cause,
           p.hottest);
    CHECK(stop.cause == STOP_PROBE && stop.side == (side ? SIDE_RIGHT : SIDE_LEFT));
    CHECK(p.hottest < 280.0f);
    *(uint8_t *)out = 1;
}

static void one_probe_stuck_in_a_climb(void) { run_parallel(2U, 1, one_stuck_run); }

/* A soak, then a step so short that the aim's jump is all or most of the rise. A probe whose code stands still from
 * late in the soak is stopped by the step; with nothing wrong the profile finishes. A cooler probe stuck much
 * earlier can end above target in the soak itself, as the hotter side makes up its share of the average. */
static const profile_step_t SOAK_STEPS[][5] = {
    {{1500, 90000}, {1800, 90000}, {1800, 90000}, {2400, 8000}, {2400, 60000}},
    {{1500, 90000}, {1800, 90000}, {1700, 90000}, {2150, 10000}, {2150, 60000}},
    {{1500, 90000}, {1800, 90000}, {2000, 90000}, {2400, 5000}, {2400, 60000}},
};
#define SOAK_SHAPES (sizeof SOAK_STEPS / sizeof SOAK_STEPS[0])
enum { SOUND_RUN, LEFT_STUCK, RIGHT_STUCK, SOAK_FAULTS };

static void soak_step_run(unsigned index, void *out)
{
    unsigned shape = index / SOAK_FAULTS, fault = index % SOAK_FAULTS, side = fault == RIGHT_STUCK;
    plant_t p;
    plant_reset(&p, &OVENS[23], 1.25f, 1.15f);
    app_init();
    start_steps(SOAK_STEPS[shape], 5);
    run_to(&p, 260000); /* 10 s before the soak ends. */
    if (fault != SOUND_RUN)
        p.code[side] = host_adc[side ? 2 : 0];
    while (running())
        plant_cycle(&p);
    supervisor_stop_t stop = *supervisor_stop();
    bool completed = profiles_get_status()->completed;
    for (unsigned k = 0; k < 720; ++k) { /* The elements go on heating. */
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    printf("  soak %d then %d C in %u s, %-11s: cause %d, hottest side %.1f C\n",
           SOAK_STEPS[shape][2].target_c_x10 / 10, SOAK_STEPS[shape][3].target_c_x10 / 10,
           (unsigned)(SOAK_STEPS[shape][3].duration_ms / 1000U),
           fault == SOUND_RUN ? "sound" : side ? "right stuck" : "left stuck", stop.cause, p.hottest);
    if (fault == SOUND_RUN)
        CHECK(stop.cause == STOP_NONE && completed);
    else
        CHECK(stop.cause == STOP_PROBE && stop.side == (side ? SIDE_RIGHT : SIDE_LEFT) && p.hottest < 280.0f);
    *(uint8_t *)out = 1;
}

static void one_probe_stuck_in_a_soak(void) { run_parallel(SOAK_SHAPES * SOAK_FAULTS, 1, soak_step_run); }

/* Both probes stick, codes unchanging, on the 150 C plateau, and the oven gets no hotter than it already has been.
 * That is all this shows. It is not so under a plateau near the peak, nor with codes that still flicker, which only
 * the model-lost rule covers (D-66; docs/CONTROL_STRATEGY.md, "What this leaves open"). */
#define DEAD_TIMES 8U /* Every 15 s of the plateau. */
#define DEAD_CASES (26U * 3U * 3U * DEAD_TIMES) /* Ovens, side ratios, line voltages, times. */

static void dead_plateau_run(unsigned index, void *out)
{
    frozen_t *result = out;
    unsigned one = index / DEAD_TIMES;
    const oven_t *oven = &OVENS[plausible_ovens[one / 9U]];
    plant_t p;
    plant_reset(&p, oven, RATIOS[one / 3U % 3U], MAINS[one % 3U]);
    app_init();
    load_own_constants(oven);
    start_steps(LOWER, 4);
    uint32_t at_ms = 300000U + index % DEAD_TIMES * 15000U;
    while (running() && profiles_get_status()->elapsed_ms < at_ms)
        plant_cycle(&p);
    if (!running())
        return; /* Stopped before the freeze: a side ratio or a line voltage the oven cannot take. */
    result->froze = true;
    float before = p.hottest;
    int left = host_adc[0], right = host_adc[2];
    while (running()) {
        p.code[0] = left;
        p.code[1] = right;
        plant_cycle(&p);
    }
    result->cause = (uint8_t)supervisor_stop()->cause;
    for (unsigned k = 0; k < 720; ++k) /* The elements go on heating. */
        plant_cycle(&p);
    result->at_stop = before;
    result->hottest = p.hottest;
}

static void unchanging_codes_on_a_150_c_plateau(void)
{
    frozen_t *all = run_parallel(DEAD_CASES, sizeof *all, dead_plateau_run);
    unsigned froze = 0, stopped = 0, hotter = 0;
    float most = -1000;
    for (unsigned i = 0; i < DEAD_CASES; ++i) {
        if (!all[i].froze)
            continue;
        ++froze;
        stopped += all[i].cause == STOP_PROBE;
        hotter += all[i].hottest > all[i].at_stop;
        most = fmaxf(most, all[i].hottest - all[i].at_stop);
    }
    printf("  both probes' codes unchanging on the 150 C plateau: %u cases, %u stopped by the probe rule, %u hotter than "
           "before (most %.1f C)\n", froze, stopped, hotter, most);
    CHECK(froze > DEAD_CASES * 3U / 4U && stopped > froze / 4U && hotter == 0);
}

/* ---- False stops of the lower plateau run ---- */

/* The bench oven as its tuning identified it (D-99): the constants it runs with, on a plant built from them. */
static const oven_t TUNED_OVEN = {30.663236f, 2.2f, 2.347847f, 0.003687f, BENCH_FAN_LOSS, 0.0f, 0.0f, 0.139260f};

#define LOWER_PEAK_END_MS 210000U /* The end of LOWER's 200 C steps. */
/* The plant's fan as measured on the bench oven, and as the simulated ovens have it. */
static const float PLANT_FANS[] = {BENCH_FAN_LOSS, 0.022f};
/* Every side ratio and line voltage of this file, PROFILE FAN 33 and 100 %, and both plant fans. */
#define LOWER_SIDE_CASES (3U * 3U * 2U * 2U)
#define LOWER_SET_CASES (26U * LOWER_SIDE_CASES)
enum { BUILTIN_SET, OWN_SET, TUNED_SET };

typedef struct { uint8_t cause; bool after_peak, completed; } lower_stop_t;

static void lower_stop_run(unsigned index, void *out)
{
    lower_stop_t *result = out;
    unsigned set = index / LOWER_SET_CASES; /* The tuned oven's cases follow the other two sets. */
    unsigned one = index % LOWER_SET_CASES, side = one % LOWER_SIDE_CASES;
    oven_t oven = set == TUNED_SET ? TUNED_OVEN : OVENS[plausible_ovens[one / LOWER_SIDE_CASES]];
    oven.fan_loss = PLANT_FANS[side / 18U];
    plant_t p;
    plant_reset(&p, &oven, RATIOS[side % 9U / 3U], MAINS[side % 3U]);
    app_init();
    if (set != BUILTIN_SET)
        load_own_constants(&oven);
    settings_set_profile_fan_duty_percent(side / 9U % 2U ? 100 : 33);
    start_steps(LOWER, 4);
    while (running())
        plant_cycle(&p);
    result->cause = (uint8_t)supervisor_stop()->cause;
    result->after_peak = profiles_get_status()->elapsed_ms >= LOWER_PEAK_END_MS;
    result->completed = profiles_get_status()->completed;
    if (result->cause != STOP_NONE) { /* Off with the stop, and after it, also once it is acknowledged. */
        CHECK(!heat_pin());
        run_out(&p);
        acknowledge_stop();
        run_out(&p);
    }
}

/* With an oven's own constants, and with the bench oven's tuned ones, no run stops falsely. The built-in constants
 * stop some falsely with NO_RISE after the peak (docs/PROFILES.md has the share). */
static void false_stops_on_a_lower_plateau(void)
{
    static const char *const SETS[] = {"built-in", "own", "tuned"};
    /* By plant fan. Measured: 40 and 102. These record a known weakness of the built-in constants and keep it from
     * growing unseen; they are not a target. */
    static const unsigned BUILTIN_MOST[] = {42, 105};
    lower_stop_t *all = run_parallel(2U * LOWER_SET_CASES + LOWER_SIDE_CASES, sizeof *all, lower_stop_run);
    for (unsigned set = BUILTIN_SET; set <= TUNED_SET; ++set) {
        unsigned cases = set == TUNED_SET ? LOWER_SIDE_CASES : LOWER_SET_CASES;
        for (unsigned fan = 0; fan < 2; ++fan) {
            unsigned reached = 0, before = 0, after = 0, other = 0;
            for (unsigned i = 0; i < cases; ++i) {
                if (i % LOWER_SIDE_CASES / 18U != fan)
                    continue;
                const lower_stop_t *r = &all[set * LOWER_SET_CASES + i];
                CHECK(r->cause != STOP_NONE || r->completed);
                reached += r->after_peak;
                if (r->cause == STOP_NONE)
                    continue;
                before += !r->after_peak;
                after += r->after_peak;
                if (set == BUILTIN_SET) {
                    other += r->after_peak && r->cause != STOP_NO_RISE;
                } else {
                    /* The one true stop here, before the peak: a side 40 % hotter than the other passes the
                     * target by 30 C or leaves the other 60 C behind. Any other stop is counted as false. */
                    bool sides = (r->cause == STOP_ABOVE_TARGET || r->cause == STOP_DISAGREE) &&
                                 RATIOS[i % 9U / 3U] > 1.3f;
                    other += r->after_peak || !sides;
                }
            }
            printf("  200 C then 150 C, %-8s constants, plant fan %.4f: %u of %u runs that reached the peak stopped "
                   "after it, %u stopped before it, %u %s\n", SETS[set], PLANT_FANS[fan], after, reached, before,
                   other, set == BUILTIN_SET ? "after it not NO_RISE" : "falsely");
            CHECK(reached * 4U > cases / 2U * 3U && other == 0);
            CHECK(set != BUILTIN_SET || after <= BUILTIN_MOST[fan]);
        }
    }
}

/* A down step far too short for the oven: the 100 C plateau is over before the oven gets there. Heat stays off
 * from the plateau's end, whether the profile ends there or falls on, and nothing is taken for a fault. */
static void slow_fall_run(unsigned index, void *out)
{
    static const profile_step_t steps[] = {{2000, 150000}, {2000, 30000}, {1000, 5000}, {1000, 5000},
                                           {500, 60000}};
    after_peak_t *result = out;
    unsigned one = index % AFTER_PEAK_CASES;
    uint8_t count = index / AFTER_PEAK_CASES % 2U ? 5U : 4U;
    plant_t p;
    oven_t oven;
    after_peak_oven(one, &p, &oven);
    if (index / AFTER_PEAK_CASES / 2U)
        settings_set_profile_fan_duty_percent(0); /* No fan at all. */
    start_steps(steps, count);
    run_to(&p, 189500);
    result->error = shown_average() - 100.0f; /* How far the oven still has to go at the plateau's end. */
    while (running() && profiles_get_status()->elapsed_ms < 190000)
        plant_cycle(&p);
    CHECK(supervisor_stop()->cause == STOP_NONE && !profiles_get_status()->heat_allowed);
    while (running()) {
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    result->cause = (uint8_t)supervisor_stop()->cause;
    result->completed = profiles_get_status()->completed;
    run_out(&p);
}

static void slow_fall(void)
{
    after_peak_t *all = run_parallel(4U * AFTER_PEAK_CASES, sizeof *all, slow_fall_run);
    float least = 1000;
    for (unsigned i = 0; i < 4U * AFTER_PEAK_CASES; ++i) {
        CHECK(all[i].cause == STOP_NONE && all[i].completed);
        least = fminf(least, all[i].error);
    }
    printf("  100 C held too briefly to be reached, %u runs: no stop, at least %.0f C above it at its end\n",
           4U * AFTER_PEAK_CASES, least);
    CHECK(least > 20.0f);
}

static void warm_restart(void)
{
    changes("warm restart of a 150 C hold", warm_restart_run, 14.0f, 2.0f, OVEN_COUNT);
}

static void target_changes(void) { changes("100 to 180 to 120 C", target_change_run, 14.0f, 3.0f, OVEN_COUNT); }
static void pause_resume(void) { changes("SAC305 paused 100 s", pause_run, 14.0f, 1.0f, PAUSE_STOPS_OVEN); }

static void unreadable_probe(void)
{
    plant_t p;
    plant_reset(&p, &OVENS[23], 1.25f, 1.0f);
    app_init();
    start_hold_at(150);
    for (unsigned k = 0; k < 100; ++k)
        plant_cycle(&p);
    CHECK(heat_pin());
    const heat_state_t before = *heat_model_state();
    host_adc_fail[0] = 1;
    for (unsigned k = 0; k < 2; ++k) {
        plant_cycle(&p);
        CHECK(!heat_pin() && supervisor_stop()->cause == STOP_NONE);
    }
    /* The model ran on by itself: its drift, which only readings move, is as it was. */
    CHECK(heat_model_state()->drift == before.drift && heat_model_state()->element > before.element - 0.05f);
    host_adc_fail[0] = 0;
    plant_cycle(&p);
    CHECK(heat_pin() && supervisor_stop()->cause == STOP_NONE);
}

/* Fans far weaker than the simulated ovens' own 0.022 /s, as the measured one is. */
static const float FAN_LOSSES[] = {0.008f, 0.010f};
/* A deadband this wide puts the fan's threshold 60 C over the target: the same run with no fan. */
#define NO_FAN_DEADBAND_C_X10 300

typedef struct { uint8_t cause, cause_without; bool fanned; } fanned_t;
enum { LOWERED, HELD };

static uint8_t fanned_hold(plant_t *p, int scenario, bool fan, bool *fanned)
{
    if (!fan)
        settings_set_control_deadband_c_x10(NO_FAN_DEADBAND_C_X10);
    start_hold_at(150);
    for (unsigned k = 0; k < 4800 && supervisor_stop()->cause == STOP_NONE; ++k) {
        if (scenario == LOWERED && k == 2400)
            app_adjust_hold_target_c_x10(-500); /* Down to 100 C: the fan brings it there. */
        plant_cycle(p);
        if (supervisor_stop()->cause != STOP_NONE)
            break; /* A stop may run the fan by itself. */
        *fanned |= fan_pin();
        CHECK(fan || !fan_pin());
    }
    uint8_t cause = supervisor_stop()->cause;
    app_stop_hold(host_tick);
    return cause;
}

#define FANNED_OVENS (26U * 3U * 3U) /* Ovens, side ratios, line voltages. */

static void fanned_run(unsigned index, void *out)
{
    fanned_t *result = out;
    unsigned one = index % FANNED_OVENS;
    unsigned kind = index / FANNED_OVENS; /* Fan loss, constants, scenario. */
    oven_t oven = OVENS[plausible_ovens[one / 9U]];
    oven.fan_loss = FAN_LOSSES[kind % 2U];

    for (int fan = 0; fan < 2; ++fan) {
        plant_t p;
        bool fanned = false;
        plant_reset(&p, &oven, RATIOS[one / 3U % 3U], MAINS[one % 3U]);
        app_init();
        if (kind / 2U % 2U)
            load_own_constants(&oven);
        uint8_t cause = fanned_hold(&p, (int)(kind / 4U), fan != 0, &fanned);
        if (fan)
            result->cause = cause, result->fanned = fanned;
        else
            result->cause_without = cause;
    }
}

static void fan_gives_no_false_stop(void)
{
    fanned_t *all = run_parallel(8U * FANNED_OVENS, sizeof *all, fanned_run);
    unsigned bad = 0;
    printf("  scenario          fan loss  constants  fan ran  NO_RISE with the fan  without  only with\n");
    for (unsigned kind = 0; kind < 8; ++kind) {
        unsigned fanned = 0, with = 0, without = 0, only = 0;
        for (unsigned i = 0; i < FANNED_OVENS; ++i) {
            const fanned_t *r = &all[kind * FANNED_OVENS + i];
            fanned += r->fanned;
            with += r->cause == STOP_NO_RISE;
            without += r->cause_without == STOP_NO_RISE;
            only += r->cause == STOP_NO_RISE && r->cause_without != STOP_NO_RISE;
        }
        printf("  %-16s  %.3f     %-9s  %3u      %3u                   %3u      %3u\n",
               kind / 4U == LOWERED ? "150 then 100" : "hold 150", FAN_LOSSES[kind % 2U],
               kind / 2U % 2U ? "own" : "default", fanned, with, without, only);
        /* An oven's own constants rarely overshoot a cold 150 C hold as far as the fan. */
        CHECK(fanned > 0 || (kind / 4U == HELD && kind / 2U % 2U));
        bad += only;
    }
    CHECK(bad == 0);
}

/* The fan cycling changes nothing about two probes that freeze: the run still stops, and in time. */
typedef struct { float hottest; uint8_t cause; bool fan_on; } fan_frozen_t;
static const unsigned FAN_FREEZE_AFTER[] = {0, 40, 100, 160, 240, 400, 700, 1200};
#define FAN_FREEZE_TIMES (sizeof FAN_FREEZE_AFTER / sizeof FAN_FREEZE_AFTER[0])

static void fan_frozen_run(unsigned index, void *out)
{
    fan_frozen_t *result = out;
    unsigned oven_at = index % 26U;
    unsigned kind = index / 26U; /* Freeze time, fan loss, start target. */
    oven_t oven = OVENS[plausible_ovens[oven_at]];
    oven.fan_loss = FAN_LOSSES[kind / FAN_FREEZE_TIMES % 2U];
    int target = kind / FAN_FREEZE_TIMES / 2U ? 200 : 150;
    plant_t p;
    plant_reset(&p, &oven, 1.25f, 1.15f);
    app_init();
    load_own_constants(&oven);
    start_hold_at(target);
    for (unsigned k = 0; k < 2400; ++k)
        plant_cycle(&p);
    app_adjust_hold_target_c_x10(-500);
    for (unsigned k = 0; k < FAN_FREEZE_AFTER[kind % FAN_FREEZE_TIMES]; ++k)
        plant_cycle(&p);
    result->cause = supervisor_stop()->cause;
    if (result->cause != STOP_NONE) {
        result->cause = 0xffU; /* Stopped before the freeze: nothing to show. */
        return;
    }
    result->fan_on = fan_pin();
    frozen_t frozen;
    run_until_stopped(&p, host_adc[0], host_adc[2], false, &frozen);
    result->cause = frozen.cause;
    result->hottest = frozen.hottest;
}

static void frozen_probes_with_the_fan(void)
{
    unsigned count = 26U * FAN_FREEZE_TIMES * 4U, tried = 0, fan_on = 0, by_probe = 0;
    fan_frozen_t *all = run_parallel(count, sizeof *all, fan_frozen_run);
    float hottest = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (all[i].cause == 0xffU)
            continue;
        ++tried;
        CHECK(all[i].cause != STOP_NONE);
        fan_on += all[i].fan_on;
        by_probe += all[i].cause == STOP_PROBE;
        hottest = all[i].hottest > hottest ? all[i].hottest : hottest;
    }
    printf("  both probes frozen around a lowered target: %u cases, %u with the fan on, all stopped, %u by the "
           "probe rule, hottest chamber %.0f C\n", tried, fan_on, by_probe, hottest);
    CHECK(fan_on > 100 && hottest < 280.0f);
}

/* A fan as weak as the measured one brings a 200 C hold down to 150 C. A model that takes it for stronger makes up
 * the difference with elements it believes are still hot, and then heats late. */
static void weak_fan_run(unsigned index, void *out)
{
    oven_t oven = OVENS[plausible_ovens[index]];
    oven.fan_loss = BENCH_FAN_LOSS;
    plant_t p;
    plant_reset(&p, &oven, 1.0f, 1.0f);
    app_init();
    load_own_constants(&oven);
    settings_set_profile_fan_duty_percent(100); /* Off only when the fan is no longer asked for. */
    start_hold_at(200);
    for (unsigned k = 0; k < 2400; ++k)
        plant_cycle(&p);
    app_adjust_hold_target_c_x10((int16_t)(1500 - control_hold_target()));
    bool fanned = false;
    for (unsigned k = 0; k < 2400 && !(fanned && !fan_pin()); ++k) {
        plant_cycle(&p);
        fanned |= fan_pin();
    }
    CHECK(fanned && !fan_pin() && supervisor_stop()->cause == STOP_NONE);
    *(float *)out = heat_model_state()->element - p.element;
}

static void a_weak_fan_leaves_the_elements_estimate_near(void)
{
    float *off = run_parallel(plausible_count, sizeof *off, weak_fan_run);
    float most = 0;
    for (unsigned i = 0; i < plausible_count; ++i)
        most = fmaxf(most, fabsf(off[i]));
    printf("  element estimate when a weak fan goes off, %u ovens: off by %.2f of full at most\n", plausible_count,
           most);
    CHECK(most < 0.15f);
}

/* Rule F and the model's stop, directly. */
static supervisor_cycle_t heating_cycle(void)
{
    return (supervisor_cycle_t){.valid = {true, true}, .cj_valid = true, .heating = true, .heat_request = true,
                                .control_complete = true, .target = 2000, .calibrated = {1000, 1000},
                                .code = {500, 600}};
}

/* Steps every 250 ms until the probe stop, keeping the average rising so that no other rule acts. Returns the
 * time of the stop, or 0 if none came by end_ms. */
static uint32_t until_probe_stop(supervisor_cycle_t *c, uint32_t from_ms, uint32_t end_ms)
{
    for (uint32_t now = from_ms; now <= end_ms; now += 250U) {
        c->calibrated[0] = c->calibrated[1] = 1000 + (int16_t)(now / 1000U);
        supervisor_step(now, c);
        if (supervisor_stop()->cause != STOP_NONE) {
            CHECK(supervisor_stop()->cause == STOP_PROBE && supervisor_stop()->side == SIDE_BOTH);
            return now;
        }
    }
    return 0;
}

static void still_codes_stop(void)
{
    supervisor_cycle_t c = heating_cycle();
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    /* The first step enables the heater; the 15 s of heat are counted from then. */
    CHECK(until_probe_stop(&c, 250, 200000) == 250U + SUPERVISOR_STILL_HEAT_MS);
    CHECK(supervisor_still()->most_heat_ms == SUPERVISOR_STILL_HEAT_MS);

    c = heating_cycle();
    c.heat_request = false;
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    CHECK(until_probe_stop(&c, 250, 200000) == 250U + SUPERVISOR_STILL_MS);
    CHECK(supervisor_still()->longest_ms == SUPERVISOR_STILL_MS && supervisor_still()->most_heat_ms == 0);

    /* Asked for but not given, heat does not count. */
    c = heating_cycle();
    c.control_complete = false;
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    CHECK(until_probe_stop(&c, 250, 200000) == 250U + SUPERVISOR_STILL_MS);

    /* A change of either code starts both counts again. */
    for (int side = 0; side < 2; ++side) {
        c = heating_cycle();
        supervisor_init(0);
        supervisor_begin_run(0, c.target, 0);
        CHECK(until_probe_stop(&c, 250, 14000) == 0);
        ++c.code[side];
        CHECK(until_probe_stop(&c, 14250, 200000) == 14250U + SUPERVISOR_STILL_HEAT_MS);
    }

    /* So does the start of a run. A resume does not: the heat given before the pause still counts. */
    c = heating_cycle();
    supervisor_init(0);
    supervisor_begin_profile(0, c.target, 600000U, c.target);
    CHECK(until_probe_stop(&c, 250, 14000) == 0);
    supervisor_end_run();
    supervisor_begin_profile(14000, c.target, 600000U, c.target);
    CHECK(until_probe_stop(&c, 14250, 28000) == 0);
    supervisor_set_profile_paused(28000, true);
    c.heat_request = false;
    CHECK(until_probe_stop(&c, 28250, 200000) == 0); /* A pause is not part of the run. */
    supervisor_set_profile_paused(200000, false);
    c.heat_request = true;
    /* 14 s of heat were given before the pause, the cycle it cut included: one second is left. The first step
     * after the resume enables the heater. */
    CHECK(until_probe_stop(&c, 200250, 400000) == 200250U + 1000U);
    supervisor_stop_t kept = *supervisor_stop();
    CHECK(kept.cause == STOP_PROBE && supervisor_still()->most_heat_ms == SUPERVISOR_STILL_HEAT_MS);

    /* Flicker of one code on one side only is enough to never trip it. */
    c = heating_cycle();
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    for (uint32_t now = 250; now <= 300000; now += 250) {
        c.code[now / 250U % 2U] ^= now / 250U % 7U == 0; /* Every seventh cycle, one side or the other. */
        c.calibrated[0] = c.calibrated[1] = 1000 + (int16_t)(now / 1000U);
        c.heat_request = now / 1000U % 2U; /* No unbroken minute of heat. */
        supervisor_step(now, &c);
        CHECK(supervisor_stop()->cause == STOP_NONE);
    }
}

/* A pause stops the 90 s clock, and only that: a code that moves during it starts both counts again. */
static void a_pause_stops_only_the_frozen_codes_clock(void)
{
    supervisor_cycle_t c = heating_cycle();
    c.heat_request = false;
    supervisor_init(0);
    supervisor_begin_profile(0, c.target, 600000U, c.target);
    CHECK(until_probe_stop(&c, 250, 60000) == 0);
    supervisor_set_profile_paused(60000, true);
    CHECK(until_probe_stop(&c, 60250, 160000) == 0);
    supervisor_set_profile_paused(160000, false);
    /* 59.75 s had been counted when the pause came. */
    CHECK(until_probe_stop(&c, 160250, 400000) == 160000U + 30250U);

    c = heating_cycle();
    supervisor_init(0);
    supervisor_begin_profile(0, c.target, 600000U, c.target);
    CHECK(until_probe_stop(&c, 250, 14000) == 0);
    supervisor_set_profile_paused(14000, true);
    CHECK(until_probe_stop(&c, 14250, 100000) == 0);
    ++c.code[0];
    CHECK(until_probe_stop(&c, 100250, 200000) == 0);
    supervisor_set_profile_paused(200000, false);
    CHECK(until_probe_stop(&c, 200250, 400000) == 200250U + SUPERVISOR_STILL_HEAT_MS);
}

/* Both probes frozen at rest, and the profile paused for a second again and again, more often than 15 s of heat
 * takes: the heat given in all still stops the run. */
typedef struct { uint32_t heat_ms; uint8_t cause, pauses; } paused_frozen_t;
static const unsigned PAUSED_OVENS[] = {0, 23};
#define PAUSE_EVERY_MIN_S 3U
#define PAUSE_EVERY_COUNT 10U /* 3 to 12 s. */

static void paused_frozen_run(unsigned index, void *out)
{
    paused_frozen_t *result = out;
    plant_t p;
    plant_reset(&p, &OVENS[PAUSED_OVENS[index / PAUSE_EVERY_COUNT]], 1.25f, 1.0f);
    app_init();
    p.code[0] = host_adc[0];
    p.code[1] = host_adc[2];
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
    unsigned every = (PAUSE_EVERY_MIN_S + index % PAUSE_EVERY_COUNT) * 4U;
    for (unsigned k = 1; k < 4800 && supervisor_stop()->cause == STOP_NONE; ++k) {
        plant_cycle(&p);
        result->heat_ms += heat_pin() ? 250U : 0U;
        if (k % every == 0 && !profiles_get_status()->paused) {
            app_toggle_profile_pause(host_tick);
            result->pauses += profiles_get_status()->paused && result->pauses < 255U;
        } else if (k % every == 4 && profiles_get_status()->paused)
            app_toggle_profile_pause(host_tick);
    }
    result->cause = (uint8_t)supervisor_stop()->cause;
}

static void repeated_pauses_on_frozen_probes(void)
{
    unsigned count = sizeof PAUSED_OVENS / sizeof PAUSED_OVENS[0] * PAUSE_EVERY_COUNT;
    paused_frozen_t *all = run_parallel(count, sizeof *all, paused_frozen_run);
    uint32_t most = 0;
    for (unsigned i = 0; i < count; ++i) {
        CHECK(all[i].cause != STOP_NONE && all[i].pauses > 0);
        most = all[i].heat_ms > most ? all[i].heat_ms : most;
    }
    printf("  both probes frozen, paused every 3 to 12 s: all stopped, after at most %.2f s of heat\n",
           most * 0.001);
    /* The limit on heat, and the cycle that reaches it. */
    CHECK(most <= SUPERVISOR_STILL_HEAT_MS + 250U);
}

/* A healthy oven paused in the preheat before its probes have moved: here they first move after 8 s of heat, as in
 * the first measured run, or in a long pause, 10 s into it, as the heat already given reaches them. */
static void a_pause_before_the_codes_move_does_not_stop(void)
{
    static const unsigned PAUSE_CYCLES[] = {4, 400};
    for (unsigned one = 0; one < 2; ++one) {
        plant_t p;
        plant_reset(&p, &OVENS[23], 1.25f, 1.0f);
        app_init();
        p.code[0] = host_adc[0];
        p.code[1] = host_adc[2];
        host_adc_flicker = 0;
        app_toggle_profile(host_tick);
        unsigned heated = 0;
        bool paused = false;
        for (unsigned k = 0; k < 720 && supervisor_stop()->cause == STOP_NONE; ++k) {
            plant_cycle(&p);
            heated += heat_pin();
            if (heated == 32)
                p.code[0] = p.code[1] = -1;
            if (heated == 24 && !paused) {
                CHECK(profiles_get_status()->preheating && p.code[0] >= 0);
                app_toggle_profile_pause(host_tick);
                paused = true;
                for (unsigned n = 0; n < PAUSE_CYCLES[one]; ++n) {
                    if (n == 40)
                        p.code[0] = p.code[1] = -1;
                    plant_cycle(&p);
                }
                app_toggle_profile_pause(host_tick);
                CHECK(!profiles_get_status()->paused);
            }
        }
        CHECK(paused && heated > 100 && supervisor_stop()->cause == STOP_NONE);
        app_abort_profile();
    }
}

/* A frozen-code stop may be acknowledged once either code has been off its frozen value, however briefly. */
static void a_frozen_code_stop_waits_for_a_code_to_move(void)
{
    supervisor_cycle_t c = heating_cycle();
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    uint32_t now = until_probe_stop(&c, 250, 200000);
    CHECK(now != 0);
    supervisor_end_run(); /* As the application does. */
    c.heating = c.heat_request = false;
    for (unsigned k = 0; k < 40; ++k)
        supervisor_step(now += 250U, &c);
    CHECK(!supervisor_stop()->ready && !supervisor_acknowledge());
    ++c.code[0];
    supervisor_step(now += 250U, &c);
    CHECK(supervisor_stop()->ready);
    --c.code[0]; /* Back again: it has been seen. */
    supervisor_step(now += 250U, &c);
    CHECK(supervisor_stop()->ready && supervisor_acknowledge());

    /* A new stop starts again, and the other conditions still hold. */
    c = heating_cycle();
    supervisor_begin_run(now, c.target, 0);
    now = until_probe_stop(&c, now + 250U, now + 200000U);
    CHECK(now != 0);
    supervisor_end_run();
    c.heating = c.heat_request = false;
    supervisor_step(now += 250U, &c);
    CHECK(!supervisor_stop()->ready);
    c.valid[1] = false;
    ++c.code[1]; /* Moved while unreadable: not ready until readable, and then it has moved. */
    supervisor_step(now += 250U, &c);
    CHECK(!supervisor_stop()->ready);
    --c.code[1];
    c.valid[1] = true;
    c.peak[0] = 2801;
    supervisor_step(now += 250U, &c);
    CHECK(!supervisor_stop()->ready);
    c.peak[0] = 0;
    supervisor_step(now += 250U, &c);
    CHECK(supervisor_stop()->ready);

    /* An unreadable probe's stop, on its one side, is ready as soon as the probe reads. */
    c = heating_cycle();
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    c.valid[1] = false;
    for (now = 250; now <= 750; now += 250)
        supervisor_step(now, &c);
    CHECK(supervisor_stop()->cause == STOP_PROBE && supervisor_stop()->side == SIDE_RIGHT);
    c.valid[1] = true;
    supervisor_step(now, &c);
    CHECK(supervisor_stop()->ready);
}

static void model_lost_stops(void)
{
    supervisor_cycle_t c = heating_cycle();
    c.model_lost = true;
    supervisor_init(0);
    c.heating = false;
    supervisor_step(250, &c);
    CHECK(supervisor_stop()->cause == STOP_NONE); /* Only a run can be stopped for it. */
    c.heating = true;
    supervisor_begin_run(500, c.target, 0);
    CHECK(!supervisor_step(750, &c));
    CHECK(supervisor_stop()->cause == STOP_NO_RISE);
}

/* The kernel by itself. */
static void modulator_periods(void)
{
    static const float powers[] = {1.0f, 0.0f, 0.5f, 0.999f, 0.001f, 0.3f, 1.0f, 0.7f};
    heat_modulate_reset();
    bool was = false;
    unsigned length = 0, changes_seen = 0;
    uint32_t seed = 7;
    float power = 0.0f;
    for (unsigned i = 0; i < 4000; ++i) {
        if (i % 4U == 0U) /* A new plan once a second, as in the controller. */
            power = powers[(unsigned)uniform(&seed, 0, 8)];
        bool on = heat_modulate(power);
        if (on != was) {
            CHECK(changes_seen == 0 || length >= 4);
            ++changes_seen;
            length = 0;
            was = on;
        }
        ++length;
    }
    CHECK(changes_seen > 100);
}

static void drift_belongs_to_a_run(void)
{
    heat_constants_t k = {25.0f, 10.482f, 2.4577f, 0.0015f, 0.5f};
    heat_model_configure(&k);
    heat_model_reset(100.0f);
    heat_model_run(true);
    for (unsigned i = 0; i < 200; ++i)
        heat_model_observe(false, false, 25.0f, true, 100.0f);
    CHECK(heat_model_state()->drift > 0.05f);
    heat_model_run(false);
    CHECK(heat_model_state()->drift == 0.0f);

    /* A drift is only limited by what full power could hold, not by less. */
    heat_model_reset(100.0f);
    heat_model_run(true);
    float most = 0;
    for (unsigned i = 0; i < 400; ++i) {
        heat_model_observe(true, false, 25.0f, true, 30.0f);
        most = fminf(most, heat_model_state()->drift);
    }
    CHECK(most < -1.5f && most >= -k.heat_rate_c_s);
}

/* ---- What a run hands to the next ---- */

/* A run that learns a falling drift: the heater on and the reading not moving. */
static float learned_run(void)
{
    heat_model_run(true);
    for (unsigned i = 0; i < 400; ++i)
        heat_model_observe(true, false, 25.0f, true, 100.0f);
    float drift = heat_model_state()->drift;
    CHECK(drift < -0.1f);
    heat_model_run(false);
    CHECK(heat_model_state()->drift == 0.0f);
    return drift;
}

static void idle_cycles(unsigned count)
{
    while (count--)
        heat_model_observe(false, false, 25.0f, true, 100.0f);
}

/* The next run starts from the last one's drift, faded with a 300 s time constant; a model reset, or forgetting it,
 * leaves nothing. */
static void the_last_runs_drift_fades(void)
{
    heat_constants_t k = {25.0f, 10.482f, 2.4577f, 0.0015f, 0.5f};
    heat_model_configure(&k);
    static const struct { unsigned idle; float share; } WAIT[] = {{0, 1.0f}, {40, 0.9672f}, {1200, 0.3677f},
                                                                  {4800, 0.0183f}};
    for (unsigned i = 0; i < sizeof WAIT / sizeof *WAIT; ++i) {
        heat_model_reset(100.0f);
        float drift = learned_run();
        idle_cycles(WAIT[i].idle);
        CHECK(heat_model_state()->drift == 0.0f); /* Nothing acts while idle. */
        heat_model_run(true);
        CHECK(fabsf(heat_model_state()->drift - drift * WAIT[i].share) < 0.001f);
        CHECK(!heat_model_lost());
        heat_model_run(false);
    }
    heat_model_reset(100.0f);
    learned_run();
    heat_model_reset(100.0f);
    heat_model_run(true);
    CHECK(heat_model_state()->drift == 0.0f);

    heat_model_reset(100.0f);
    learned_run();
    heat_model_forget_drift();
    heat_model_run(true);
    CHECK(heat_model_state()->drift == 0.0f);
}

/* Through the application: the drift a run starts with, seen one control cycle after the start. That cycle's own
 * reading moves it by much less than 0.05 C/s. */
static float drift_after_start(plant_t *p)
{
    start_hold_at(150);
    plant_cycle(p);
    return heat_model_state()->drift;
}

static void run_for(plant_t *p, unsigned count)
{
    while (count-- && supervisor_stop()->cause == STOP_NONE)
        plant_cycle(p);
}

/* The oven stands while the OK button acknowledges the stop. */
static void acknowledge_stop(void)
{
    for (unsigned i = 0; i < 8; ++i) {
        if (i < 4)
            GPIOB->IDR &= ~OK_START_Pin;
        else
            GPIOB->IDR |= OK_START_Pin;
        host_tick += 10U;
        app_task(host_tick);
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
}

/* A 150 C hold, then both probes stick 2 C under a raised target until a stop: with flickering codes the model
 * finds the heat missing (NO_RISE), with exact ones the frozen-codes rule does (PROBE). */
static void stopped_by_stuck_probes(plant_t *p, bool flicker)
{
    start_hold_at(150);
    run_for(p, 2400);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    app_adjust_hold_target_c_x10(500);
    int left = host_adc[0], right = host_adc[2];
    float learned = 0.0f;
    host_adc_flicker = flicker;
    for (unsigned n = 0; n < 2400 && supervisor_stop()->cause == STOP_NONE; ++n) {
        learned = fminf(learned, heat_model_state()->drift);
        p->code[0] = left + (flicker ? (int)(n & 1U) : 0);
        p->code[1] = right + (flicker ? (int)(n & 1U) : 0);
        plant_cycle(p);
    }
    CHECK(supervisor_stop()->cause == (flicker ? STOP_NO_RISE : STOP_PROBE));
    CHECK(learned < -0.05f); /* The bad readings did teach the model something. */
    p->code[0] = p->code[1] = -1; /* The probes read the oven again. */
    host_adc_flicker = 1;
    for (unsigned n = 0; n < 40; ++n)
        plant_cycle(p);
    acknowledge_stop();
    app_adjust_hold_target_c_x10(-500);
}

static void a_stopped_run_teaches_the_next_nothing(void)
{
    plant_t p;
    for (int flicker = 0; flicker < 2; ++flicker) {
        plant_reset(&p, &OVENS[23], 1.25f, 1.0f);
        app_init();
        host_adc_flicker = 1;
        stopped_by_stuck_probes(&p, flicker != 0);
        CHECK(fabsf(drift_after_start(&p)) < 0.02f);
        app_toggle_heat_force(host_tick);
    }

    /* A run that ends normally keeps its drift; a stop latched after it has ended drops it all the same. The line
     * voltage is low, so that there is a drift to see. */
    for (int stop = 0; stop < 2; ++stop) {
        plant_reset(&p, &OVENS[23], 1.25f, 0.81f);
        app_init();
        host_adc_flicker = 1;
        start_hold_at(150);
        run_for(&p, 300);
        float learned = heat_model_state()->drift;
        CHECK(learned < -0.2f);
        app_toggle_heat_force(host_tick);
        if (stop) {
            p.code[0] = p.code[1] = 2000; /* Far over 280 C, once the filter has followed. */
            for (unsigned n = 0; n < 40 && supervisor_stop()->cause == STOP_NONE; ++n)
                plant_cycle(&p);
            CHECK(supervisor_stop()->cause == STOP_OVERTEMP);
            p.code[0] = p.code[1] = -1;
            for (unsigned n = 0; n < 40; ++n)
                plant_cycle(&p);
            acknowledge_stop();
        } else
            for (unsigned n = 0; n < 48; ++n)
                plant_cycle(&p);
        float drift = drift_after_start(&p);
        if (stop)
            CHECK(fabsf(drift) < 0.02f);
        else
            CHECK(drift < learned * 0.5f);
        app_toggle_heat_force(host_tick);
    }
}

static void a_paused_profile_keeps_its_drift(void)
{
    plant_t p;
    plant_reset(&p, &OVENS[23], 1.25f, 0.81f);
    app_init();
    host_adc_flicker = 1;
    app_toggle_profile(host_tick);
    run_for(&p, 300);
    float before = heat_model_state()->drift;
    CHECK(profiles_get_status()->active && before < -0.15f);
    app_toggle_profile_pause(host_tick);
    for (unsigned n = 0; n < 120; ++n) /* 30 s: a tenth of the time constant. */
        plant_cycle(&p);
    CHECK(profiles_get_status()->paused && heat_model_state()->drift == 0.0f);
    app_toggle_profile_pause(host_tick);
    plant_cycle(&p);
    CHECK(!profiles_get_status()->paused && fabsf(heat_model_state()->drift - 0.905f * before) < 0.02f);
}

/* A pause in the climb of a tuned oven, with its own constants: the elements coast, and a side may pass 30 C over
 * the target asked for. Every built-in, paused at every 10 s of its clock at which PAUSE is offered on a rise, on
 * the 26 ovens and the bench oven. The planner that aims past the peak is held to the number of these runs that
 * ended in ABOVE_TARGET before it, this sweep's own counts on that firmware (6de2cd7), but for ten known ones. Five
 * are on the two RAMPs, two ovens at the low line voltage, paused from 70 s on, in or just before the climb into the
 * peak. There the new planner is closer to the curve when paused, and the same coast passes the limit. The other
 * five, two on SN63PB37 and three on SAC305, came with the two powers ahead of a bend, which a tuned oven has. A
 * known cost, not a wanted result. */
#define PAUSE_TIMES 14U /* To 140 s: PAUSE is offered on no built-in's rise after that. */
#define PAUSE_SWEEP_OVENS 27U
#define PAUSE_SWEEP_CASES (PAUSE_SWEEP_OVENS * 3U * PAUSE_TIMES) /* Ovens, line voltages, times. */

enum { PAUSE_NOT_OFFERED, PAUSE_PASSED, PAUSE_ABOVE };

static void pause_sweep_run(unsigned index, void *out)
{
    unsigned one = index % PAUSE_SWEEP_CASES, of_oven = one % (PAUSE_SWEEP_OVENS * 3U);
    oven_t oven = of_oven / 3U < 26U ? OVENS[plausible_ovens[of_oven / 3U]] : TUNED_OVEN;
    plant_t p;
    plant_reset(&p, &oven, 1.25f, MAINS[of_oven % 3U]);
    app_init();
    load_own_constants(&oven);
    profiles_select_builtin((profile_builtin_id_t)(index / PAUSE_SWEEP_CASES));
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
    uint32_t at_ms = (one / (PAUSE_SWEEP_OVENS * 3U) + 1U) * 10000U;
    while (running() && (profiles_get_status()->preheating || profiles_get_status()->elapsed_ms < at_ms))
        plant_cycle(&p);
    if (!running() || !profiles_get_status()->rising)
        return;
    app_toggle_profile_pause(host_tick);
    if (!profiles_get_status()->paused)
        return;
    for (unsigned k = 0; k < 400; ++k) {
        plant_cycle(&p);
        CHECK(!heat_pin());
    }
    app_toggle_profile_pause(host_tick);
    while (running())
        plant_cycle(&p);
    *(uint8_t *)out = supervisor_stop()->cause == STOP_ABOVE_TARGET ? PAUSE_ABOVE : PAUSE_PASSED;
}

static void a_pause_in_the_climb_ends_above_target_no_more_often(void)
{
    static const unsigned BEFORE[PROFILE_BUILTIN_COUNT] = {63, 88, 84, 0, 97};
    static const unsigned KNOWN_MORE[PROFILE_BUILTIN_COUNT] = {2, 2, 3, 0, 3};
    uint8_t *all = run_parallel(PROFILE_BUILTIN_COUNT * PAUSE_SWEEP_CASES, sizeof *all, pause_sweep_run);
    bool no_more = true;
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        unsigned paused = 0, above = 0;
        for (unsigned i = 0; i < PAUSE_SWEEP_CASES; ++i) {
            paused += all[id * PAUSE_SWEEP_CASES + i] != PAUSE_NOT_OFFERED;
            above += all[id * PAUSE_SWEEP_CASES + i] == PAUSE_ABOVE;
        }
        profiles_select_builtin((profile_builtin_id_t)id);
        printf("  %-14s %u runs paused on a rise, %u ended ABOVE_TARGET (%u before, %u more known)\n",
               profiles_get_profile()->name, paused, above, BEFORE[id], KNOWN_MORE[id]);
        CHECK(paused > 100);
        no_more &= above <= BEFORE[id] + KNOWN_MORE[id];
    }
    CHECK(no_more);
}

/* A probe frozen, or flickering by one count, from a moment in a built-in's climb into its peak: the planner that
 * aims past the peak reads that as heat going missing. Each case made the oven far hotter than the planner before it
 * (6de2cd7) while the climb was planned whether or not the probes rose. Each is held to the hottest true side that
 * planner gave the same run, plus 5 C, the margin the requirement calls material.
 * Not every freeze is held to that. Whether the lost-model rule catches one depends on where the reading's 5 C band
 * then lies, under either planner: see docs/CONTROL_STRATEGY.md, "What this leaves open". */
enum { LEFT = 1, RIGHT = 2, BOTH = LEFT | RIGHT };
static const struct {
    profile_builtin_id_t id;
    unsigned oven, mains;
    bool own, flicker;
    uint8_t sides;
    uint32_t at_ms; /* Of the profile's clock. */
    float before;
} CLIMB_FREEZES[] = {
    {PROFILE_BUILTIN_SAC305, 24, 0, true, true, BOTH, 202500, 225.94f},
    {PROFILE_BUILTIN_SAC305_RAMP, 15, 2, false, false, BOTH, 180000, 220.26f},
    {PROFILE_BUILTIN_SAC305, 6, 1, false, true, BOTH, 180000, 208.32f},
    {PROFILE_BUILTIN_SAC305_RAMP, 14, 2, false, true, LEFT, 75000, 121.80f},
    {PROFILE_BUILTIN_SAC305_RAMP, 19, 0, false, true, RIGHT, 75000, 121.14f},
};
#define CLIMB_FREEZE_CASES (sizeof CLIMB_FREEZES / sizeof CLIMB_FREEZES[0])

static void climb_freeze_run(unsigned index, void *out)
{
    plant_t p;
    const oven_t *oven = &OVENS[plausible_ovens[CLIMB_FREEZES[index].oven]];
    plant_reset(&p, oven, 1.25f, MAINS[CLIMB_FREEZES[index].mains]);
    app_init();
    if (CLIMB_FREEZES[index].own)
        load_own_constants(oven);
    profiles_select_builtin(CLIMB_FREEZES[index].id);
    app_toggle_profile(host_tick);
    while (running() && (profiles_get_status()->preheating ||
                         profiles_get_status()->elapsed_ms < CLIMB_FREEZES[index].at_ms))
        plant_cycle(&p);
    CHECK(running());
    const int held[2] = {host_adc[0], host_adc[2]};
    for (unsigned k = 1; running(); ++k) {
        for (unsigned side = 0; side < 2; ++side)
            if (CLIMB_FREEZES[index].sides & 1U << side)
                p.code[side] = held[side] + (CLIMB_FREEZES[index].flicker ? (int)(k & 1U) : 0);
        plant_cycle(&p);
    }
    for (unsigned k = 0; k < 720; ++k) /* The elements go on heating. */
        plant_cycle(&p);
    *(float *)out = p.hottest;
}

static void a_probe_frozen_in_the_climb_makes_the_oven_no_hotter(void)
{
    float *hottest = run_parallel(CLIMB_FREEZE_CASES, sizeof *hottest, climb_freeze_run);
    bool no_hotter = true;
    for (unsigned i = 0; i < CLIMB_FREEZE_CASES; ++i) {
        printf("  climb freeze %u: hottest side %.1f C, %.1f C with the planner before\n", i, hottest[i],
               CLIMB_FREEZES[i].before);
        no_hotter &= hottest[i] <= CLIMB_FREEZES[i].before + 5.0f;
    }
    CHECK(no_hotter);
}

/* A warm custom profile: 150 C held for 60 s, then 170 C in 5 s. The last 40 s of the hold have the climb in the
 * plan's look ahead; carrying its rise past the peak from there drove the oven far harder. The figure is what the
 * planner before (6de2cd7) gave this same run. */
#define HOLD_DUTY_BEFORE 53.5f

static void a_hold_before_a_steep_climb_gets_no_more_heat(void)
{
    static const profile_step_t STEPS[] = {{1500, 60000}, {1700, 5000}};
    plant_t p;
    plant_reset(&p, &OVENS[plausible_ovens[7]], 1.25f, 1.0f);
    app_init();
    start_hold_at(150);
    for (unsigned k = 0; k < 2400; ++k)
        plant_cycle(&p);
    app_toggle_heat_force(host_tick);
    start_steps(STEPS, 2);
    unsigned duty = 0, cycles = 0;
    while (running() && profiles_get_status()->elapsed_ms < 60000U) {
        plant_cycle(&p);
        if (profiles_get_status()->elapsed_ms >= 20000U) {
            duty += control_get_status()->heat_duty_percent;
            ++cycles;
        }
    }
    CHECK(running() && cycles > 0);
    float mean = (float)duty / (float)cycles;
    printf("  mean duty late in the hold %.1f %%, %.1f %% with the planner before\n", mean, HOLD_DUTY_BEFORE);
    CHECK(mean <= HOLD_DUTY_BEFORE + 1.0f);
}

/* A hold, a gap, and another run on the same warm oven, with the built-in constants and nothing wrong: NO_RISE in
 * the second run is a false stop. The bounds are per thousand runs and sit just above what this sweep measures;
 * docs/CONTROL_STRATEGY.md has the rates, and those without the kept drift.
 *
 * "150 C then SAC305", NO_RISE of 627 runs after 10, 60, 300 and 1200 s: 71, 0, 0, 0 with the old SAC305 curve, 60, 2,
 * 7, 8 with the new one. The new curve asks for 150 C at 100 s where the old one asked for 120 C at 90 s, so it heats
 * harder and is stopped by the same rule that stops "150 C again" (0, 8 and 15 of 627 at 60, 300 and 1200 s). That cost
 * is accepted: the three later bounds are 15 per thousand, up from 10. No oven is set aside, which would hide a rise
 * in the others. */
static const float RESTART_FANS[] = {0.008f, 0.010f, 0.022f};
static const unsigned RESTART_GAPS_S[] = {10, 60, 300, 1200};
static const struct { const char *name; int first, then; uint8_t most[4]; } RESTARTS[] = {
    {"150 C again", 150, 150, {130, 20, 20, 35}},
    {"150 then 100 C", 150, 100, {80, 10, 10, 10}},
    {"100 then 150 C", 100, 150, {35, 35, 50, 90}},
    {"150 C then SAC305", 150, 0, {130, 15, 15, 15}},
};
#define RESTART_CASES (sizeof RESTARTS / sizeof *RESTARTS)
#define RESTART_OVENS (26U * 3U * 3U * 3U) /* Ovens, side ratios, line voltages, fans. */
typedef struct { uint8_t cause; bool counted; } restart_t;

static void restart_run(unsigned index, void *out)
{
    restart_t *result = out;
    unsigned one = index % RESTART_OVENS, fan = one / (26U * 3U * 3U);
    unsigned gap = index / RESTART_OVENS % 4U, which = index / RESTART_OVENS / 4U;
    unsigned of_oven = one % (26U * 3U * 3U);
    oven_t oven = OVENS[plausible_ovens[of_oven / 9U]];
    oven.fan_loss = RESTART_FANS[fan];
    plant_t p;
    plant_reset(&p, &oven, RATIOS[of_oven / 3U % 3U], MAINS[of_oven % 3U]);
    app_init();
    host_adc_flicker = 1;
    start_hold_at(RESTARTS[which].first);
    run_for(&p, 2400);
    if (supervisor_stop()->cause != STOP_NONE)
        return; /* The first run has to have ended well. */
    app_toggle_heat_force(host_tick);
    for (unsigned n = 0; n < 4U * RESTART_GAPS_S[gap]; ++n)
        plant_cycle(&p);
    result->counted = supervisor_stop()->cause == STOP_NONE;
    if (RESTARTS[which].then) {
        start_hold_at(RESTARTS[which].then);
        run_for(&p, 1200);
    } else {
        app_toggle_profile(host_tick); /* SAC305 is selected. */
        for (unsigned n = 0; n < 3600 && profiles_get_status()->active; ++n)
            plant_cycle(&p);
    }
    result->cause = supervisor_stop()->cause;
}

static void restarts_are_rarely_judged_lost(void)
{
    restart_t *all = run_parallel(RESTART_CASES * 4U * RESTART_OVENS, sizeof *all, restart_run);
    bool good = true;
    for (unsigned which = 0; which < RESTART_CASES; ++which) {
        printf("  %-18s NO_RISE of runs after", RESTARTS[which].name);
        for (unsigned gap = 0; gap < 4; ++gap) {
            unsigned runs = 0, lost = 0;
            for (unsigned i = 0; i < RESTART_OVENS; ++i) {
                const restart_t *r = &all[(which * 4U + gap) * RESTART_OVENS + i];
                runs += r->counted;
                lost += r->counted && r->cause == STOP_NO_RISE;
            }
            printf("  %4u s %3u/%u", RESTART_GAPS_S[gap], lost, runs);
            CHECK(runs * 4U > RESTART_OVENS * 3U);
            good &= lost * 1000U <= runs * RESTARTS[which].most[gap];
        }
        printf("\n");
    }
    CHECK(good);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0); /* Forked cases must not repeat buffered lines. */
    for (unsigned i = 0; i < OVEN_COUNT; ++i)
        if (plausible(&OVENS[i]))
            plausible_ovens[plausible_count++] = i;
    int failed = 0;
    failed |= test_case("the modulator never switches twice within a second", modulator_periods);
    failed |= test_case("drift belongs to a run and is limited by the heat rate", drift_belongs_to_a_run);
    failed |= test_case("unchanged raw codes stop a run by heat given or by time", still_codes_stop);
    failed |= test_case("a pause stops only the frozen codes' clock", a_pause_stops_only_the_frozen_codes_clock);
    failed |= test_case("repeated pauses on frozen probes give no more heat", repeated_pauses_on_frozen_probes);
    failed |= test_case("a pause before the codes move does not stop", a_pause_before_the_codes_move_does_not_stop);
    failed |= test_case("a frozen-code stop waits for a code to move", a_frozen_code_stop_waits_for_a_code_to_move);
    failed |= test_case("a lost model stops a run as not heating", model_lost_stops);
    failed |= test_case("holds and reflow curves on 26 ovens, both kinds of constants", normal_runs);
    failed |= test_case("both probes frozen on 40 ovens stop below 280 C", frozen_probes);
    failed |= test_case("random constants and random freezes stay below 280 C up to 200 C", random_freezes);
    failed |= test_case("one probe frozen alone still stops", one_probe_frozen);
    failed |= test_case("one probe stuck in a profile's climb stops it", one_probe_stuck_in_a_climb);
    failed |= test_case("one probe stuck in a soak is stopped by a short step out of it", one_probe_stuck_in_a_soak);
    failed |= test_case("cold inputs that have not moved yet do not stop", cold_starts);
    failed |= test_case("a fan weaker than the model's causes no false stop", fan_gives_no_false_stop);
    failed |= test_case("both probes frozen with the fan cycling still stop", frozen_probes_with_the_fan);
    failed |= test_case("a weak fan does not leave the elements judged hot",
                        a_weak_fan_leaves_the_elements_estimate_near);
    failed |= test_case("a warm restart", warm_restart);
    failed |= test_case("a hold target changed up and down", target_changes);
    failed |= test_case("a profile paused and resumed", pause_resume);
    failed |= test_case("the last run's drift fades, and a reset or forgetting clears it", the_last_runs_drift_fades);
    failed |= test_case("a lower plateau after the peak is held", lower_plateau);
    failed |= test_case("a rise after a dip is heated", dip_and_rise);
    failed |= test_case("a lower plateau paused and resumed", paused_plateau);
    failed |= test_case("a stop on a lower plateau keeps the heater off", stopped_plateau);
    failed |= test_case("a fall too slow for its plateau ends unheated and unstopped", slow_fall);
    failed |= test_case("unchanging codes on a 150 C plateau make the oven no hotter",
                        unchanging_codes_on_a_150_c_plateau);
    failed |= test_case("a lower plateau stops falsely only with the built-in constants, and no oftener than known",
                        false_stops_on_a_lower_plateau);
    failed |= test_case("nothing learned in a stopped run carries over", a_stopped_run_teaches_the_next_nothing);
    failed |= test_case("a paused profile keeps its drift", a_paused_profile_keeps_its_drift);
    failed |= test_case("a pause in a tuned oven's climb ends above target only as often as known",
                        a_pause_in_the_climb_ends_above_target_no_more_often);
    failed |= test_case("a probe frozen in the climb makes the oven no hotter than before",
                        a_probe_frozen_in_the_climb_makes_the_oven_no_hotter);
    failed |= test_case("a hold before a steep climb gets no more heat than before",
                        a_hold_before_a_steep_climb_gets_no_more_heat);
    failed |= test_case("a run started on a warm oven is rarely judged lost", restarts_are_rarely_judged_lost);
    failed |= test_case("an unreadable probe gets no heat and no correction", unreadable_probe);
    return failed;
}
