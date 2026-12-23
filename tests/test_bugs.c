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

static void custom_profile_boot_defaults(void)
{
    /* Version 3, CRC-16 0x020e over the 56-byte payload, sequence 1. */
    static const uint8_t legacy_record[64] = {
        0x03, 0x00, 0x0e, 0x02, 0x01, 0x00, 0x00, 0x00,
        [8] = 'L', 'E', 'G', 'A', 'C', 'Y',
        [20] = 0xd6, 0x06,             /* Step 1 target: 175.0 C. */
        [24] = 0x30, 0x75,             /* Step 1 duration: 30,000 ms. */
        [60] = 1                       /* Step count. */
    };
    static const profile_step_t default_steps[] = {
        {1200, 90000U}, {1500, 90000U}, {2200, 45000U}, {1800, 60000U}
    };

    memcpy(host_eeprom + 0x00c0U, legacy_record, sizeof legacy_record);
    readings(250, 250);
    app_init();
    profiles_select_saved();

    const profile_t *profile = profiles_get_profile();
    CHECK(!strcmp(profile->name, "SAC305"));
    CHECK(profile->step_count == sizeof default_steps / sizeof default_steps[0]);
    for (unsigned i = 0; i < profile->step_count; ++i) {
        CHECK(profile->steps[i].target_c_x10 == default_steps[i].target_c_x10);
        CHECK(profile->steps[i].duration_ms == default_steps[i].duration_ms);
    }
    CHECK(host_eeprom_reads == 0);
}

int main(void)
{
    int failed = test_case("calibration cannot mask 320 C", masked_overtemp);
    failed |= test_case("disconnected probe in hold and profile", disconnected_probe);
    failed |= test_case("no automatic restart after over-temperature", no_automatic_restart);
    failed |= test_case("custom profile boots with defaults despite valid legacy EEPROM record",
                        custom_profile_boot_defaults);
    return failed;
}
