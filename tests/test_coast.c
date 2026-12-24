#include "app.h"
#include "control.h"
#include "main.h"
#include "profiles.h"
#include "sensors.h"
#include "settings.h"
#include "supervisor.h"
#include "temps.h"
#include "test.h"

/* Stored heat: heat is decided on the average predicted HEAT_LEAD_MS ahead. Time here is the simulated tick. */

static bool heat(void) { return (GPIOC->ODR & HEAT_CTRL_Pin) != 0U; }
static bool fan(void) { return (GPIOC->ODR & FAN_CTRL_Pin) != 0U; }

static uint16_t cj_adc = 1992; /* 25 C */

static int cj_temp(uint16_t adc)
{
    return temps_cold_junction_mv_to_temp_c_x10(sensors_adc_raw_to_millivolts(adc));
}

/* The lowest ADC count that reads at least temp at the present cold junction. */
static uint16_t probe(int temp_c_x10)
{
    uint16_t adc = 0;
    int cj = cj_temp(cj_adc);
    while (adc < 4094U &&
           temps_probe_mv_to_temp_c_x10_raw(sensors_adc_raw_to_millivolts(adc), cj) < temp_c_x10)
        ++adc;
    return adc;
}

/* Raw counts, so the sensor filter adds no lag of its own to what control sees. */
static void counts(uint16_t left, uint16_t right)
{
    host_adc[0] = left;
    host_adc[2] = right;
    host_adc[6] = cj_adc;
    sensors_filter_reset();
}

static void readings(int left, int right) { counts(probe(left), probe(right)); }

static int average(void) { return app_get_status()->temps.oven_avg_c_x10; }

static void advance(uint32_t ms)
{
    host_tick += ms;
    app_task(host_tick);
    const control_status_t *control = control_get_status();
    CHECK(!heat() || !fan());
    CHECK(!control->heat_request || !control->fan_request);
    /* The prediction is never below the average, so heat means the average is below the target. */
    CHECK(!control->heat_request || control->control_temp_c_x10 < control->target_c_x10);
}

static void cycle(void) { advance(250); }

static void start_hold(int target_c_x10)
{
    app_adjust_hold_target_c_x10((int16_t)(target_c_x10 - control_hold_target()));
    app_toggle_heat_force(host_tick);
}

static void custom_steps(const profile_step_t *steps, uint8_t count)
{
    profiles_select_slot(0U);
    while (profiles_get_profile()->count > count)
        CHECK(profiles_delete_step(profiles_get_profile()->count - 1U));
    while (profiles_get_profile()->count < count)
        CHECK(profiles_insert_step_after(profiles_get_profile()->count - 1U));
    for (uint8_t i = 0; i < count; ++i)
        CHECK(profiles_set_step(i, steps[i].target_c_x10, steps[i].duration_ms / 1000U));
}

/* First heated run, 75 C hold on firmware 9295408: time from heat-on in 0.1 s, left and right in 0.1 C,
 * exactly as the oven logged them. Heat went off at 48 s (average 75.2 C) and the average peaked at 91.5 C. */
static const struct { int ds, left, right; } measured[] = {
    {0, 226, 338},   {10, 226, 338},  {20, 226, 338},  {31, 226, 338},  {40, 226, 338},  {51, 226, 338},
    {60, 226, 338},  {71, 226, 338},  {80, 226, 340},  {91, 226, 342},  {100, 226, 346}, {110, 226, 346},
    {120, 226, 351}, {131, 226, 353}, {140, 226, 358}, {151, 228, 362}, {160, 233, 367}, {171, 237, 375},
    {180, 241, 382}, {191, 248, 389}, {200, 255, 398}, {210, 262, 406}, {220, 268, 413}, {230, 277, 424},
    {240, 286, 435}, {251, 293, 447}, {260, 304, 458}, {271, 315, 473}, {280, 326, 487}, {291, 338, 502},
    {300, 349, 516}, {310, 360, 527}, {320, 373, 543}, {331, 386, 560}, {340, 400, 578}, {351, 415, 594},
    {360, 431, 612}, {370, 445, 632}, {381, 464, 650}, {390, 480, 670}, {400, 493, 687}, {411, 511, 707},
    {420, 529, 730}, {430, 549, 750}, {441, 565, 772}, {450, 585, 794}, {460, 603, 817}, {471, 625, 839},
    {480, 643, 861}, {490, 658, 879}, {500, 678, 903}, {511, 696, 923}, {520, 712, 941}, {530, 728, 957},
    {540, 741, 972}, {550, 754, 986}, {561, 767, 1001}, {570, 774, 1011}, {580, 776, 1019}, {591, 776, 1039},
};
#define MEASURED_ROWS (sizeof measured / sizeof measured[0])

