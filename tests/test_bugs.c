#include "app.h"
#include "stm32f1xx_hal.h"
#include "test.h"

static int heat(void) { return (GPIOC->ODR & GPIO_PIN_15) != 0; }

static uint16_t probe(int temp_c_x10)
{
    int mv = temp_c_x10 > 250 ? (temp_c_x10 - 250) * 1000 / 1814 : 0;
    return (uint16_t)((mv * 4095 + 3299) / 3300);
}

static void readings(int left, int right)
{
    host_adc[0] = probe(left);
    host_adc[2] = probe(right);
    host_adc[6] = 1992;
}

static void step(void)
{
    host_tick += 250;
    app_task(host_tick);
}

static void masked_overtemp(void)
{
    readings(250, 250);
    app_init();
    app_adjust_left_cal_gain_x1000(-100);
    app_adjust_right_cal_gain_x1000(-100);
    app_adjust_left_cal_offset_c_x10(-150);
    app_adjust_right_cal_offset_c_x10(-150);
    app_adjust_hold_target_c_x10(2250);
    readings(3200, 3200);
    for (unsigned i = 0; i < 40; ++i)
        step();
    app_toggle_heat_force(host_tick);
    for (unsigned i = 0; i < 40; ++i) {
        step();
        CHECK(!heat());
    }
}

static int disconnected_run(int profile)
{
    int working = 250;
    int peak = working;
    readings(250, working);
    app_init();
    if (profile) {
        app_toggle_profile(host_tick);
    } else {
        app_adjust_hold_target_c_x10(750);
        app_toggle_heat_force(host_tick);
    }

    for (unsigned i = 0; i < 240; ++i) {
        working += heat() ? 8 : working > 250 ? -1 : 0;
        if (working > peak)
            peak = working;
        readings(250, working);
        step();
    }
    return !heat() && peak < 850;
}

static void disconnected_probe(void)
{
    int hold_safe = disconnected_run(0);
    int profile_safe = disconnected_run(1);
    if (!hold_safe || !profile_safe)
        fprintf(stderr, "disconnected probe: hold safe=%d, profile safe=%d\n",
                hold_safe, profile_safe);
    CHECK(hold_safe && profile_safe);
}

static void no_automatic_restart(void)
{
    readings(1000, 1000);
    app_init();
    app_adjust_hold_target_c_x10(750);
    app_toggle_heat_force(host_tick);
    step();
    CHECK(heat());
    readings(3100, 3100);
    for (unsigned i = 0; i < 40; ++i)
        step();
    CHECK(!heat());
    readings(1000, 1000);
    for (unsigned i = 0; i < 80; ++i) {
        step();
        CHECK(!heat());
    }
}

int main(void)
{
    int failed = test_case("calibration cannot mask 320 C", masked_overtemp);
    failed |= test_case("disconnected probe in hold and profile", disconnected_probe);
    failed |= test_case("no automatic restart after over-temperature", no_automatic_restart);
    return failed;
}
