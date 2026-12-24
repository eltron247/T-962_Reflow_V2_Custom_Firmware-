#include "app.h"
#include "control.h"
#include "heat_model.h"
#include "main.h"
#include "profiles.h"
#include "sensors.h"
#include "settings.h"
#include "supervisor.h"
#include "temps.h"
#include "test.h"

/* Stored heat: the model-based controller eases off while the elements still hold what will carry the oven to
 * its target. Time here is the simulated tick. */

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

/* Open loop: the rows are what the oven did with heat on until 48 s, when the old firmware cut it at 75 C and the
 * average still climbed to 91.5 C. The controller must have let go far earlier. */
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
    int eased_average = 0, last_heat_average = 0;
    for (uint32_t ms = 250; ms <= 59100U; ms += 250) {
        measured_readings(ms);
        advance(start + ms - host_tick);
        CHECK(supervisor_stop()->cause == STOP_NONE);
        if (!eased_average && control_get_status()->heat_duty_percent < 100)
            eased_average = average();
        else if (!eased_average)
            CHECK(heat());
        if (heat())
            last_heat_average = average();
    }
    printf("  replay: eased off with the average at %d.%d C, last heat at %d.%d C\n", eased_average / 10,
           eased_average % 10, last_heat_average / 10, last_heat_average % 10);
    CHECK(eased_average >= 300 && eased_average <= 450);
    CHECK(last_heat_average <= 500);
}

/* One ADC count of noise on both probes together, held for 1 to 24 cycles each way, at every level from 2 C below
 * the target to above it. The heater is modulated, so it switches, but never for less than a second. */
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
            unsigned changed = 0;
            bool was_on = false;
            for (unsigned i = 0; i < 200; ++i) {
                uint16_t raw = (uint16_t)(low + (i / half & 1U));
                counts(raw, raw);
                cycle();
                if (i > 0 && heat() != was_on) {
                    if (changed && i - changed < 4)
                        fprintf(stderr, "level %d counts, half period %u: a %u-cycle period\n", level, half,
                                i - changed);
                    CHECK(!changed || i - changed >= 4);
                    changed = i;
                }
                was_on = heat();
                CHECK(supervisor_stop()->cause == STOP_NONE);
            }
        }
    }
}

static void steady_noise_hold(void) { steady_noise(false); }
static void steady_noise_profile(void) { steady_noise(true); }

static void fan_uses_plain_average(void)
{
    host_model_lost_off = 1; /* These temperatures jump: no oven does that. */
    readings(1000, 1000);
    app_init();
    start_hold(1000);
    cycle();
    CHECK(!fan());
    const int over = 1000 + 2 * settings_get()->control_deadband_c_x10 + 5;
    readings(over, over);
    cycle();
    CHECK(fan() && !heat());
    readings(995, 995);
    cycle();
    CHECK(!fan());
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

/* Not heating: near its target the heater is modulated, so no unbroken 60 s of heat comes. The model sees
 * instead that the heat it gave never showed, and stops the run. */
static void dead_heater(bool cooling)
{
    const uint16_t level = (uint16_t)(probe(1000) - 10); /* About 1.5 C under the target. */
    counts(level, level);
    app_init();
    start_hold(1000);
    unsigned heated = 0;
    /* The bound only ends a test whose stop never comes; all of it is simulated time. */
    for (unsigned i = 0; i < 4000 && supervisor_stop()->cause == STOP_NONE; ++i) {
        uint16_t raw = (uint16_t)(cooling ? level - i / 8U : level + (i / 16U & 1U));
        counts(raw, raw);
        cycle();
        heated += heat();
    }
    CHECK(heated > 0);
    CHECK(supervisor_stop()->cause == STOP_NO_RISE && !heat() && fan());
}

static void dead_heater_noisy(void) { dead_heater(false); }
static void dead_heater_cooling(void) { dead_heater(true); }

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0); /* Forked cases must not repeat buffered lines. */
    int failed = 0;
    failed |= test_case("measured 75 C run: the heater lets go long before the target", replay_measured_run);
    failed |= test_case("one count of noise at a hold target does not chatter", steady_noise_hold);
    failed |= test_case("one count of noise on a flat profile does not chatter", steady_noise_profile);
    failed |= test_case("the fan rules use the plain average", fan_uses_plain_average);
    failed |= test_case("a shorted left probe stops while the right climbs", shorted_left_probe);
    failed |= test_case("noisy dead heater still stops as not heating", dead_heater_noisy);
    failed |= test_case("cooling dead heater still stops as not heating", dead_heater_cooling);
    return failed;
}