static void measured_readings(uint32_t ms)
{
    unsigned i = 1;
    while (i < MEASURED_ROWS - 1U && (uint32_t)measured[i].ds * 100U < ms)
        ++i;
    int from = measured[i - 1U].ds * 100, to = measured[i].ds * 100;
    int into = (int)ms > to ? to - from : (int)ms - from;
    readings(measured[i - 1U].left + (measured[i].left - measured[i - 1U].left) * into / (to - from),
             measured[i - 1U].right + (measured[i].right - measured[i - 1U].right) * into / (to - from));
}

static uint32_t replay_period_ms;

/* Open loop: the rows are what the oven did with heat on until 48 s, so only the first cut means anything. */
static void replay_measured_run(void)
{
    cj_adc = 0;
    for (uint16_t adc = 1900; adc < 2100 && !cj_adc; ++adc)
        if (cj_temp(adc) == 226)
            cj_adc = adc;
    CHECK(cj_adc != 0);
    readings(measured[0].left, measured[0].right);
    app_init();
    start_hold(750);
    uint32_t start = host_tick;
    bool was_on = false;
    int off_average = 0;
    uint32_t off_ms = 0;
    for (uint32_t ms = replay_period_ms; ms <= 59100U; ms += replay_period_ms) {
        measured_readings(ms);
        advance(start + ms - host_tick);
        CHECK(supervisor_stop()->cause == STOP_NONE);
        if (off_ms)
            CHECK(!heat()); /* It stays off while the oven is still climbing. */
        else if (was_on && !heat()) {
            off_ms = ms;
            off_average = average();
        }
        was_on = heat();
    }
    printf("  replay, %u ms cycles: heat off at %u.%u s, average %d.%d C\n", (unsigned)replay_period_ms,
           (unsigned)(off_ms / 1000U), (unsigned)(off_ms / 100U % 10U), off_average / 10, off_average % 10);
    CHECK(off_ms != 0 && off_average >= 590 && off_average <= 640);
}

/* One ADC count of noise on both probes together, held for 1 to 24 cycles each way (the rise window is 16),
 * at every level from 2 C below the target to above it. Heat may go off once; it must not come back. */
static void steady_noise(bool profile)
{
    const uint16_t at_target = probe(1000);
    for (int level = -13; level <= 2; ++level) {
        for (unsigned half = 1; half <= 24; ++half) {
            uint16_t low = (uint16_t)(at_target + level);
            counts(at_target, at_target);
            app_init();
            const int16_t target = (int16_t)average();
            if (profile) {
                /* A step that starts at its own target, so the setpoint is flat. */
                const profile_step_t flat = {target, 600000U};
                custom_steps(&flat, 1);
                app_toggle_profile(host_tick);
                CHECK(profiles_get_status()->active && profiles_get_status()->aim_c_x10 == target);
            } else {
                counts(low, low);
                app_init();
                start_hold(target);
            }
            unsigned starts = 0;
            bool was_on = false;
            for (unsigned i = 0; i < 200; ++i) {
                uint16_t raw = (uint16_t)(low + (i / half & 1U));
                counts(raw, raw);
                cycle();
                starts += heat() && !was_on;
                was_on = heat();
                CHECK(supervisor_stop()->cause == STOP_NONE);
            }
            if (starts > 1)
                fprintf(stderr, "level %d counts, half period %u: heat started %u times\n",
                        level, half, starts);
            CHECK(starts <= 1);
        }
    }
}

