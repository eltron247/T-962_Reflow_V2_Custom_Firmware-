/* Preheat and the tuning run on simulated ovens, through the whole application and its supervisor. Time is the
 * simulated tick. plant.h has the ovens. */
#include "heat_model.h"
#include "parallel.h"
#include "screen.h"
#include "plant.h"
#include "settings.h"
#include "tune.h"
#include "tune_ovens.h"
#include "ui.h"

static const float MAINS[] = {0.9f, 1.0f, 1.1f};
#define FIRST_MINUTE_BOUND 8.0f
static unsigned plausible_ovens[OVEN_COUNT], plausible_count;
#define TUNED_OVENS (26U * 3U)
_Static_assert(sizeof VIEWS / sizeof VIEWS[0] == 26, "26 ovens with separate sides");

/* Everything the firmware has sent on the serial line. */
static char wire[1 << 16];
static size_t wire_len;

static void drain(void)
{
    int byte;
    while ((byte = host_usart_step()) >= 0)
        if (wire_len + 1U < sizeof wire)
            wire[wire_len++] = (char)byte;
    wire[wire_len] = '\0';
}

static void cycle(plant_t *p)
{
    plant_cycle(p);
    drain();
}

static void cycles(plant_t *p, unsigned count)
{
    while (count--)
        cycle(p);
}

static void boot(plant_t *p, unsigned oven, float mains)
{
    plant_reset(p, &OVENS[oven], 1.25f, mains);
    app_init();
    cycles(p, 8);
}

/* One of the ovens with separate sides. */
static void boot_view(plant_t *p, unsigned view, float mains)
{
    plant_reset(p, &OVENS[23], 1.0f, mains);
    p->view = &VIEWS[view];
    plant_sample(p);
    app_init();
    cycles(p, 8);
}

static void send(plant_t *p, const char *text)
{
    for (; *text; ++text)
        host_usart_receive((uint8_t)*text, USART_SR_RXNE);
    cycles(p, 8);
}

static uint8_t flash_before[HOST_FLASH_SIZE];
static void remember_flash(void) { memcpy(flash_before, host_flash, sizeof flash_before); }
static bool flash_unchanged(void) { return memcmp(flash_before, host_flash, sizeof flash_before) == 0; }

static bool built_in_model(void)
{
    return memcmp(settings_get_heat_model(), settings_default_heat_model(),
                  HEAT_CONSTANTS * sizeof(uint32_t)) == 0;
}

/* ---- Preheat ---- */

static void preheat_waits_for_the_elements(void)
{
    plant_t p;
    boot(&p, 23, 1.0f);
    app_start_profile(host_tick);
    const profile_status_t *profile = profiles_get_status();
    CHECK(profile->preheating);
    float need = profiles_first_rise_c_s();
    CHECK(need > 1.2f && need < 1.4f); /* SAC305: to 150 C in 100 s. */
    uint32_t start = host_tick;
    float before = 0.0f, last = 0.0f;
    while (profile->preheating) {
        before = last;
        last = heat_model_element_rise();
        cycle(&p);
        CHECK(profile->elapsed_ms == 0 || !profile->preheating);
        CHECK(heat_pin() || !profile->preheating);
        CHECK(lcd_text(0, 0, "PREHEAT", false) || !profile->preheating || host_tick - start < 1000);
        CHECK(app_get_run_trace()->live_count <= 1);
    }
    /* It ended because the elements were ready, not because the time ran out. */
    CHECK(before < 0.8f * need && last >= 0.8f * need && host_tick - start < PROFILE_PREHEAT_MAX_MS);
    /* SAC305's preheat on this oven stays about 14.5 s. */
    CHECK(host_tick - start > 10000U && host_tick - start < 16000U);
    printf("  preheat of a cold oven for SAC305: %.1f s\n", (host_tick - start) * 0.001);
    uint32_t began = host_tick;
    cycles(&p, 40);
    CHECK(profile->elapsed_ms == host_tick - began);
    CHECK(app_get_run_trace()->live_latest.elapsed_ds == profile->elapsed_ms / 100);
    CHECK(lcd_text(0, 0, "SAC305", false));
}

/* The preheat is sized by the curve's first 30 s, not by its first point: this one asks for 2.5 C/s for 10 s and
 * then holds 50 C. */
static void a_short_first_rise_does_not_size_the_preheat(void)
{
    plant_t p;
    boot(&p, 23, 1.0f);
    profiles_select_slot(0);
    profile_t *profile = (profile_t *)profiles_get_profile();
    *profile = (profile_t){.name = "LOW", .kind = PROFILE_CURVE, .count = 13U};
    for (unsigned i = 0; i < profile->count; ++i)
        profile->values[i] = 50;
    app_start_profile(host_tick);
    float need = profiles_first_rise_c_s();
    CHECK(need > 0.7f && need < 1.0f); /* (50 - 25) C in 30 s. */
    uint32_t start = host_tick;
    while (profiles_get_status()->preheating)
        cycle(&p);
    float preheat = (host_tick - start) * 0.001f, top = 0.0f;
    for (unsigned k = 0; k < 480; ++k) {
        cycle(&p);
        if (shown_average() > top)
            top = shown_average();
    }
    printf("  preheat for a 50, 50, 50 C curve: %.1f s, peak %.1f C\n", preheat, top);
    CHECK(supervisor_stop()->cause == STOP_NONE && preheat < 16.0f && top < 60.0f);
}

