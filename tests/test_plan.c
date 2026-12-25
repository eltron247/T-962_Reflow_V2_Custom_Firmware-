/* What control.c asks of the planner, and when: the plan is watched on its way into the model. The whole
 * application runs on a simulated oven. Time is the simulated tick. */
#include "heat_model.h"
#include "plant.h"
#include "settings.h"

static unsigned plans, bends; /* bends: the plans asked to choose two powers. */
static int16_t plan_cap; /* The last plan's: not 0 in a plan for the climb into the peak. */

float __real_heat_model_plan(float ambient_c, const int16_t *target_c_x10, int16_t cap_c_x10, bool bend);
float __wrap_heat_model_plan(float ambient_c, const int16_t *target_c_x10, int16_t cap_c_x10, bool bend);
float __wrap_heat_model_plan(float ambient_c, const int16_t *target_c_x10, int16_t cap_c_x10, bool bend)
{
    ++plans;
    bends += bend;
    plan_cap = cap_c_x10;
    return __real_heat_model_plan(ambient_c, target_c_x10, cap_c_x10, bend);
}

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

static bool running(void) { return supervisor_stop()->cause == STOP_NONE && profiles_get_status()->active; }

/* ---- A plan for the climb is not held past it ---- */

/* 200 C at the end of a 40 s climb, then down to 190 C, where heating goes on. One run for each of the four places the
 * peak can have among the once-a-second plans: one longer tick moves the profile's clock against them. */
static const profile_step_t PEAK_AND_HOLD[] = {{1720, 90000}, {2000, 40000}, {1900, 5000}, {1900, 30000}};

static void climb_plan_ends_with_the_climb(void)
{
    for (unsigned phase = 0; phase < 4U; ++phase) {
        plant_t p;
        plant_reset(&p, &OVENS[24], 1.25f, 0.81f);
        app_init();
        start_steps(PEAK_AND_HOLD, 4);
        while (running() && (profiles_get_status()->preheating || profiles_get_status()->elapsed_ms < 60000U))
            plant_cycle(&p);
        host_tick += 250U * phase;
        while (running() && profiles_coast_cap_c_x10() == 0)
            plant_cycle(&p);
        CHECK(running());
        unsigned before = plans;
        int16_t cap = 0;
        unsigned duty = 0;
        while (running() && profiles_coast_cap_c_x10() != 0) {
            before = plans;
            cap = plan_cap;
            duty = control_get_status()->heat_duty_percent;
            plant_cycle(&p);
        }
        CHECK(running() && cap != 0 && profiles_get_status()->heat_allowed);
        printf("  phase %u: %u %% in the climb's last cycle, %s plan and %u %% as it closes\n", phase, duty,
               plans != before ? "a new" : "no", control_get_status()->heat_duty_percent);
        CHECK(plans == before + 1U && plan_cap == 0);
    }
}

/* ---- The climb is planned as one only while both probes rise ---- */

static const profile_step_t LONG_CLIMB[] = {{1500, 100000}, {2300, 160000}};

/* A cold junction of 30 C, and in a long climb a left code that from 180.7 C on only bounces: 1028 for three
 * cycles, 1037 for five, which the filter turns into 180.7 to 181.3 C every 2 s. The right probe goes on rising. */
static void a_bouncing_probe_is_not_rising(void)
{
    plant_t p;
    plant_reset(&p, &OVENS[23], 1.25f, 1.0f);
    uint16_t cj = 1500;
    while (temps_cold_junction_mv_to_temp_c_x10((uint32_t)cj * 3300U / 4095U) != 300 && cj < 2500)
        ++cj;
    CHECK(cj < 2500);
    host_adc[6] = cj;
    app_init();
    start_steps(LONG_CLIMB, 2);
    unsigned healthy = 0;
    while (running() && (profiles_coast_cap_c_x10() == 0 || host_adc[0] < 1028U)) {
        unsigned before = plans;
        plant_cycle(&p);
        healthy += plans != before && plan_cap != 0;
    }
    CHECK(running() && healthy > 0U);
    unsigned judged = 0, climbing = 0;
    for (unsigned k = 0; running() && profiles_coast_cap_c_x10() != 0; ++k) {
        p.code[0] = k % 8U < 3U ? 1028 : 1037;
        unsigned before = plans;
        plant_cycle(&p);
        /* The filtered reading still lags the climb when the bouncing starts, and rises to the bounce's high over
         * the first periods: those are rises. */
        if (k >= 48U && plans != before) {
            ++judged;
            climbing += plan_cap != 0;
        }
    }
    printf("  %u plans with the left bouncing, %u of them for the climb; %u before it\n", judged, climbing, healthy);
    CHECK(judged > 10U && climbing == 0U);
}