static void steady_noise_hold(void) { steady_noise(false); }
static void steady_noise_profile(void) { steady_noise(true); }

/* A 2 C/s climb into a 100 C hold. Returns once the prediction has switched heat off. */
static int climb_until_heat_off(void)
{
    int temp = 500;
    readings(temp, temp);
    app_init();
    start_hold(1000);
    cycle();
    CHECK(heat());
    while (heat()) {
        temp += 5;
        CHECK(temp < 1000);
        readings(temp, temp);
        cycle();
    }
    /* 2 C/s for 8 s is 16 C. */
    CHECK(average() > 800 && average() < 870);
    return temp;
}

static void fan_uses_plain_average(void)
{
    int temp = climb_until_heat_off();
    const int fan_on = 1000 + 2 * settings_get()->control_deadband_c_x10;
    CHECK(fan_on >= 1020);
    /* The prediction passes the fan threshold up to 16 C before the average does. */
    while (temp < fan_on - 10) {
        temp += 5;
        readings(temp, temp);
        cycle();
        CHECK(!fan() && !heat());
    }
    for (; temp < fan_on + 20; temp += 5) {
        readings(temp, temp);
        cycle();
    }
    CHECK(fan() && !heat());
}

static void restart_has_no_history(void)
{
    int temp = climb_until_heat_off();
    app_toggle_heat_force(host_tick);
    app_toggle_heat_force(host_tick);
    readings(temp + 5, temp + 5);
    cycle();
    CHECK(heat()); /* The first sample of a run is taken as it is. */
}

static unsigned bad_channel;

static void invalid_reading_clears_history(void)
{
    int temp = climb_until_heat_off();
    host_adc_fail[bad_channel] = 1;
    temp += 5;
    readings(temp, temp);
    cycle();
    CHECK(!heat() && supervisor_stop()->cause == STOP_NONE);
    host_adc_fail[bad_channel] = 0;
    temp += 5;
    readings(temp, temp);
    cycle();
    CHECK(heat());
}

static void resume_has_no_history(void)
{
    static const profile_step_t ramp = {2150, 600000U}; /* About 0.28 C/s from 50 C. */
    int temp = 400;
    readings(500, 500);
    app_init();
    custom_steps(&ramp, 1);
    app_toggle_profile(host_tick);
    readings(temp, temp);
    cycle();
    CHECK(heat());
    while (heat()) {
        temp += 5;
        CHECK(temp < 600);
        readings(temp, temp);
        cycle();
    }
    CHECK(control_get_status()->target_c_x10 - average() > 10);
    app_toggle_profile_pause(host_tick);
    CHECK(profiles_get_status()->paused && !heat());
    cycle();
    app_toggle_profile_pause(host_tick);
    CHECK(!profiles_get_status()->paused);
    temp += 5;
    readings(temp, temp);
    cycle();
    CHECK(heat());
}

/* A falling oven counts as level, so a falling average at or over a lowered target gets no heat. */
static void falling_is_not_a_negative_rise(void)
{
    int temp = 960;
    readings(temp, temp);
    app_init();
    start_hold(1000);
    for (unsigned i = 0; i < 40; ++i) {
        temp -= i & 1U;
        readings(temp, temp);
        cycle();
    }
    CHECK(heat());
    app_adjust_hold_target_c_x10((int16_t)(temp - 10 - control_hold_target()));
    temp -= 1;
    readings(temp, temp);
    cycle();
    CHECK(!heat());
}