static void preheat_gives_up_after_30_s(void)
{
    plant_t p;
    boot(&p, 23, 1.0f);
    profiles_select_slot(0);
    profile_t *profile = (profile_t *)profiles_get_profile();
    profile->kind = PROFILE_STEPS;
    profile->count = 1;
    profile->values[0] = 2000; /* 200 C in 5 s: more than the elements can give. */
    profile->values[1] = 5;
    app_start_profile(host_tick);
    uint32_t start = host_tick;
    CHECK(profiles_get_status()->preheating);
    cycles(&p, PROFILE_PREHEAT_MAX_MS / 250 - 1);
    CHECK(profiles_get_status()->preheating && heat_pin());
    cycle(&p);
    CHECK(!profiles_get_status()->preheating && host_tick - start == PROFILE_PREHEAT_MAX_MS);
}

static void no_preheat_when_it_is_not_needed(void)
{
    plant_t p;
    boot(&p, 23, 1.0f);
    app_start_profile(host_tick);
    while (profiles_get_status()->preheating)
        cycle(&p);
    app_abort_profile();
    cycles(&p, 4);
    app_start_profile(host_tick); /* The elements are still hot. */
    cycle(&p);
    CHECK(profiles_get_status()->active && !profiles_get_status()->preheating);
    app_abort_profile();

    /* A first segment that falls needs no heat. */
    boot(&p, 23, 1.0f);
    profiles_select_slot(0);
    profile_t *profile = (profile_t *)profiles_get_profile();
    profile->kind = PROFILE_STEPS;
    profile->count = 2;
    profile->values[0] = 300;
    profile->values[1] = 60;
    profile->values[2] = 1500;
    profile->values[3] = 60;
    p.chamber[0] = p.chamber[1] = p.probe[0] = p.probe[1] = 60.0f;
    cycles(&p, 80);
    app_start_profile(host_tick);
    CHECK(profiles_get_status()->active && !profiles_get_status()->preheating);
}

static void stops_act_during_preheat(void)
{
    plant_t p;
    boot(&p, 23, 1.0f);
    app_start_profile(host_tick);
    cycles(&p, 8);
    CHECK(profiles_get_status()->preheating && heat_pin());
    p.code[0] = p.code[1] = 2000; /* Far over 280 C. */
    cycles(&p, 40);
    CHECK(supervisor_stop()->cause != STOP_NONE && !heat_pin() && !profiles_get_status()->active);

    boot(&p, 23, 1.0f);
    app_start_profile(host_tick);
    cycles(&p, 8);
    send(&p, "stop\r\n");
    CHECK(!profiles_get_status()->active && !profiles_get_status()->preheating && !heat_pin());

    /* A pause holds the preheat: no heat, the clock does not start, and it goes on afterwards. */
    boot(&p, 23, 1.0f);
    app_start_profile(host_tick);
    cycles(&p, 8);
    app_toggle_profile_pause(host_tick);
    cycles(&p, 400); /* Longer than the preheat may take. */
    CHECK(profiles_get_status()->paused && profiles_get_status()->preheating && !heat_pin());
    app_toggle_profile_pause(host_tick);
    unsigned resumed = 0;
    while (profiles_get_status()->preheating) {
        cycle(&p);
        ++resumed;
    }
    CHECK(resumed > 8 && resumed < PROFILE_PREHEAT_MAX_MS / 250 && supervisor_stop()->cause == STOP_NONE);
}

typedef struct { float error[2]; } minute_t;

static void first_minute_run(unsigned index, void *out)
{
    minute_t *result = out;
    plant_t p;
    host_preheat_off = index / TUNED_OVENS;
    unsigned one = index % TUNED_OVENS;
    boot(&p, plausible_ovens[one / 3U], MAINS[one % 3U]);
    app_start_profile(host_tick);
    while (profiles_get_status()->preheating)
        cycle(&p);
    float sum = 0.0f;
    for (unsigned k = 0; k < 240; ++k) {
        cycle(&p);
        float error = shown_average() - profiles_get_status()->current_target_c_x10 * 0.1f;
        sum += error * error;
    }
    result->error[index / TUNED_OVENS] = sqrtf(sum / 240.0f);
}

static int ascending(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x > y ? 1 : x < y ? -1 : 0;
}

static float median(float *values, unsigned count)
{
    qsort(values, count, sizeof *values, ascending);
    return values[count / 2U];
}

static void first_minute_of_a_profile(void)
{
    minute_t *all = run_parallel(2U * TUNED_OVENS, sizeof *all, first_minute_run);
    float error[2][TUNED_OVENS];
    for (unsigned i = 0; i < 2U * TUNED_OVENS; ++i)
        error[i / TUNED_OVENS][i % TUNED_OVENS] = all[i].error[i / TUNED_OVENS];
    float with = median(error[0], TUNED_OVENS), without = median(error[1], TUNED_OVENS);
    printf("  SAC305 first-minute error, median over %u runs: %.1f C with preheat, %.1f C without\n",
           TUNED_OVENS, with, without);
    CHECK(with < FIRST_MINUTE_BOUND);
    CHECK(without > FIRST_MINUTE_BOUND);
}

/* ---- The tuning run ---- */

/* Runs a tuning run to its end; returns how many control cycles it took. */
static unsigned tuning_run(plant_t *p)
{
    CHECK(app_start_tune(host_tick) == APP_START_OK);
    unsigned count = 0;
    while (app_get_status()->tuning) {
        cycle(p);
        CHECK(++count < 4000);
    }
    return count;
}

