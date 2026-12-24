#include "app.h"
#include "supervisor.h"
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
    host_adc_flicker = 1;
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
    /* The sides-disagree stop must end it. The left reads 25 C, so the limit is met at a right of 85 C; the
     * sensor filter and the three cycles add under 10 C at this simulated 3.2 C/s. */
    return !heat() && supervisor_stop()->cause == STOP_DISAGREE && peak < 950;
}

static void disconnected_probe(void)
{
    /* The disconnected side halves the average's rise, which the model also reads as a fault. This case
     * is about the sides-disagree stop. */
    host_model_lost_off = 1;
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

static void builtin_curve_steps(void)
{
    static const struct { uint8_t step_count; profile_step_t steps[5]; }
        expected[PROFILE_BUILTIN_COUNT] = {
        [PROFILE_BUILTIN_SN63PB37] = {
            .step_count = 4,
            .steps = {{1100, 90000U}, {1400, 90000U}, {2050, 35000U}, {1700, 50000U}}
        },
        [PROFILE_BUILTIN_SN60PB40] = {
            .step_count = 4,
            .steps = {{1100, 90000U}, {1450, 90000U}, {2100, 40000U}, {1700, 50000U}}
        },
        [PROFILE_BUILTIN_SAC305] = {
            .step_count = 4,
            .steps = {{1200, 90000U}, {1500, 90000U}, {2150, 45000U}, {1800, 60000U}}
        },
        [PROFILE_BUILTIN_LOWTEMP] = {
            .step_count = 4,
            .steps = {{1000, 90000U}, {1300, 90000U}, {1800, 50000U}, {1500, 50000U}}
        },
        [PROFILE_BUILTIN_NC191AX50] = {
            .step_count = 5,
            .steps = {{1000, 30000U}, {1500, 90000U}, {1830, 30000U}, {2150, 60000U}, {1830, 30000U}}
        }
    };

    profiles_init();
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        profiles_select_builtin((profile_builtin_id_t)id);
        const profile_t *profile = profiles_get_profile();
        CHECK(expected[id].step_count > 0 && profiles_segment_count(profile) == expected[id].step_count);
        for (unsigned i = 0; i < expected[id].step_count; ++i) {
            CHECK(profiles_segment(profile, i).target_c_x10 <= 2150);
            CHECK(profiles_segment(profile, i).target_c_x10 == expected[id].steps[i].target_c_x10);
            CHECK(profiles_segment(profile, i).duration_ms == expected[id].steps[i].duration_ms);
        }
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
        {1200, 90000U}, {1500, 90000U}, {2150, 45000U}, {1800, 60000U}
    };

    memcpy(host_eeprom + 0x00c0U, legacy_record, sizeof legacy_record);
    readings(250, 250);
    app_init();
    profiles_select_slot(0U);

    const profile_t *profile = profiles_get_profile();
    CHECK(!strcmp(profile->name, "CUSTOM 1"));
    CHECK(profiles_segment_count(profile) == sizeof default_steps / sizeof default_steps[0]);
    for (unsigned i = 0; i < profiles_segment_count(profile); ++i) {
        CHECK(profiles_segment(profile, i).target_c_x10 == default_steps[i].target_c_x10);
        CHECK(profiles_segment(profile, i).duration_ms == default_steps[i].duration_ms);
    }
    CHECK(host_eeprom_reads == 0);
}

int main(void)
{
    int failed = test_case("calibration cannot mask 320 C", masked_overtemp);
    failed |= test_case("disconnected probe in hold and profile", disconnected_probe);
    failed |= test_case("no automatic restart after over-temperature", no_automatic_restart);
    failed |= test_case("built-in curve steps are preserved with peaks at or below 215 C", builtin_curve_steps);
    failed |= test_case("custom profile boots with defaults despite valid legacy EEPROM record",
                        custom_profile_boot_defaults);
    return failed;
}