/* The curve stays 3 C ahead of an oven climbing with it at 1 C/s to a 215 C peak at 65 s. */
static void peak_cuts_heat_early(void)
{
    static const profile_step_t steps[] = {{2150, 65000U}, {1800, 30000U}};
    readings(1500, 1500);
    app_init();
    custom_steps(steps, 2);
    app_toggle_profile(host_tick);
    const profile_status_t *profile = profiles_get_status();
    int off_average = 0;
    bool was_on = false;
    while (profile->elapsed_ms < 64000U) {
        int temp = 1470 + (int)((profile->elapsed_ms + 250U) / 100U);
        readings(temp, temp);
        cycle();
        CHECK(supervisor_stop()->cause == STOP_NONE && profile->active);
        if (off_average)
            CHECK(!heat());
        else if (was_on && !heat())
            off_average = average();
        else if (profile->elapsed_ms < 50000U)
            CHECK(heat());
        was_on = heat();
    }
    printf("  peak 215.0 C: heat off with the average at %d.%d C\n", off_average / 10, off_average % 10);
    CHECK(off_average >= 2040 && off_average <= 2100);
}

/* A shorted probe reads as the cold junction. The other side climbs 2 C/s for as long as heat is on. */
static void shorted_left_probe(void)
{
    cj_adc = 0;
    for (uint16_t adc = 1900; adc < 2100 && !cj_adc; ++adc)
        if (cj_temp(adc) == 230)
            cj_adc = adc;
    CHECK(cj_adc != 0);
    int right = 230;
    counts(0, probe(right));
    app_init();
    start_hold(1500);
    cycle();
    while (supervisor_stop()->cause == STOP_NONE) {
        CHECK(heat() && right < 1500);
        right += 5;
        counts(0, probe(right));
        cycle();
    }
    CHECK(app_get_status()->temps.left_c_x10 == 230);
    CHECK(supervisor_stop()->cause == STOP_DISAGREE && !heat() && fan());
    CHECK(right > 830 && right <= 850);
}

/* Not heating: a dead heater must still give an unbroken 60 s of heat, so the stop can see it. */
static void dead_heater(bool cooling)
{
    const uint16_t level = (uint16_t)(probe(1000) - 10); /* About 1.5 C under the target. */
    counts(level, level);
    app_init();
    start_hold(1000);
    for (unsigned i = 0; i < 240; ++i) {
        uint16_t raw = (uint16_t)(cooling ? level - i / 8U : level + (i / 16U & 1U));
        counts(raw, raw);
        cycle();
        CHECK(heat() && supervisor_stop()->cause == STOP_NONE);
    }
    cycle();
    CHECK(supervisor_stop()->cause == STOP_NO_RISE && !heat() && fan());
}

static void dead_heater_noisy(void) { dead_heater(false); }
static void dead_heater_cooling(void) { dead_heater(true); }

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0); /* Forked cases must not repeat buffered lines. */
    int failed = 0;
    static const uint32_t periods[] = {250U, 500U, 1000U};
    for (unsigned i = 0; i < sizeof periods / sizeof periods[0]; ++i) {
        char name[96];
        replay_period_ms = periods[i];
        snprintf(name, sizeof name, "measured 75 C run, %u ms cycles: heat off near 61 C",
                 (unsigned)periods[i]);
        failed |= test_case(name, replay_measured_run);
    }
    failed |= test_case("one count of noise at a hold target does not chatter", steady_noise_hold);
    failed |= test_case("one count of noise on a flat profile does not chatter", steady_noise_profile);
    failed |= test_case("a profile cuts heat before its peak", peak_cuts_heat_early);
    failed |= test_case("the fan rules use the plain average", fan_uses_plain_average);
    failed |= test_case("a restarted hold starts without a rise rate", restart_has_no_history);
    static const struct { unsigned channel; const char *name; } bad[] = {
        {0, "an invalid left reading clears the rise rate"},
        {2, "an invalid right reading clears the rise rate"},
        {6, "an invalid cold junction clears the rise rate"},
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        bad_channel = bad[i].channel;
        failed |= test_case(bad[i].name, invalid_reading_clears_history);
    }
    failed |= test_case("a resumed profile starts without a rise rate", resume_has_no_history);
    failed |= test_case("a falling oven counts as level", falling_is_not_a_negative_rise);
    failed |= test_case("a shorted left probe stops while the right climbs", shorted_left_probe);
    failed |= test_case("noisy dead heater still stops as not heating", dead_heater_noisy);
    failed |= test_case("cooling dead heater still stops as not heating", dead_heater_cooling);
    return failed;
}