/* Cycles on until the fit and its report are finished. Heat stays off throughout. */
static unsigned finish_fit(plant_t *p)
{
    unsigned count = 0;
    while (tune_fitting() || tune_report_pending()) {
        cycle(p);
        CHECK(!heat_pin() && ++count < 100000);
    }
    cycles(p, 8);
    return count;
}

enum { DEFAULTS, TUNED };
static const int HOLDS[] = {75, 100, 150, 200};

typedef struct
{
    float over[2][4];
    uint8_t cause[2][4];
    float hottest, error;
    unsigned length, fit_cycles;
    uint8_t saved;
} tuned_t;

static void hold_run(plant_t *p, unsigned view, float mains, unsigned hold, float *over, uint8_t *cause)
{
    boot_view(p, view, mains);
    start_hold_at(HOLDS[hold]);
    float top = -1000.0f;
    for (unsigned k = 0; k < 3600 && supervisor_stop()->cause == STOP_NONE; ++k) {
        cycle(p);
        if (shown_average() > top)
            top = shown_average();
    }
    *over = top - HOLDS[hold];
    *cause = supervisor_stop()->cause;
    app_stop_hold(host_tick);
}

static void tuned_run(unsigned index, void *out)
{
    tuned_t *result = out;
    unsigned view = index / 3U;
    float mains = MAINS[index % 3U];
    plant_t p;
    for (unsigned hold = 0; hold < 4; ++hold)
        hold_run(&p, view, mains, hold, &result->over[DEFAULTS][hold], &result->cause[DEFAULTS][hold]);

    boot_view(&p, view, mains);
    CHECK(built_in_model());
    remember_flash();
    wire_len = 0;
    result->length = tuning_run(&p);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    result->hottest = p.hottest;
    result->fit_cycles = finish_fit(&p);
    CHECK(strstr(wire, "# tune old model element 25.000000 probe 10.482000 rate 2.457700 loss 0.001500 "
                       "convected 0.500000\n"));
    CHECK(strstr(wire, "# tune new model element "));
    const char *verdict = strstr(wire, "fit error ");
    CHECK(verdict != NULL);
    result->error = strtof(verdict + 10, NULL);
    result->saved = strstr(wire, "# tune saved, ") != NULL;
    CHECK(result->saved == !built_in_model());
    CHECK(settings_heat_model_valid(settings_get_heat_model()));

    for (unsigned hold = 0; hold < 4; ++hold)
        hold_run(&p, view, mains, hold, &result->over[TUNED][hold], &result->cause[TUNED][hold]);
}

static void tuning_every_oven(void)
{
    tuned_t *all = run_parallel(TUNED_OVENS, sizeof *all, tuned_run);
    unsigned saved = 0, longest = 0, fit = 0;
    float hottest = 0, errors[TUNED_OVENS];
    for (unsigned i = 0; i < TUNED_OVENS; ++i) {
        hottest = all[i].hottest > hottest ? all[i].hottest : hottest;
        longest = all[i].length > longest ? all[i].length : longest;
        saved += all[i].saved;
        fit = all[i].fit_cycles > fit ? all[i].fit_cycles : fit;
        errors[i] = all[i].error;
    }
    float middle = median(errors, TUNED_OVENS);
    printf("  tuning runs: %u, constants saved %u, fit error median %.2f worst %.2f C, hottest true side %.0f C,\n"
           "  longest run %.0f s, longest fit %.0f s\n", TUNED_OVENS, saved, middle, errors[TUNED_OVENS - 1U],
           hottest, longest * 0.25, fit * 0.25);
    /* No run stops, and every run saves. */
    CHECK(saved == TUNED_OVENS);
    /* The fit is spread over many control cycles. */
    CHECK(fit > 100);

    printf("  hold  constants  overshoot median/worst   stopped, of %u: model lost, above target, disagree, other\n",
           TUNED_OVENS);
    for (unsigned hold = 0; hold < 4; ++hold) {
        float worst[2];
        for (unsigned set = DEFAULTS; set <= TUNED; ++set) {
            float over[TUNED_OVENS];
            unsigned stops = 0, lost = 0, above = 0, apart = 0, clean = 0;
            for (unsigned i = 0; i < TUNED_OVENS; ++i) {
                if (all[i].cause[set][hold] == STOP_NONE)
                    over[clean++] = all[i].over[set][hold];
                stops += all[i].cause[set][hold] != STOP_NONE;
                lost += all[i].cause[set][hold] == STOP_NO_RISE;
                above += all[i].cause[set][hold] == STOP_ABOVE_TARGET;
                apart += all[i].cause[set][hold] == STOP_DISAGREE;
            }
            float typical = median(over, clean);
            worst[set] = over[clean - 1U];
            printf("  %4d  %-9s  %6.1f / %4.1f C            %u: %u, %u, %u, %u\n", HOLDS[hold],
                   set == TUNED ? "tuned" : "built in", typical, worst[set], stops, lost, above, apart,
                   stops - lost - above - apart);
            if (set == TUNED)
                CHECK(lost == 0);
        }
        CHECK(worst[TUNED] <= worst[DEFAULTS]);
        unsigned cured = 0, added = 0;
        for (unsigned i = 0; i < TUNED_OVENS; ++i) {
            cured += all[i].cause[DEFAULTS][hold] != STOP_NONE && all[i].cause[TUNED][hold] == STOP_NONE;
            added += all[i].cause[DEFAULTS][hold] == STOP_NONE && all[i].cause[TUNED][hold] != STOP_NONE;
        }
        printf("        tuning let %u stopped holds finish and stopped %u that finished before\n", cured, added);
    }
}