/* A climb from the start, with the readings set by hand. */
static const profile_step_t ALL_CLIMB[] = {{2300, 200000}};
#define CODE_180_C 1077 /* 157 C over the plant's cold junction. */

static void set_codes(plant_t *p, int code) { p->code[0] = p->code[1] = code; }

/* Both codes rise 0.6 C a second until a plan is for the climb; true if that came below the given reading. */
static bool rises_into_a_climb_plan(plant_t *p, int code, float below)
{
    plan_cap = 0;
    while (running() && plan_cap == 0 && shown_average() < below) {
        set_codes(p, code++);
        plant_cycle(p);
    }
    CHECK(running());
    return plan_cap != 0;
}

static float risen(plant_t *p)
{
    plant_reset(p, &OVENS[23], 1.0f, 1.0f);
    host_preheat_off = 1; /* The clock starts at once. */
    host_model_lost_off = 1; /* No oven gives these readings. */
    set_codes(p, CODE_180_C);
    plant_sample(p);
    app_init();
    for (unsigned k = 0; k < 40; ++k)
        plant_cycle(p);
    start_steps(ALL_CLIMB, 1);
    for (int code = CODE_180_C; code < CODE_180_C + 60; ++code) {
        set_codes(p, code);
        plant_cycle(p);
    }
    CHECK(running() && plan_cap != 0);
    return shown_average();
}

/* A fall of 5 C, then a rise: it counts long before the earlier high is passed. */
static void a_rise_after_a_fall_counts(void)
{
    plant_t p;
    float high = risen(&p);
    for (unsigned k = 0; k < 40; ++k) {
        set_codes(&p, CODE_180_C + 60 - 34);
        plant_cycle(&p);
    }
    CHECK(running() && plan_cap == 0);
    CHECK(rises_into_a_climb_plan(&p, CODE_180_C + 60 - 34, high - 1.0f));
}

/* A second run 2 C under where the first one ended: less than a fall, and its rise counts at once. */
static void a_new_run_counts_its_own_rise(void)
{
    plant_t p;
    float high = risen(&p);
    app_abort_profile();
    for (unsigned k = 0; k < 40; ++k) {
        set_codes(&p, CODE_180_C + 60 - 14);
        plant_cycle(&p);
    }
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
    CHECK(rises_into_a_climb_plan(&p, CODE_180_C + 60 - 14, high));
}

/* ---- Two powers ahead of a bend, on a tuned oven only ---- */

/* A millionth off the built-in constants: what AUTO TUNE leaves behind differs from the built-in set, and so little
 * changes nothing else. */
static void tune_a_little(void)
{
    uint32_t constants[HEAT_CONSTANTS];
    memcpy(constants, settings_default_heat_model(), sizeof constants);
    ++constants[0];
    CHECK(settings_set_heat_model(constants));
}

/* How far SN63PB37 falls behind its setpoint around 90 s, where its rise flattens from the preheat to the soak. The
 * constants are the built-in ones, or a tuned oven's. */