static void a_tuning_run_starts_only_when_it_may(void)
{
    plant_t p;
    boot_view(&p, 12, 1.0f);
    send(&p, "\r\n");
    wire_len = 0;
    send(&p, "tune\r\n");
    CHECK(strstr(wire, "# tune\n# ok\n") && app_get_status()->tuning && app_get_status()->control_enabled);
    CHECK(app_get_status()->control_target_display_x10 == TUNE_TARGET_C_X10);
    wire_len = 0;
    send(&p, "values\r\n");
    CHECK(strstr(wire, " mode TUNE stop none\n"));
    wire_len = 0;
    send(&p, "tune\r\n");
    CHECK(strstr(wire, "# error: running\n"));
    CHECK(app_start_tune(host_tick) == APP_START_RUNNING);
    wire_len = 0;
    send(&p, "model default\r\n");
    CHECK(strstr(wire, "# error: running\n"));
    remember_flash();
    send(&p, "stop\r\n");
    CHECK(!app_get_status()->tuning && !app_get_status()->control_enabled && !heat_pin() && !fan_pin());
    CHECK(!tune_fitting() && flash_unchanged());

    for (int side = 0; side < 2; ++side) {
        boot_view(&p, 12, 1.0f);
        p.probe[side] = 80.0f;
        cycles(&p, 16);
        send(&p, "\r\n");
        wire_len = 0;
        send(&p, "tune\r\n");
        CHECK(strstr(wire, "# error: too hot\n") && !app_get_status()->tuning && !heat_pin());
    }

    boot_view(&p, 12, 1.0f);
    start_hold_at(100);
    CHECK(app_start_tune(host_tick) == APP_START_RUNNING && !app_get_status()->tuning);

    boot_view(&p, 12, 1.0f);
    p.code[0] = 2000;
    cycles(&p, 40);
    CHECK(supervisor_stop()->cause != STOP_NONE && app_start_tune(host_tick) == APP_START_STOPPED);
}

/* Each way of not finishing leaves the saved constants exactly as they were. */
static void an_unfinished_run_saves_nothing(void)
{
    static const uint32_t mine[HEAT_CONSTANTS] = {31000000U, 6500000U, 2100000U, 3200U, 250000U};
    enum { CANCEL_EARLY, CANCEL_LATE, OVERHEAT, RIGHT_STUCK, LEFT_STUCK, BOTH_STUCK, WAYS };
    for (unsigned way = 0; way < WAYS; ++way) {
        plant_t p;
        boot_view(&p, 12, 1.0f);
        CHECK(settings_set_heat_model(mine) && settings_save() != SETTINGS_SAVE_FAILED);
        remember_flash();
        wire_len = 0;
        CHECK(app_start_tune(host_tick) == APP_START_OK);
        cycles(&p, way == CANCEL_LATE ? 1600 : 500);
        CHECK(app_get_status()->tuning);
        if (way == CANCEL_EARLY || way == CANCEL_LATE)
            app_toggle_heat_force(host_tick); /* The OK button's action. */
        else if (way == OVERHEAT)
            p.code[0] = 2000;
        else if (way == RIGHT_STUCK)
            p.code[1] = host_adc[2];
        else if (way == LEFT_STUCK)
            p.code[0] = host_adc[0];
        else {
            p.code[0] = host_adc[0];
            p.code[1] = host_adc[2];
        }
        for (unsigned k = 0; k < 4000 && app_get_status()->tuning; ++k)
            cycle(&p);
        CHECK(!app_get_status()->tuning && !heat_pin());
        if (way == CANCEL_EARLY || way == CANCEL_LATE || way == OVERHEAT || way == BOTH_STUCK)
            CHECK(tune_outcome(NULL) == TUNE_CUT_SHORT);
        if (way == OVERHEAT || way == BOTH_STUCK)
            CHECK(supervisor_stop()->cause != STOP_NONE);
        /* A stuck probe that no stop sees ends in a fit that is refused, and says so. */
        cycles(&p, 4000);
        CHECK(!tune_fitting() && flash_unchanged());
        if (way == RIGHT_STUCK || way == LEFT_STUCK)
            CHECK(supervisor_stop()->cause != STOP_NONE || strstr(wire, "# tune kept old: a probe stuck, "));
    }
}

/* A probe that stops following at any time in the run changes nothing that is saved: the run stops, or the fit is
 * refused, or the freeze came after the data the fit uses and the constants are those of a healthy run.
 *
 * This is why the run ends with the fan stage (tune.c). Heat is off there and the fit's data complete, but the fan
 * takes the oven far enough down for the stuck-probe check to see which side did not follow. Without that stage
 * this test fails: freezes before it pass the check and leave wrong constants saved. */
static const unsigned FROZEN_VIEWS[] = {0, 3, 6, 11, 13, 20};
/* In control cycles from the start: before the first one, at rest, in the first pulse, and through the run. */
static const unsigned FROZEN_AT[] = {0, 6, 30, 200, 400, 600, 800, 1000, 1200, 1400, 1600, 1800};
#define FROZEN_VIEW_COUNT (sizeof FROZEN_VIEWS / sizeof FROZEN_VIEWS[0])
#define FROZEN_TIMES (sizeof FROZEN_AT / sizeof FROZEN_AT[0])
typedef struct { uint32_t model[HEAT_CONSTANTS]; uint8_t saved, stopped, stuck; } frozen_t;

static void frozen_run(unsigned index, void *out)
{
    frozen_t *result = out;
    unsigned when = index % (FROZEN_TIMES + 1U); /* The last is the healthy run. */
    unsigned side = index / (FROZEN_TIMES + 1U) % 2U;
    plant_t p;
    boot_view(&p, FROZEN_VIEWS[index / (2U * (FROZEN_TIMES + 1U))], 1.0f);
    wire_len = 0;
    CHECK(app_start_tune(host_tick) == APP_START_OK);
    for (unsigned k = 0; app_get_status()->tuning; ++k) {
        if (when < FROZEN_TIMES && k == FROZEN_AT[when])
            p.code[side] = host_adc[side ? 2 : 0];
        cycle(&p);
    }
    finish_fit(&p);
    result->stopped = supervisor_stop()->cause != STOP_NONE;
    result->saved = strstr(wire, "# tune saved, ") != NULL;
    result->stuck = strstr(wire, "a probe stuck") != NULL;
    memcpy(result->model, settings_get_heat_model(), sizeof result->model);
}

static void a_probe_that_freezes_during_tuning(void)
{
    unsigned count = FROZEN_VIEW_COUNT * 2U * (FROZEN_TIMES + 1U);
    frozen_t *all = run_parallel(count, sizeof *all, frozen_run);
    unsigned stopped = 0, refused = 0, unaffected = 0;
    for (unsigned i = 0; i < count; ++i) {
        const frozen_t *healthy = &all[i / (FROZEN_TIMES + 1U) * (FROZEN_TIMES + 1U) + FROZEN_TIMES];
        CHECK(healthy->saved && !healthy->stuck);
        if (&all[i] == healthy)
            continue;
        if (all[i].saved) {
            CHECK(memcmp(all[i].model, healthy->model, sizeof healthy->model) == 0);
            ++unaffected;
        } else {
            CHECK(all[i].stopped || all[i].stuck);
            refused += all[i].stuck;
            stopped += all[i].stopped;
        }
    }
    printf("  one probe freezing at %u times on 6 ovens, either side: stopped %u, refused as stuck %u, "
           "saved the healthy constants %u\n", (unsigned)FROZEN_TIMES, stopped, refused, unaffected);
}

/* A probe that never leaves rest stays still while the other side moves, and no stop sees every such run. These
 * ovens, mains voltages and frozen codes are ones whose run finished and saved while the stuck check looked only at a
 * side well above rest. */
typedef struct
{
    float ratio; /* 0: one of the ovens with separate sides. Otherwise the right side's heat over the left's. */
    unsigned oven;
    float mains;
    int side, code;
} rest_case_t;
static const rest_case_t AT_REST[] = {
    {0.0f, 22, 0.9f, 0, 0}, {0.0f, 18, 0.9f, 0, 16}, {0.0f, 22, 0.9f, 0, 16},
    {1.15f, 16, 0.9f, 0, 0}, {1.25f, 23, 1.0f, 1, 0}, {1.4f, 23, 1.1f, 1, 16},
};

/* The oven at rest, one of the OVENS at a side ratio or one with separate sides. */
static void boot_any(plant_t *p, float ratio, unsigned oven, float mains)
{
    if (ratio == 0.0f) {
        boot_view(p, oven, mains);
        return;
    }
    plant_reset(p, &OVENS[plausible_ovens[oven]], ratio, mains);
    app_init();
    cycles(p, 8);
}

static void a_probe_that_never_left_rest_saves_nothing(void)
{
    for (unsigned i = 0; i < sizeof AT_REST / sizeof AT_REST[0]; ++i) {
        const rest_case_t *one = &AT_REST[i];
        plant_t p;
        boot_any(&p, one->ratio, one->oven, one->mains);
        p.code[one->side] = one->code;
        cycles(&p, 40);
        remember_flash();
        wire_len = 0;
        tuning_run(&p);
        finish_fit(&p);
        CHECK(supervisor_stop()->cause == STOP_NONE); /* No stop saw it. */
        CHECK(strstr(wire, "# tune kept old: a probe stuck, ") && flash_unchanged());
        CHECK(tune_outcome(NULL) == TUNE_PROBE_STUCK);
    }
}

/* The other half of that check: it refuses no healthy run, however unlike the sides. */
static const float SIDE_RATIOS[] = {1.15f, 1.25f, 1.4f};
#define RATIO_RUNS (26U * 3U)

static void unlike_sides_run(unsigned index, void *out)
{
    bool *refused = out;
    plant_t p;
    unsigned one = index % RATIO_RUNS;
    boot_any(&p, SIDE_RATIOS[index / RATIO_RUNS], one / 3U, MAINS[one % 3U]);
    wire_len = 0;
    tuning_run(&p);
    finish_fit(&p);
    *refused = strstr(wire, "a probe stuck") != NULL;
}

static void unlike_sides_are_not_taken_for_a_stuck_probe(void)
{
    unsigned count = sizeof SIDE_RATIOS / sizeof SIDE_RATIOS[0] * RATIO_RUNS;
    bool *refused = run_parallel(count, sizeof *refused, unlike_sides_run);
    for (unsigned i = 0; i < count; ++i)
        CHECK(!refused[i]);
}