static float corner_lag(bool tuned)
{
    plant_t p;
    plant_reset(&p, &OVENS[24], 1.25f, 1.0f);
    app_init();
    if (tuned)
        tune_a_little();
    profiles_select_builtin(PROFILE_BUILTIN_SN63PB37);
    app_toggle_profile(host_tick);
    const profile_status_t *profile = profiles_get_status();
    float lag = 0.0f;
    while (running() && (profile->preheating || profile->elapsed_ms < 120000U)) {
        plant_cycle(&p);
        float behind = profile->current_target_c_x10 * 0.1f - shown_average();
        if (!profile->preheating && profile->elapsed_ms >= 60000U && behind > lag)
            lag = behind;
    }
    CHECK(running());
    return lag;
}

static void a_tuned_oven_gains_at_a_bend(void)
{
    float untuned = corner_lag(false);
    CHECK(plans > 0U && bends == 0U);
    float tuned = corner_lag(true);
    printf("  corner lag %.1f C with the built-in constants, %.1f C tuned, %u plans with two powers\n", untuned, tuned,
           bends);
    CHECK(bends > 0U && tuned < untuned - 1.0f);
}

/* SN63PB37's first two steps as a custom profile, then a climb to 220 C: the rise flattens at 90 s. */
static const profile_step_t CUSTOM_BEND[] = {{1300, 90000}, {1600, 80000}, {2200, 60000}};

static void a_custom_profile_plans_one_power(void)
{
    plant_t p;
    plant_reset(&p, &OVENS[24], 1.25f, 1.0f);
    app_init();
    tune_a_little();
    start_steps(CUSTOM_BEND, 3);
    while (running() && (profiles_get_status()->preheating || profiles_get_status()->elapsed_ms < 120000U))
        plant_cycle(&p);
    CHECK(running());
    printf("  %u plans, %u of them with two powers\n", plans, bends);
    CHECK(plans > 0U && bends == 0U);
}

/* From 55 s of SN63PB37, short of its bend at 90 s, both codes only flicker by a count, which is no rise. The
 * profile clock waits for the oven there, with the bend ahead. */
static void probes_not_rising_plan_one_power(void)
{
    plant_t p;
    plant_reset(&p, &OVENS[24], 1.25f, 1.0f);
    app_init();
    tune_a_little();
    host_model_lost_off = 1; /* No oven gives these readings. */
    profiles_select_builtin(PROFILE_BUILTIN_SN63PB37);
    app_toggle_profile(host_tick);
    while (running() && (profiles_get_status()->preheating || profiles_get_status()->elapsed_ms < 55000U))
        plant_cycle(&p);
    CHECK(running() && bends > 0U); /* Two powers while they rose. */
    const int held[2] = {host_adc[0], host_adc[2]};
    unsigned judged = 0, two = 0;
    for (unsigned k = 0; running() && k < 200U; ++k) {
        unsigned before = plans, bends_before = bends;
        p.code[0] = held[0] + (int)(k & 1U);
        p.code[1] = held[1] + (int)(k & 1U);
        plant_cycle(&p);
        /* The filtered reading goes on rising for some cycles after the codes stop. */
        if (k >= 48U && plans != before && profiles_flattens_ahead()) {
            ++judged;
            two += bends != bends_before;
        }
    }
    CHECK(running());
    printf("  %u plans with the bend ahead and no rise, %u of them with two powers\n", judged, two);
    CHECK(judged > 10U && two == 0U);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0); /* Forked cases must not repeat buffered lines. */
    int failed = 0;
    failed |= test_case("a plan for the climb is not held past it", climb_plan_ends_with_the_climb);
    failed |= test_case("a probe that only bounces is not rising", a_bouncing_probe_is_not_rising);
    failed |= test_case("a rise after a fall counts", a_rise_after_a_fall_counts);
    failed |= test_case("a new run counts its own rise", a_new_run_counts_its_own_rise);
    failed |= test_case("a tuned oven gains at a bend, an untuned one plans one power", a_tuned_oven_gains_at_a_bend);
    failed |= test_case("a custom profile plans one power at a bend", a_custom_profile_plans_one_power);
    failed |= test_case("probes that are not rising plan one power at a bend", probes_not_rising_plan_one_power);
    return failed;
}