/* A record the model cannot explain keeps the old constants and says why. */
static void a_bad_fit_saves_nothing(void)
{
    plant_t p;
    boot_view(&p, 12, 1.0f);
    host_model_lost_off = 1; /* The disturbance would stop the run; the subject is the fit. */
    remember_flash();
    wire_len = 0;
    CHECK(app_start_tune(host_tick) == APP_START_OK);
    for (unsigned k = 0; app_get_status()->tuning; ++k) {
        /* Both probes read a fifth low in every other 10 s. */
        p.gain[0] = p.gain[1] = k / 40U % 2U ? 0.8f : 1.0f;
        cycle(&p);
        CHECK(k < 4000);
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
    finish_fit(&p);
    CHECK(strstr(wire, "# tune kept old: error over 2.5 C, fit error "));
    CHECK(tune_outcome(NULL) == TUNE_TOO_ROUGH);
    CHECK(built_in_model() && flash_unchanged());
}

/* The control cycles a fit still needs. */
static unsigned fit_cycles_left(plant_t *p)
{
    unsigned count = 0;
    while (tune_fitting()) {
        cycle(p);
        CHECK(++count < 100000);
    }
    return count;
}

/* The fit computes only while no run is active, waits for an edit to close before saving, and gives way to
 * constants set by hand. (A stop latched after the run drops it, in app.c.) */
static void the_fit_stays_out_of_the_way(void)
{
    plant_t p;
    boot_view(&p, 12, 1.0f);
    tuning_run(&p);
    unsigned whole = fit_cycles_left(&p);
    CHECK(!built_in_model() && whole > 40U);

    /* The same run again, its fit interrupted by a hold: the hold's cycles bring it no nearer its end. */
    CHECK(settings_set_heat_model(settings_default_heat_model()) && settings_save() != SETTINGS_SAVE_FAILED);
    boot_view(&p, 12, 1.0f);
    tuning_run(&p);
    cycles(&p, 20);
    CHECK(tune_fitting());
    start_hold_at(100);
    cycles(&p, 2000);
    CHECK(tune_fitting() && built_in_model() && app_get_status()->control_enabled);
    app_stop_hold(host_tick);
    CHECK(fit_cycles_left(&p) == whole - 20U);
    finish_fit(&p);
    CHECK(!built_in_model());

    boot_view(&p, 12, 1.0f);
    CHECK(settings_set_heat_model(settings_default_heat_model()) && settings_save() != SETTINGS_SAVE_FAILED);
    tuning_run(&p);
    send(&p, "\r\n");
    send(&p, "model 31 6.5 2.1 0.0032 0.25\r\n");
    CHECK(!tune_fitting() && settings_get_heat_model()[0] == 31000000U);
    cycles(&p, 4000);
    CHECK(settings_get_heat_model()[0] == 31000000U);

    /* "model default" undoes a tune. */
    boot_view(&p, 12, 1.0f);
    tuning_run(&p);
    finish_fit(&p);
    CHECK(!built_in_model());
    send(&p, "\r\n");
    send(&p, "model default\r\n");
    CHECK(built_in_model());
}

/* Flash that will not erase leaves the old constants in use and stored, and the report says so. */
static void constants_that_cannot_be_stored_are_not_used(void)
{
    static const uint32_t mine[HEAT_CONSTANTS] = {31000000U, 6500000U, 2100000U, 3200U, 250000U};
    plant_t p;
    boot_view(&p, 12, 1.0f);
    CHECK(settings_set_heat_model(mine) && settings_save() != SETTINGS_SAVE_FAILED);
    remember_flash();
    wire_len = 0;
    tuning_run(&p);
    host_flash_fail_erase = 1;
    finish_fit(&p);
    CHECK(strstr(wire, "# tune not saved, fit error "));
    CHECK(tune_outcome(NULL) == TUNE_NOT_SAVED);
    CHECK(memcmp(settings_get_heat_model(), mine, sizeof mine) == 0 && flash_unchanged());
    host_flash_fail_erase = 0;
    app_init();
    CHECK(memcmp(settings_get_heat_model(), mine, sizeof mine) == 0);
}

/* The screen's view of a finished run: it takes nothing from the report, and a later stop or a hand-set model does
 * not turn a finished fit into a cut one. A fit that is dropped before it finishes is a cut one. */
static void the_outcome_is_read_without_taking_the_report(void)
{
    uint32_t found[HEAT_CONSTANTS] = {0};
    plant_t p;
    boot_view(&p, 12, 1.0f);
    CHECK(tune_outcome(found) == TUNE_NO_RESULT);
    wire_len = 0;
    tuning_run(&p);
    CHECK(tune_fitting() && tune_outcome(found) == TUNE_NO_RESULT && found[0] == 0U);
    while (tune_fitting()) {
        cycle(&p);
        CHECK(tune_outcome(NULL) == (tune_fitting() ? TUNE_NO_RESULT : TUNE_SAVED));
    }
    for (unsigned i = 0; i < 8U; ++i) { /* Read again and again while the report goes out. */
        CHECK(tune_outcome(found) == TUNE_SAVED);
        cycle(&p);
    }
    finish_fit(&p);
    CHECK(strstr(wire, "# tune old model ") && strstr(wire, "# tune new model ") && strstr(wire, "# tune saved, "));
    CHECK(memcmp(found, settings_get_heat_model(), sizeof found) == 0);
    send(&p, "\r\n");
    send(&p, "model default\r\n");
    CHECK(built_in_model() && tune_outcome(found) == TUNE_SAVED);
    p.code[0] = 2000; /* A stop, long after the run. */
    cycles(&p, 40);
    CHECK(supervisor_stop()->cause != STOP_NONE && tune_outcome(NULL) == TUNE_SAVED);

    boot_view(&p, 12, 1.0f);
    tuning_run(&p);
    CHECK(tune_fitting());
    p.code[0] = 2000; /* A stop after the run, before the fit has finished. */
    cycles(&p, 40);
    CHECK(!tune_fitting() && tune_outcome(NULL) == TUNE_CUT_SHORT);
}

/* RESTORE DEFAULTS and serial `model` save through one function: refused during a run, the old five kept in use and
 * stored when the write fails, and a fit under way dropped only by a set that was saved. */
static void the_model_is_saved_whole_or_not_at_all(void)
{
    static const uint32_t mine[HEAT_CONSTANTS] = {31000000U, 6500000U, 2100000U, 3200U, 250000U};
    plant_t p;
    boot_view(&p, 12, 1.0f);
    CHECK(app_save_heat_model(mine) == SETTINGS_SAVE_WRITTEN);
    remember_flash();

    start_hold_at(100);
    CHECK(app_save_heat_model(settings_default_heat_model()) == SETTINGS_SAVE_FAILED);
    CHECK(memcmp(settings_get_heat_model(), mine, sizeof mine) == 0 && flash_unchanged());
    app_stop_hold(host_tick);
    cycles(&p, 8);

    boot_view(&p, 12, 1.0f);
    CHECK(memcmp(settings_get_heat_model(), mine, sizeof mine) == 0);
    tuning_run(&p);
    host_flash_fail_erase = 1;
    CHECK(app_save_heat_model(settings_default_heat_model()) == SETTINGS_SAVE_FAILED);
    CHECK(memcmp(settings_get_heat_model(), mine, sizeof mine) == 0 && flash_unchanged() && tune_fitting());
    host_flash_fail_erase = 0;
    app_init();
    CHECK(memcmp(settings_get_heat_model(), mine, sizeof mine) == 0); /* The stored set, too. */

    boot_view(&p, 12, 1.0f);
    tuning_run(&p);
    CHECK(app_save_heat_model(settings_default_heat_model()) == SETTINGS_SAVE_WRITTEN);
    CHECK(built_in_model() && !tune_fitting() && tune_outcome(NULL) == TUNE_CUT_SHORT);
}

/* A button press and release, with the passes of the main loop that debounce it. The oven stands still. */
static void tap(uint16_t pin)
{
    for (unsigned i = 0; i < 8; ++i) {
        if (i < 4)
            GPIOB->IDR &= ~pin;
        else
            GPIOB->IDR |= pin;
        host_tick += 10U;
        app_task(host_tick);
        drain();
    }
}

/* An edit open on the screen holds the save back; closing it lets the save happen. */
static void an_open_edit_holds_the_save_back(void)
{
    plant_t p;
    boot_view(&p, 12, 1.0f);
    send(&p, "\r\n");
    send(&p, "select profile 5\r\n"); /* The first custom slot, so that OK opens the custom list. */
    tuning_run(&p);
    tap(OK_START_Pin); /* BACK, from AUTO TUNE while it fits: to SETUP. */
    CHECK(setup_selected(SET_AUTO_TUNE));
    for (unsigned i = SET_AUTO_TUNE; i < SET_BACK; ++i)
        tap(DOWN_Pin);
    tap(OK_START_Pin); /* MAIN MENU, at SETUP. */
    tap(DOWN_Pin);
    tap(DOWN_Pin);
    CHECK(main_menu(MENU_SELECT));
    tap(OK_START_Pin); /* Custom list. */
    tap(OK_START_Pin); /* RUN, EDIT, BACK. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* The editor. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Edit the temperature. */
    CHECK(ui_editing() && tune_fitting());
    cycles(&p, 4000);
    CHECK(tune_fitting() && built_in_model());
    tap(OK_START_Pin);
    CHECK(!ui_editing());
    CHECK(finish_fit(&p) < 40U && !built_in_model()); /* Only the save was left. */
}

/* The panel can start a profile while a tune runs; the profile replaces it like any hold. */
static void a_profile_from_the_panel_ends_the_tune(void)
{
    plant_t p;
    boot_view(&p, 12, 1.0f);
    remember_flash();
    CHECK(app_start_tune(host_tick) == APP_START_OK);
    cycles(&p, 400);
    app_start_profile(host_tick);
    cycles(&p, 8);
    CHECK(profiles_get_status()->active && !app_get_status()->tuning && !tune_fitting());
    app_abort_profile();
    cycles(&p, 8);
    CHECK(!app_get_status()->tuning && !app_get_status()->control_enabled && flash_unchanged());
}

static void the_tuning_run_has_its_own_time_limit(void)
{
    supervisor_cycle_t c = {.valid = {true, true}, .cj_valid = true, .control_complete = true};
    plant_t p;
    boot_view(&p, 12, 1.0f);
    uint32_t start = host_tick;
    CHECK(app_start_tune(start) == APP_START_OK);
    /* The limit the start set, fed to the supervisor alone: no tuning run lasts that long by itself. */
    for (uint32_t elapsed = 250; elapsed < SUPERVISOR_TUNE_MS; elapsed += 250) {
        c.code[0] ^= 1U;
        supervisor_step(start + elapsed, &c);
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
    supervisor_step(start + SUPERVISOR_TUNE_MS, &c);
    CHECK(supervisor_stop()->cause == STOP_TIME);
}

/* Probes that read less than the oven's real rise: how hot the oven really gets before the run is over. */
static const float FAULTS[][2] = {{1, 1}, {0.7f, 1}, {0.5f, 1}, {0, 1}, {1, 0.7f}, {1, 0.5f}, {1, 0},
                                  {0.7f, 0.7f}, {0.5f, 0.5f}};
#define FAULT_COUNT (sizeof FAULTS / sizeof FAULTS[0])
typedef struct { float hottest; unsigned length; uint8_t cause; } fault_t;

static void fault_run(unsigned index, void *out)
{
    fault_t *result = out;
    unsigned one = index % TUNED_OVENS;
    plant_t p;
    boot_view(&p, one / 3U, MAINS[one % 3U]);
    p.gain[0] = FAULTS[index / TUNED_OVENS][0];
    p.gain[1] = FAULTS[index / TUNED_OVENS][1];
    result->length = tuning_run(&p);
    result->cause = supervisor_stop()->cause;
    cycles(&p, 720); /* The elements go on heating. */
    result->hottest = p.hottest;
}

static void tuning_with_probes_that_read_low(void)
{
    static const char *const causes[] = {"none", "overtemp", "above target", "no rise", "stuck", "disagree",
                                         "probe", "cj", "time"};
    fault_t *all = run_parallel(FAULT_COUNT * TUNED_OVENS, sizeof *all, fault_run);
    printf("  left/right read  hottest true side  longest run  stops\n");
    for (unsigned f = 0; f < FAULT_COUNT; ++f) {
        float hottest = 0;
        unsigned longest = 0, count[STOP_CANNOT_FOLLOW + 1] = {0};
        for (unsigned i = f * TUNED_OVENS; i < (f + 1U) * TUNED_OVENS; ++i) {
            hottest = all[i].hottest > hottest ? all[i].hottest : hottest;
            longest = all[i].length > longest ? all[i].length : longest;
            ++count[all[i].cause];
        }
        printf("    %.1f / %.1f           %3.0f C           %4.0f s  ", FAULTS[f][0], FAULTS[f][1], hottest,
               longest * 0.25);
        for (unsigned cause = 0; cause <= STOP_TIME; ++cause)
            if (count[cause])
                printf(" %s %u", causes[cause], count[cause]);
        printf("\n");
        CHECK(longest * 250U <= SUPERVISOR_TUNE_MS && hottest < 280.0f);
        if (f == 0)
            CHECK(count[STOP_NONE] + count[STOP_NO_RISE] == TUNED_OVENS && hottest < 170.0f);
    }
}

int main(void)
{
    for (unsigned i = 0; i < OVEN_COUNT; ++i)
        if (plausible(&OVENS[i]))
            plausible_ovens[plausible_count++] = i;
    host_adc_flicker = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int failed = test_case("preheat ends when the elements are ready, before the profile clock starts",
                           preheat_waits_for_the_elements);
    failed |= test_case("a short first rise does not size the preheat", a_short_first_rise_does_not_size_the_preheat);
    failed |= test_case("preheat gives up after 30 s", preheat_gives_up_after_30_s);
    failed |= test_case("no preheat with hot elements or a falling first segment", no_preheat_when_it_is_not_needed);
    failed |= test_case("stops, stop command and pause act during preheat", stops_act_during_preheat);
    failed |= test_case("preheat cuts the first minute's error", first_minute_of_a_profile);
    failed |= test_case("tuning succeeds on every plausible oven and holds are no worse", tuning_every_oven);
    failed |= test_case("a tuning run is refused when busy, hot or stopped", a_tuning_run_starts_only_when_it_may);
    failed |= test_case("a profile started during a tune ends it", a_profile_from_the_panel_ends_the_tune);
    failed |= test_case("an unfinished tuning run saves nothing", an_unfinished_run_saves_nothing);
    failed |= test_case("a probe that never left rest saves nothing", a_probe_that_never_left_rest_saves_nothing);
    failed |= test_case("unlike sides are not taken for a stuck probe", unlike_sides_are_not_taken_for_a_stuck_probe);
    failed |= test_case("a bad fit saves nothing and says why", a_bad_fit_saves_nothing);
    failed |= test_case("constants that cannot be stored are not used", constants_that_cannot_be_stored_are_not_used);
    failed |= test_case("an open edit holds the save back", an_open_edit_holds_the_save_back);
    failed |= test_case("the screen reads the outcome without taking the report",
                        the_outcome_is_read_without_taking_the_report);
    failed |= test_case("the heater model is saved whole or not at all", the_model_is_saved_whole_or_not_at_all);
    failed |= test_case("a probe freezing during tuning changes nothing saved", a_probe_that_freezes_during_tuning);
    failed |= test_case("the fit stays out of the way of runs and hand-set constants", the_fit_stays_out_of_the_way);
    failed |= test_case("the tuning run has its own 12 minute limit", the_tuning_run_has_its_own_time_limit);
    failed |= test_case("tuning with probes that read low", tuning_with_probes_that_read_low);
    return failed;
}
