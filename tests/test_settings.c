#include "app.h"
#include "control.h"
#include "profiles.h"
#include "serial_log.h"
#include "storage.h"
#include "supervisor.h"
#include "ui.h"
#include "test.h"
#include "screen.h"
#include "buzzer.h"
#include "tunes.h"
#include "settings_9295408.h" /* Written by gen_settings_image.sh. */
#include "settings_stage6.h"
#include "settings_2b67a7b.h"
#include <setjmp.h>
#include <stddef.h>

typedef struct {
    uint32_t version, sequence;
    settings_data_t data;
    uint32_t crc;
    uint16_t mark;
} flash_record_t;

#define RECORD_SIZE (offsetof(flash_record_t, mark) + sizeof(uint16_t))
#define VALID_MARK 0xA55AU

static uint8_t *page_at(uint32_t address)
{
    return host_flash + (address - HOST_FLASH_BASE);
}

static uint32_t test_crc(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint32_t crc = UINT32_MAX;
    while (size--) {
        for (unsigned bit = 0; bit < 8U; ++bit) {
            uint32_t carry = (crc ^ (*bytes >> bit)) & 1U;
            crc >>= 1;
            if (carry)
                crc ^= 0xEDB88320U;
        }
        ++bytes;
    }
    return ~crc;
}

static void seed(uint32_t address, flash_record_t record)
{
    record.crc = test_crc(&record, offsetof(flash_record_t, crc));
    memcpy(page_at(address), &record, RECORD_SIZE);
}

static void idle(void)
{
    host_flash_reset_controller();
    RCC->CSR = 0;
    RCC->CR = RCC_CR_HSION | RCC_CR_HSIRDY;
    control_init();
    profiles_abort();
    CHECK(!supervisor_init(host_tick));
}

static void tap(uint16_t pins);
static void step(void);

static void boot_app(void)
{
    host_adc[0] = 0U;
    host_adc[2] = 0U;
    host_adc[6] = 1992U;
    app_init();
    CHECK(supervisor_stop()->cause == STOP_NONE);
    leave_start_screen(tap);
}

static void change_settings(unsigned n)
{
    settings_set_hold_target_c_x10(950 + 100 * n);
    settings_set_left_calibration(950 + n, -(int16_t)(35 + n));
    settings_set_right_calibration(1050 + n, 45 + n);
    settings_set_display_units_f(n % 2U);
    settings_set_control_deadband_c_x10(100 + n);
    settings_set_profile_fan_duty_percent(50 + n);
}

static jmp_buf power_cut;

static void cut_power(void)
{
    longjmp(power_cut, 1);
}

static void interrupt_save(unsigned operation, storage_save_result_t (*save)(void))
{
    host_flash_power_cut = cut_power;
    host_flash_cut_at = operation;
    if (setjmp(power_cut) == 0) {
        save();
        CHECK(0 && "save did not reach the selected operation");
    }
    CHECK(host_flash_ops == operation);
}

static void power_loss(void)
{
    idle();
    settings_init();
    change_settings(0);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    uint32_t newest = host_flash_last_erase;
    for (unsigned generation = 1; generation <= 4; ++generation) {
        uint8_t before[HOST_FLASH_SIZE], after[HOST_FLASH_SIZE];
        settings_data_t old = *settings_get();
        uint32_t target = newest == SETTINGS_SLOT_A_ADDR ? SETTINGS_SLOT_B_ADDR : SETTINGS_SLOT_A_ADDR;
        page_at(target)[SETTINGS_PAGE_SIZE - 1U] = 0x11U;
        memcpy(before, host_flash, sizeof before);

        idle();
        change_settings(generation);
        settings_data_t next = *settings_get();
        CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
        CHECK(host_flash_erases == 1 && host_flash_last_erase == target);
        CHECK(host_flash_programs == RECORD_SIZE / 2U);
        CHECK(host_flash_last_program == target + offsetof(flash_record_t, mark));
        CHECK(host_flash_locked);
        unsigned operations = host_flash_ops;
        memcpy(after, host_flash, sizeof after);

        for (unsigned operation = 1; operation <= operations; ++operation) {
            for (unsigned erase_tail = 0; erase_tail <= 1; ++erase_tail) {
                memcpy(host_flash, before, sizeof before);
                idle();
                settings_init();
                change_settings(generation);
                host_flash_ops = 0;
                host_flash_cut_erase_tail = erase_tail;
                interrupt_save(operation, settings_save);
                idle();
                settings_init();
                bool committed = memcmp(page_at(target), after + (target - HOST_FLASH_BASE),
                                        RECORD_SIZE) == 0;
                CHECK_BYTES(settings_get(), committed ? &next : &old, sizeof old);
                CHECK_BYTES(page_at(newest), before + (newest - HOST_FLASH_BASE),
                            SETTINGS_PAGE_SIZE);
                CHECK_BYTES(page_at(PROFILE_SLOT_A_ADDR), before + 2U * SETTINGS_PAGE_SIZE,
                            2U * SETTINGS_PAGE_SIZE);
            }
        }
        memcpy(host_flash, after, sizeof after);
        settings_init();
        CHECK_BYTES(settings_get(), &next, sizeof next);
        newest = target;
    }
    CHECK(host_eeprom_reads == 0 && host_eeprom_writes == 0);
}

static void newest_and_no_wear(void)
{
    idle();
    settings_init();
    settings_data_t defaults = *settings_get();
    CHECK(host_eeprom_reads == 0);
    settings_set_hold_target_c_x10(1200);
    flash_record_t a = {SETTINGS_VERSION, UINT32_MAX, defaults, 0, VALID_MARK};
    flash_record_t b = a;
    b.sequence = 0U;
    b.data = *settings_get();
    seed(SETTINGS_SLOT_A_ADDR, a);
    seed(SETTINGS_SLOT_B_ADDR, b);

    /* Flash changed since settings_init. Saving still uses the newest flash copy. */
    CHECK(settings_save() == SETTINGS_SAVE_UNCHANGED);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0 && host_flash_locked);
    settings_set_hold_target_c_x10(1300);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    CHECK(host_flash_last_erase == SETTINGS_SLOT_A_ADDR);
    settings_init();
    CHECK(settings_get()->hold_target_c_x10 == 1300);
    flash_record_t saved;
    memcpy(&saved, page_at(SETTINGS_SLOT_A_ADDR), RECORD_SIZE);
    CHECK(saved.sequence == 1U);

    /* A version mismatch with a correct CRC is still invalid. */
    saved.version--;
    seed(SETTINGS_SLOT_A_ADDR, saved);
    settings_init();
    CHECK_BYTES(settings_get(), &b.data, sizeof b.data);
    saved.version++;
    seed(SETTINGS_SLOT_A_ADDR, saved);
    const size_t damage[] = {offsetof(flash_record_t, sequence), offsetof(flash_record_t, data),
                             offsetof(flash_record_t, crc), offsetof(flash_record_t, mark)};
    for (unsigned i = 0; i < sizeof damage / sizeof damage[0]; ++i) {
        page_at(SETTINGS_SLOT_A_ADDR)[damage[i]] ^= 1U;
        settings_init();
        CHECK_BYTES(settings_get(), &b.data, sizeof b.data);
        page_at(SETTINGS_SLOT_A_ADDR)[damage[i]] ^= 1U;
    }
    memset(host_flash, 0xFF, sizeof host_flash);
    settings_init();
    CHECK_BYTES(settings_get(), &defaults, sizeof defaults);
    CHECK(host_eeprom_reads == 0 && host_eeprom_writes == 0);
}

static void previous_settings_record(void)
{
    /* Version 9 record, including the original CRC and non-default settings. */
    static const uint8_t fixture[] = {
        0x09,0x00,0x00,0x00, 0x07,0x00,0x00,0x00,
        0xe5,0x03,0x00,0x00, 0xeb,0xff,0x00,0x00,
        0xf4,0x03,0x00,0x00, 0x13,0x00,0xd2,0x04,
        0x3e,0x00,0x78,0x00, 0x01,0x2d,0x03,0x0f,
        0x12,0x00,0xa4,0x01, 0xfe,0xff,0x03,0x00,
        0xdd,0xce,0x22,0x78, 0x5a,0xa5
    };
    settings_set_defaults();
    settings_data_t defaults = *settings_get();
    memcpy(page_at(SETTINGS_SLOT_A_ADDR), fixture, sizeof fixture);
    idle();
    settings_init();
    CHECK(defaults.bake_minutes == 0);
    CHECK_BYTES(settings_get(), &defaults, sizeof defaults);
    CHECK(host_flash_erases == 0);
}

static void check_refusal(uint32_t address)
{
    uint8_t body[SETTINGS_FLASH_BODY_SIZE] = {0};
    uint8_t before[HOST_FLASH_SIZE];
    memcpy(before, host_flash, sizeof before);
    CHECK(storage_write_flash_page(address, body, sizeof body, VALID_MARK) != 0);
    CHECK(host_flash_ops == 1); /* Only the defensive lock, even for a valid flash page. */
    CHECK(host_flash_erases == 0 && host_flash_programs == 0 && host_flash_locked);
    CHECK_BYTES(host_flash, before, sizeof before);
}

static void storage_guards(void)
{
    idle();
    HEAT_CTRL_GPIO_Port->ODR |= HEAT_CTRL_Pin;
    check_refusal(SETTINGS_SLOT_A_ADDR);
    HEAT_CTRL_GPIO_Port->ODR &= ~HEAT_CTRL_Pin;

    idle();
    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    profiles_start(host_tick, app_get_status()->temps.oven_avg_c_x10);
    CHECK(profiles_get_status()->active && !control_get_status()->enabled);
    check_refusal(SETTINGS_SLOT_A_ADDR);

    host_flash_reset_controller();
    profiles_toggle_pause(host_tick);
    CHECK(profiles_get_status()->paused && !control_get_status()->enabled);
    check_refusal(SETTINGS_SLOT_A_ADDR);

    idle();
    app_toggle_heat_force(host_tick);
    CHECK(control_get_status()->enabled && !profiles_get_status()->active);
    check_refusal(SETTINGS_SLOT_B_ADDR);

    idle();
    RCC->CSR = RCC_CSR_IWDGRSTF;
    CHECK(!supervisor_init(host_tick) && supervisor_stop()->cause == STOP_WATCHDOG);
    check_refusal(SETTINGS_SLOT_B_ADDR);

    idle();
    check_refusal(PROFILE_SLOT_A_ADDR);
    idle();
    check_refusal(PROFILE_SLOT_B_ADDR);
    idle();
    check_refusal(0x08010000U);
    idle();
    check_refusal(0x0800F000U); /* Where the store was: now program. */
    idle();
    RCC->CR = RCC_CR_HSION;
    check_refusal(SETTINGS_SLOT_A_ADDR);
    idle();
    RCC->CR = RCC_CR_HSIRDY;
    check_refusal(SETTINGS_SLOT_A_ADDR);

    idle();
    uint8_t body[SETTINGS_FLASH_BODY_SIZE] = {0};
    unsigned off_writes = host_heat_off_writes;
    CHECK(storage_write_flash_page(SETTINGS_SLOT_A_ADDR, body, sizeof body, VALID_MARK) == 0);
    CHECK(host_flash_erases == 1 && host_flash_heat_low_at_erase);
    CHECK(host_flash_heat_off_writes_at_erase > off_writes && host_flash_locked);

    static uint8_t profile_body[PROFILE_FLASH_BODY_SIZE] = {0};
    CHECK(storage_write_flash_page(SETTINGS_SLOT_A_ADDR, profile_body, sizeof profile_body, VALID_MARK) != 0);
    CHECK(storage_write_flash_page(SETTINGS_SLOT_B_ADDR, profile_body, sizeof profile_body, VALID_MARK) != 0);
    CHECK(host_flash_erases == 1);
}

static void failed_writes(void)
{
    idle();
    settings_init();
    change_settings(0);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    settings_data_t old = *settings_get();
    for (unsigned failure = 0; failure < 5; ++failure) {
        idle();
        change_settings(1);
        switch (failure) {
        case 0: host_flash_fail_unlock = 1; break;
        case 1: host_flash_fail_erase = 1; break;
        case 2: host_flash_fail_program = 4; break;
        case 3: host_flash_corrupt_program = 1; break; /* Body read-back. */
        case 4: host_flash_corrupt_program = RECORD_SIZE / 2U; break; /* Mark read-back. */
        }
        CHECK(settings_save() == SETTINGS_SAVE_FAILED);
        CHECK(host_flash_locked);
        if (failure == 3)
            CHECK(host_flash_last_program < SETTINGS_SLOT_B_ADDR + offsetof(flash_record_t, mark));
        settings_init();
        CHECK_BYTES(settings_get(), &old, sizeof old);
    }
    CHECK(host_eeprom_reads == 0 && host_eeprom_writes == 0);
}

static void range_checks(void)
{
    settings_init();
    settings_data_t defaults = *settings_get();
    flash_record_t good = {
        .version = SETTINGS_VERSION, .sequence = 3U, .mark = VALID_MARK,
        .data = {
            .left_gain_x1000 = 800, .right_gain_x1000 = 1200,
            .left_offset_c_x10 = -200, .right_offset_c_x10 = 200,
            .unified_offset_c_x10 = 300, .calib_right_offset_c_x10 = -200,
            .hold_target_c_x10 = 2600, .bake_minutes = 720, .control_deadband_c_x10 = 300,
            .control_cool_margin_c_x10 = 10, .display_units_f = 1,
            .profile_fan_duty_percent = 100, .case_fan_cj_setpoint_c_x10 = 200,
            .graph_temp_scale_extra_percent = 0, .graph_time_scale_extra_percent = 100,
            .last_profile_id = PROFILE_ID_COUNT - 1U
        }
    };
    seed(SETTINGS_SLOT_A_ADDR, good);
    settings_init();
    CHECK_BYTES(settings_get(), &good.data, sizeof good.data);

#define BAD_FIELD(field, bad) do { \
    flash_record_t fixture = good; \
    settings_data_t expected = good.data; \
    fixture.data.field = (bad); \
    expected.field = defaults.field; \
    seed(SETTINGS_SLOT_A_ADDR, fixture); \
    settings_init(); \
    CHECK_BYTES(settings_get(), &expected, sizeof expected); \
} while (0)
    BAD_FIELD(left_gain_x1000, 799);         BAD_FIELD(left_gain_x1000, 1201);
    BAD_FIELD(right_gain_x1000, 799);        BAD_FIELD(right_gain_x1000, 1201);
    BAD_FIELD(left_offset_c_x10, -201);      BAD_FIELD(left_offset_c_x10, 201);
    BAD_FIELD(right_offset_c_x10, -201);     BAD_FIELD(right_offset_c_x10, 201);
    BAD_FIELD(unified_offset_c_x10, -301);   BAD_FIELD(unified_offset_c_x10, 301);
    BAD_FIELD(calib_right_offset_c_x10, -201); BAD_FIELD(calib_right_offset_c_x10, 201);
    BAD_FIELD(hold_target_c_x10, 299);       BAD_FIELD(hold_target_c_x10, 2601);
    BAD_FIELD(bake_minutes, 721);            BAD_FIELD(bake_minutes, UINT16_MAX);
    BAD_FIELD(control_deadband_c_x10, 4);    BAD_FIELD(control_deadband_c_x10, 301);
    BAD_FIELD(control_cool_margin_c_x10, 9); BAD_FIELD(control_cool_margin_c_x10, 501);
    BAD_FIELD(display_units_f, 2);
    BAD_FIELD(profile_fan_duty_percent, 101);
    BAD_FIELD(case_fan_cj_setpoint_c_x10, 199); BAD_FIELD(case_fan_cj_setpoint_c_x10, 701);
    BAD_FIELD(graph_temp_scale_extra_percent, 101);
    BAD_FIELD(graph_time_scale_extra_percent, 101);
    BAD_FIELD(last_profile_id, PROFILE_STORED_CODE_MAX + 1U);
    BAD_FIELD(last_profile_id, UINT8_MAX);
#undef BAD_FIELD
}

static void flash_feed_budget(void)
{
    idle();
    IWDG->KR = 0;
    unsigned writes = 0;
    for (; writes < 32; ++writes) {
        settings_set_hold_target_c_x10(1000 + writes);
        if (settings_save() == SETTINGS_SAVE_FAILED)
            break;
    }
    CHECK(writes > 0 && writes < 32 && host_flash_erases == writes);
    CHECK(IWDG->KR == 0 && host_flash_locked);
    supervisor_cycle_t cycle = {.control_complete = true};
    CHECK(!supervisor_step(host_tick, &cycle));
    CHECK(IWDG->KR == 0xaaaa);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
}

static void flash_elapsed_since_feed(void)
{
    idle();
    CHECK(supervisor_reserve_flash_time(host_tick + 499U, 1U));
    idle();
    CHECK(!supervisor_reserve_flash_time(host_tick + 500U, 1U));
}

static void flash_deadline(void)
{
    idle();
    CHECK(supervisor_reserve_flash_time(host_tick, 500U));
    idle();
    CHECK(!supervisor_reserve_flash_time(host_tick, 501U));
}

/* The flash script copies an older firmware's 4 KB store, byte for byte, to the new address. Every record in it
 * loads with every value as it was, and saving what was loaded writes nothing. */
static void check_copied_store(const uint8_t *image, size_t size, const settings_data_t *values,
                               const uint32_t *model, const profile_t slots[PROFILE_CUSTOM_SLOTS])
{
    idle();
    memset(host_flash, 0xFF, sizeof host_flash);
    memcpy(page_at(STORAGE_STORE_ADDR), image, size);
    uint8_t before[HOST_FLASH_SIZE];
    memcpy(before, host_flash, sizeof before);
    settings_init();
    profiles_init();
    CHECK_BYTES(settings_get(), values, sizeof *values);
    CHECK_BYTES(settings_get_heat_model(), model, HEAT_CONSTANTS * sizeof *model);
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
        CHECK_BYTES(profiles_get_by_id(PROFILE_BUILTIN_COUNT + i), &slots[i], sizeof slots[i]);
    CHECK(settings_save() == SETTINGS_SAVE_UNCHANGED);
    CHECK(profiles_save() == STORAGE_SAVE_UNCHANGED);
    CHECK_BYTES(host_flash, before, sizeof before);
}

/* 9295408 had no heater model, so the built-in one applies. */
static void previous_firmware_image(void)
{
    check_copied_store(IMAGE_9295408, sizeof IMAGE_9295408, &IMAGE_9295408_VALUES, settings_default_heat_model(),
                       IMAGE_9295408_SLOTS);

    static const uint32_t measured[HEAT_CONSTANTS] = {31000000U, 6500000U, 2100000U, 3200U, 250000U};
    CHECK(settings_set_heat_model(measured));
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    settings_init();
    CHECK_BYTES(settings_get(), &IMAGE_9295408_VALUES, sizeof IMAGE_9295408_VALUES);
    CHECK_BYTES(settings_get_heat_model(), measured, sizeof measured);
}

static void stage6_image(void)
{
    check_copied_store(IMAGE_STAGE6, sizeof IMAGE_STAGE6, &IMAGE_STAGE6_VALUES, IMAGE_STAGE6_MODEL,
                       IMAGE_STAGE6_SLOTS);
}

/* 2b67a7b, which the oven runs, never wrote the field the unified offset is kept in: it loads as 0 with everything
 * else unchanged. An offset saved by this firmware then comes back, and the setter holds it to its range. */
static void image_2b67a7b(void)
{
    check_copied_store(IMAGE_2B67A7B, sizeof IMAGE_2B67A7B, &IMAGE_2B67A7B_VALUES, IMAGE_2B67A7B_MODEL,
                       IMAGE_2B67A7B_SLOTS);
    CHECK(settings_get()->unified_offset_c_x10 == 0);

    static const int16_t offsets[][2] = {{-185, -185}, {-300, -300}, {300, 300}, {-305, -300}, {305, 300}};
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
        settings_set_unified_offset_c_x10(offsets[i][0]);
        CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
        settings_init();
        settings_data_t expected = IMAGE_2B67A7B_VALUES;
        expected.unified_offset_c_x10 = offsets[i][1];
        CHECK_BYTES(settings_get(), &expected, sizeof expected);
        CHECK_BYTES(settings_get_heat_model(), IMAGE_2B67A7B_MODEL, sizeof IMAGE_2B67A7B_MODEL);
    }
    settings_set_defaults();
    CHECK(settings_get()->unified_offset_c_x10 == 0);
}

/* The spare byte of those records, 0 or 255, is now the finish beep: every other field loads unchanged, the setting
 * reads DEFAULT and a bake ends with three beeps as it did. */
static void old_records_sound_as_before(void)
{
    static const struct {
        const uint8_t *image;
        size_t size;
        const settings_data_t *values;
    } records[] = {
        {IMAGE_9295408, sizeof IMAGE_9295408, &IMAGE_9295408_VALUES},
        {IMAGE_9295408_SPARE_255, sizeof IMAGE_9295408_SPARE_255, &IMAGE_9295408_VALUES},
        {IMAGE_STAGE6, sizeof IMAGE_STAGE6, &IMAGE_STAGE6_VALUES},
        {IMAGE_STAGE6_SPARE_255, sizeof IMAGE_STAGE6_SPARE_255, &IMAGE_STAGE6_VALUES},
    };
    for (unsigned i = 0; i < sizeof records / sizeof records[0]; ++i) {
        idle();
        memset(host_flash, 0xFF, sizeof host_flash);
        memcpy(page_at(STORAGE_STORE_ADDR), records[i].image, records[i].size);
        host_adc[0] = host_adc[2] = (uint16_t)((50 * 1000 / 1814 * 4095 + 3299) / 3300); /* 30 C */
        host_adc[6] = 1992;
        host_adc_flicker = 1;
        host_model_lost_off = 1; /* These readings do not follow the heat. */
        app_init();
        CHECK_BYTES(settings_get(), records[i].values, sizeof *records[i].values);
        CHECK(settings_get()->finish_beep == SETTINGS_BEEP_DEFAULT);
        /* At the temperature the records' calibration shows, so that the countdown runs. */
        app_start_hold(host_tick, app_get_status()->temps.oven_avg_c_x10, 1000U);
        for (unsigned pass = 0; control_get_status()->enabled; ++pass) {
            CHECK(pass < 10000U); /* Only stops a hung test. */
            forget();
            step();
            hear();
        }
        CHECK(supervisor_stop()->cause == STOP_NONE);
        for (unsigned pass = 0; pass < 200U; ++pass) {
            step();
            hear();
        }
        CHECK(sounded(THREE_BEEPS));
    }
}

static void heat_model_record(void)
{
    static const uint32_t measured[HEAT_CONSTANTS] = {31000000U, 6500000U, 2100000U, 3200U, 250000U};
    static const uint32_t low[HEAT_CONSTANTS] = {12000000U, 2200000U, 1500000U, 0U, 0U};
    static const uint32_t high[HEAT_CONSTANTS] = {45000000U, 40000000U, 5500000U, 15000U, 600000U};
    const uint32_t *defaults = settings_default_heat_model();
    const size_t size = HEAT_CONSTANTS * sizeof(uint32_t);

    idle();
    settings_init();
    CHECK(settings_set_heat_model(low) && settings_set_heat_model(high));
    for (unsigned i = 0; i < HEAT_CONSTANTS; ++i) { /* All five or none. */
        uint32_t wrong[HEAT_CONSTANTS];
        memcpy(wrong, measured, size);
        wrong[i] = high[i] + 1U;
        CHECK(!settings_set_heat_model(wrong));
        if (low[i]) {
            wrong[i] = low[i] - 1U;
            CHECK(!settings_set_heat_model(wrong));
        }
        CHECK_BYTES(settings_get_heat_model(), high, size);
    }

    change_settings(1);
    settings_data_t kept = *settings_get();
    CHECK(settings_set_heat_model(measured));
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    uint32_t page = host_flash_last_erase;
    settings_init();
    CHECK_BYTES(settings_get_heat_model(), measured, size);
    CHECK_BYTES(settings_get(), &kept, sizeof kept);

    /* A damaged or out-of-range stored set gives the built-in model, all five; the settings stay. */
    for (size_t at = RECORD_SIZE; at < RECORD_SIZE + SETTINGS_FLASH_TAIL_SIZE; at += 4U) {
        page_at(page)[at] ^= 1U;
        settings_init();
        CHECK_BYTES(settings_get_heat_model(), defaults, size);
        CHECK_BYTES(settings_get(), &kept, sizeof kept);
        page_at(page)[at] ^= 1U;
    }
    uint32_t wrong[HEAT_CONSTANTS];
    memcpy(wrong, measured, size);
    wrong[3] = 15001U;
    uint32_t crc = test_crc(wrong, size);
    memcpy(page_at(page) + RECORD_SIZE, wrong, size);
    memcpy(page_at(page) + RECORD_SIZE + size, &crc, sizeof crc);
    settings_init();
    CHECK_BYTES(settings_get_heat_model(), defaults, size);
    CHECK_BYTES(settings_get(), &kept, sizeof kept);

    /* Restoring defaults restores the model, and the record is again an ordinary one. */
    CHECK(settings_set_heat_model(measured));
    settings_set_defaults();
    CHECK_BYTES(settings_get_heat_model(), defaults, size);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    settings_init();
    CHECK_BYTES(settings_get_heat_model(), defaults, size);
}

/* Power lost after any single erase or half-word while the model is saved leaves the complete old set or the
 * complete new one, and touches no other record. */
static void heat_model_power_loss(void)
{
    static const uint32_t sets[][HEAT_CONSTANTS] = {
        {31000000U, 6500000U, 2100000U, 3200U, 250000U},
        {20000000U, 12000000U, 3000000U, 900U, 100000U},
        {40000000U, 3000000U, 4200000U, 12000U, 0U},
    };
    const size_t size = HEAT_CONSTANTS * sizeof(uint32_t);
    idle();
    settings_init();
    change_settings(0);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    CHECK(profiles_restore_defaults() != STORAGE_SAVE_FAILED);
    for (unsigned generation = 0; generation < sizeof sets / sizeof sets[0]; ++generation) {
        uint8_t before[HOST_FLASH_SIZE], after[HOST_FLASH_SIZE];
        uint32_t old[HEAT_CONSTANTS];
        memcpy(old, settings_get_heat_model(), size);
        settings_data_t kept = *settings_get();
        memcpy(before, host_flash, sizeof before);

        idle();
        CHECK(settings_set_heat_model(sets[generation]));
        CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
        unsigned operations = host_flash_ops;
        uint32_t target = host_flash_last_erase;
        CHECK(operations > RECORD_SIZE / 2U + SETTINGS_FLASH_TAIL_SIZE / 2U);
        memcpy(after, host_flash, sizeof after);

        for (unsigned operation = 1; operation <= operations; ++operation) {
            for (unsigned erase_tail = 0; erase_tail <= 1; ++erase_tail) {
                memcpy(host_flash, before, sizeof before);
                idle();
                settings_init();
                CHECK(settings_set_heat_model(sets[generation]));
                host_flash_ops = 0;
                host_flash_cut_erase_tail = erase_tail;
                interrupt_save(operation, settings_save);
                idle();
                settings_init();
                bool committed = memcmp(page_at(target), after + (target - HOST_FLASH_BASE),
                                        RECORD_SIZE + SETTINGS_FLASH_TAIL_SIZE) == 0;
                CHECK_BYTES(settings_get_heat_model(), committed ? sets[generation] : old, size);
                CHECK_BYTES(settings_get(), &kept, sizeof kept);
                for (unsigned page = 0; page < HOST_FLASH_SIZE / SETTINGS_PAGE_SIZE; ++page)
                    if (HOST_FLASH_BASE + page * SETTINGS_PAGE_SIZE != target)
                        CHECK_BYTES(host_flash + page * SETTINGS_PAGE_SIZE, before + page * SETTINGS_PAGE_SIZE,
                                    SETTINGS_PAGE_SIZE);
            }
        }
        memcpy(host_flash, after, sizeof after);
        settings_init();
        CHECK_BYTES(settings_get_heat_model(), sets[generation], size);
    }
}

static void flash_save_charge(void)
{
    idle();
    settings_init();
    settings_set_hold_target_c_x10(1000);
    CHECK(supervisor_reserve_flash_time(host_tick, 459U));
    CHECK(settings_save() == SETTINGS_SAVE_FAILED);
    CHECK(host_flash_erases == 0);

    idle();
    CHECK(supervisor_reserve_flash_time(host_tick, 458U));
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    CHECK(host_flash_erases == 1);
    CHECK(!supervisor_reserve_flash_time(host_tick, 1U));
}

/* Expected LCD bytes are compared with the bus output, independent of UI state. */
static const uint8_t not_saved[] = {
    0x7F,0x02,0x0C,0x10,0x7F,0, 0x3E,0x41,0x41,0x41,0x3E,0, 0x01,0x01,0x7F,0x01,0x01,0,
    0,0,0,0,0,0, 0x46,0x49,0x49,0x49,0x31,0, 0x7E,0x11,0x11,0x11,0x7E,0,
    0x1F,0x20,0x40,0x20,0x1F,0, 0x7F,0x49,0x49,0x49,0x41,0, 0x7F,0x41,0x41,0x22,0x1C,0
};
static const uint8_t saved[] = {
    0x46,0x49,0x49,0x49,0x31,0, 0x7E,0x11,0x11,0x11,0x7E,0, 0x1F,0x20,0x40,0x20,0x1F,0
};
static const uint8_t blank_row[sizeof host_lcd[7]] = {0};

static void idle_heat(void)
{
    CHECK(!profiles_get_status()->active && !control_get_status()->enabled);
    CHECK(!(HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin));
}

static void check_profile(const profile_t *expected)
{
    const profile_t *actual = profiles_get_profile();
    CHECK_BYTES(actual, expected, sizeof *expected);
    idle_heat();
}

static void change_profile(unsigned generation)
{
    uint8_t last = profiles_get_profile()->count - 1U;
    if (generation % 2 == 0 && last > 0)
        CHECK(profiles_delete_step(last));
    if (generation % 2 != 0 && last + 1U < PROFILE_MAX_STEPS)
        CHECK(profiles_insert_step_after(last));
    for (uint8_t i = 0; i < profiles_segment_count(profiles_get_profile()); ++i) {
        profiles_set_edit_step(i);
        profiles_adjust_edit_target_c_x10(15);
        profiles_adjust_edit_duration_s(5);
    }
}

static void profile_round_trip(void)
{
    boot_app();
    profiles_select_slot(0U);
    CHECK(profiles_insert_step_after(3));
    profiles_set_edit_step(0);
    profiles_adjust_edit_target_c_x10(1400);
    profiles_adjust_edit_duration_s(510);
    profile_t expected = *profiles_get_profile();
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    CHECK(host_flash_last_erase == PROFILE_SLOT_A_ADDR);
    idle();
    boot_app();
    profiles_select_slot(0U);
    check_profile(&expected);
    /* Delete and re-add a step with the same values. */
    CHECK(profiles_delete_step(4));
    CHECK(profiles_insert_step_after(3));
    CHECK(profiles_save() == STORAGE_SAVE_UNCHANGED);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
    profiles_select_builtin(PROFILE_BUILTIN_LOWTEMP);
    CHECK(profiles_save() == STORAGE_SAVE_FAILED);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
    profiles_select_slot(0U);
    check_profile(&expected);
}

static void snapshot_slots(profile_t table[PROFILE_CUSTOM_SLOTS])
{
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        profiles_select_slot(i);
        table[i] = *profiles_get_profile();
    }
    profiles_select_slot(0U);
}

static void check_slots(const profile_t table[PROFILE_CUSTOM_SLOTS])
{
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        profiles_select_slot(i);
        CHECK(strcmp(profiles_get_slot_name(i), table[i].name) == 0);
        check_profile(&table[i]);
    }
    profiles_select_slot(0U);
}

static void stage_slot_changes(unsigned generation)
{
    /* Exhaust the flash allowance while putting distinct edits in all eight
     * session slots. Reset the simulated supervisor before the actual save. */
    idle();
    CHECK(supervisor_reserve_flash_time(host_tick, 500U));
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        profiles_select_slot(i);
        change_profile(generation);
        CHECK(profiles_set_step(0U, 1200U + 10U * generation + i, 30U + i));
        CHECK(profiles_save() == STORAGE_SAVE_FAILED);
    }
    profiles_select_slot(0U);
    idle();
}

static void profile_power_loss(void)
{
    static uint8_t before[HOST_FLASH_SIZE], after[HOST_FLASH_SIZE];
    static profile_t old[PROFILE_CUSTOM_SLOTS], next[PROFILE_CUSTOM_SLOTS];
    boot_app();
    stage_slot_changes(1);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    uint32_t newest = PROFILE_SLOT_A_ADDR;
    for (unsigned generation = 2; generation <= 4; ++generation) {
        snapshot_slots(old);
        uint32_t target = newest == PROFILE_SLOT_A_ADDR ? PROFILE_SLOT_B_ADDR : PROFILE_SLOT_A_ADDR;
        page_at(target)[SETTINGS_PAGE_SIZE - 1U] = 0x11U;
        memcpy(before, host_flash, sizeof before);

        idle();
        stage_slot_changes(generation);
        snapshot_slots(next);
        CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
        CHECK(host_flash_erases == 1 && host_flash_last_erase == target);
        CHECK(host_flash_programs == PROFILE_FLASH_BODY_SIZE / 2U + 1U);
        CHECK(host_flash_last_program == target + PROFILE_FLASH_BODY_SIZE);
        unsigned operations = host_flash_ops;
        memcpy(after, host_flash, sizeof after);

        for (unsigned operation = 1; operation <= operations; ++operation) {
            for (unsigned erase_tail = 0; erase_tail <= 1; ++erase_tail) {
                memcpy(host_flash, before, sizeof before);
                idle();
                boot_app();
                stage_slot_changes(generation);
                host_flash_cut_erase_tail = erase_tail;
                interrupt_save(operation, profiles_save);
                idle();
                boot_app();
                bool committed = memcmp(page_at(target), after + (target - HOST_FLASH_BASE),
                                        PROFILE_FLASH_BODY_SIZE + sizeof(uint16_t)) == 0;
                check_slots(committed ? next : old);
                CHECK_BYTES(page_at(newest), before + (newest - HOST_FLASH_BASE), SETTINGS_PAGE_SIZE);
                CHECK_BYTES(host_flash, before, 2U * SETTINGS_PAGE_SIZE);
            }
        }
        memcpy(host_flash, after, sizeof after);
        boot_app();
        check_slots(next);
        newest = target;
    }
}

static void profile_invalid_records(void)
{
    static profile_t defaults[PROFILE_CUSTOM_SLOTS], old[PROFILE_CUSTOM_SLOTS], next[PROFILE_CUSTOM_SLOTS];
    static uint8_t a[SETTINGS_PAGE_SIZE], b[SETTINGS_PAGE_SIZE];
    boot_app();
    snapshot_slots(defaults);
    stage_slot_changes(1);
    snapshot_slots(old);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    snapshot_slots(next);
    next[6] = (profile_t){ .name = "CURVE 7", .kind = PROFILE_CURVE, .count = 2U, .values = {1, 260} };
    CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, next, NULL) == STORAGE_SAVE_WRITTEN);
    memcpy(a, page_at(PROFILE_SLOT_A_ADDR), sizeof a);
    memcpy(b, page_at(PROFILE_SLOT_B_ADDR), sizeof b);
    boot_app();
    check_slots(next);

    /* Exercise the last STEPS slot and the preceding CURVE slot. Field
     * changes get a new CRC so they reach the payload validator. */
    enum { HEADER = 8, STEPS = HEADER + 7 * sizeof(profile_t), CURVE = HEADER + 6 * sizeof(profile_t),
           NAME = offsetof(profile_t, name), KIND = offsetof(profile_t, kind),
           COUNT = offsetof(profile_t, count), VALUES = offsetof(profile_t, values),
           CRC = PROFILE_FLASH_BODY_SIZE - sizeof(uint32_t) };
    static const struct { unsigned offset, width; uint16_t value; } invalid[] = {
        {0, 2, 1}, {0, 2, 99},
        {STEPS + NAME, 1, 0}, {STEPS + NAME, 1, 0x1f}, {STEPS + NAME, 1, 0x7f},
        {STEPS + NAME + 9, 1, 'X'},
        {CURVE + KIND, 1, 2},
        {STEPS + COUNT, 2, 0}, {STEPS + COUNT, 2, 9}, {STEPS + COUNT, 2, 256},
        {STEPS + VALUES, 2, 299}, {STEPS + VALUES, 2, 2601},
        {STEPS + VALUES + 2, 2, 4}, {STEPS + VALUES + 2, 2, 601},
        {STEPS + VALUES + 20, 2, 300},
        {CURVE + COUNT, 2, 1}, {CURVE + COUNT, 2, 49},
        {CURVE + VALUES, 2, 0}, {CURVE + VALUES + 2, 2, 261},
        {CURVE + VALUES + 4, 2, 1},
    };
    for (unsigned i = 0; i < 3 + sizeof invalid / sizeof invalid[0]; ++i) {
        uint8_t *newer = page_at(PROFILE_SLOT_B_ADDR);
        memcpy(newer, b, sizeof b);
        if (i == 0)
            newer[CRC] ^= 1U;
        else if (i == 1)
            newer[PROFILE_FLASH_BODY_SIZE] ^= 1U;
        else {
            if (i == 2)
                memset(newer + STEPS + NAME, 'X', PROFILE_NAME_LENGTH + 1U);
            else {
                unsigned offset = invalid[i - 3].offset;
                uint16_t value = invalid[i - 3].value;
                memcpy(newer + offset, &value, invalid[i - 3].width);
                if (offset == STEPS + NAME && value == 0U)
                    memset(newer + STEPS + NAME, 0, PROFILE_NAME_LENGTH + 1U);
                if (offset == STEPS + COUNT && value == 0U)
                    memset(newer + STEPS + VALUES, 0, PROFILE_MAX_VALUES * sizeof(uint16_t));
                if (offset == STEPS + COUNT && value == 9U) {
                    static const uint16_t targets[] = {1200, 90, 1200, 90, 1200, 90, 1200, 90, 1200, 90,
                                                       1200, 90, 1200, 90, 1200, 90, 1200, 90};
                    memcpy(newer + STEPS + VALUES, targets, sizeof targets);
                }
                if (offset == CURVE + COUNT && value == 1U)
                    memset(newer + CURVE + VALUES + 2U, 0, sizeof(uint16_t));
            }
            uint32_t crc = test_crc(newer, CRC);
            memcpy(newer + CRC, &crc, sizeof crc);
        }

        memcpy(page_at(PROFILE_SLOT_A_ADDR), a, sizeof a);
        boot_app();
        check_slots(old);
        memset(page_at(PROFILE_SLOT_A_ADDR), 0xFF, sizeof a);
        boot_app();
        check_slots(defaults);
    }
}

static void profile_save_charge(void)
{
    boot_app();
    profiles_select_slot(0U);
    idle();
    CHECK(supervisor_reserve_flash_time(host_tick, 427U));
    CHECK(profiles_save() == STORAGE_SAVE_FAILED);
    CHECK(host_flash_erases == 0);

    idle();
    CHECK(supervisor_reserve_flash_time(host_tick, 426U));
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    CHECK(host_flash_erases == 1);
    CHECK(!supervisor_reserve_flash_time(host_tick, 1U));
}

static void custom_slot_edits(void)
{
    boot_app();
    static const profile_t defaults = {
        .kind = PROFILE_STEPS, .count = 4U, .values = {1500, 100, 1700, 80, 2150, 45, 1800, 40}
    };
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        char name[] = "CUSTOM 1";
        name[7] += i;
        profiles_select_slot(i);
        CHECK(strcmp(profiles_get_slot_name(i), name) == 0);
        CHECK(strcmp(profiles_get_profile()->name, name) == 0);
        CHECK(profiles_get_profile()->kind == defaults.kind && profiles_get_profile()->count == defaults.count);
        CHECK_BYTES(profiles_get_profile()->values, defaults.values, sizeof defaults.values);
    }
    CHECK(profiles_get_slot_name(PROFILE_CUSTOM_SLOTS) == NULL);
    profiles_select_slot(PROFILE_CUSTOM_SLOTS);
    CHECK(!strcmp(profiles_get_profile()->name, "CUSTOM 8"));
    CHECK(!profiles_set_curve_point(0, 100));
    CHECK(!profiles_set_step(4, 1200, 90));
    CHECK(!profiles_set_step(0, 299, 90));
    CHECK(!profiles_set_step(0, 1200, 601));
    CHECK(profiles_set_step(1, 1235, 5));
    CHECK(profiles_insert_step_after(1));
    const profile_t *working = profiles_get_profile();
    CHECK(profiles_segment_count(working) == 5);
    CHECK(profiles_segment(working, 1).duration_ms == 5000);
    CHECK(profiles_segment(working, 2).target_c_x10 == 1235);
    CHECK(profiles_segment(working, 2).duration_ms == 30000);
    CHECK(profiles_segment(working, 3).target_c_x10 == 2150);
    CHECK(profiles_delete_step(1));
    CHECK(profiles_segment_count(working) == 4);
    CHECK(profiles_segment(working, 1).duration_ms == 30000);
    CHECK(working->values[8] == 0U && working->values[9] == 0U);
    CHECK(!profiles_insert_step_after(4) && !profiles_delete_step(4));

    while (profiles_segment_count(working) < PROFILE_MAX_STEPS)
        CHECK(profiles_insert_step_after(0));
    CHECK(!profiles_insert_step_after(0));
    while (profiles_segment_count(working) > 1U)
        CHECK(profiles_delete_step(0));
    CHECK(!profiles_delete_step(0));

    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    CHECK(!profiles_set_step(0, 1300, 30));
    /* Switching back abandons edits that have not been saved to the session. */
    profiles_select_slot(7);
    CHECK(profiles_segment_count(profiles_get_profile()) == 4U);
    while (profiles_get_profile()->count > 1U)
        CHECK(profiles_delete_step(profiles_get_profile()->count - 1U));
    CHECK(profiles_set_step(0, 1800, 60));
    profiles_start(host_tick, 250);
    CHECK(!profiles_set_step(0, 1300, 30));
    profiles_select_slot(0);
    CHECK(!strcmp(profiles_get_profile()->name, "CUSTOM 8"));
    profiles_abort();
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    boot_app();
    profiles_select_slot(0U);
    CHECK(!strcmp(profiles_get_profile()->name, "CUSTOM 1"));
    CHECK_BYTES(profiles_get_profile()->values, defaults.values, sizeof defaults.values);
    profiles_select_slot(7);
    CHECK(profiles_segment_count(profiles_get_profile()) == 1U);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1800);
    stage_slot_changes(2);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    settings_set_last_profile_id(PROFILE_ID_COUNT - 1);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    CHECK(app_factory_reset() == SETTINGS_SAVE_WRITTEN);
    CHECK(!strcmp(profiles_get_profile()->name, "SAC305"));
    boot_app();
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305);
    CHECK(!strcmp(profiles_get_profile()->name, "SAC305"));
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        profiles_select_slot(i);
        CHECK(profiles_segment_count(profiles_get_profile()) == 4);
        CHECK_BYTES(profiles_get_profile()->values, defaults.values, sizeof defaults.values);
    }
}

static void profile_save_refusals(void)
{
    RCC->CR = RCC_CR_HSION | RCC_CR_HSIRDY;
    profiles_init();
    CHECK(profiles_save() == STORAGE_SAVE_FAILED); /* Watchdog has yet to start. */
    idle();
    profiles_init();
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    profile_t old = *profiles_get_profile();
    uint8_t before[HOST_FLASH_SIZE];
    memcpy(before, host_flash, sizeof before);

    for (unsigned refusal = 0; refusal < 10; ++refusal) {
        idle();
        profiles_init();
        profiles_adjust_edit_target_c_x10(5);
        profile_t changed = *profiles_get_profile();
        switch (refusal) {
        case 0: HEAT_CTRL_GPIO_Port->ODR |= HEAT_CTRL_Pin; break;
        case 1: profiles_start(host_tick, 250); break;
        case 2: profiles_start(host_tick, 250); profiles_toggle_pause(host_tick); break;
        case 3: control_set_enabled(1U); break;
        case 4:
            RCC->CSR = RCC_CSR_IWDGRSTF;
            CHECK(!supervisor_init(host_tick) && supervisor_stop()->cause == STOP_WATCHDOG);
            break;
        case 5: RCC->CR = RCC_CR_HSION; break;
        case 6: RCC->CR = RCC_CR_HSIRDY; break;
        case 7: CHECK(supervisor_reserve_flash_time(host_tick, 459U)); break;
        case 8: host_tick += 459U; break;
        case 9: host_flash_fail_unlock = 1; break;
        }
        CHECK(profiles_save() == STORAGE_SAVE_FAILED);
        CHECK(host_flash_erases == 0 && host_flash_programs == 0 && host_flash_locked);
        CHECK_BYTES(host_flash, before, sizeof before);
        HEAT_CTRL_GPIO_Port->ODR &= ~HEAT_CTRL_Pin;
        idle();
        profiles_select_builtin(PROFILE_BUILTIN_LOWTEMP);
        profiles_select_slot(0U);
        check_profile(&changed);
        boot_app();
        profiles_select_slot(0U);
        check_profile(&old);
    }
}

static void step(void)
{
    host_tick += 10U;
    app_task(host_tick);
}

static void button(uint16_t pins, bool pressed)
{
    if (pressed)
        GPIOB->IDR &= ~pins;
    else
        GPIOB->IDR |= pins;
    for (unsigned i = 0; i < 4; ++i)
        step();
}

static void tap(uint16_t pins)
{
    button(pins, true);
    button(pins, false);
}

/* A latched stop, as a failed cold junction makes one. */
static void latch_stop(void)
{
    host_adc_fail[6] = 1;
    for (unsigned i = 0; i < 100 && supervisor_stop()->cause == STOP_NONE; ++i)
        step();
    CHECK(supervisor_stop()->cause == STOP_CJ);
}

static void acknowledge_stop(void)
{
    host_adc_fail[6] = 0;
    for (unsigned i = 0; i < 100 && !supervisor_stop()->ready; ++i)
        step();
    CHECK(supervisor_stop()->ready);
    tap(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE && main_menu(MENU_SELECT));
}

static unsigned beeps(void)
{
    bool on = TIM4->CCR4 != 0;
    unsigned count = on;
    for (unsigned i = 0; i < 100; ++i) {
        step();
        bool next = TIM4->CCR4 != 0;
        count += next && !on;
        on = next;
    }
    return count;
}

static void check_feedback(settings_save_result_t result)
{
    switch (result) {
    case SETTINGS_SAVE_FAILED:
        CHECK_BYTES(host_lcd[7], not_saved, sizeof not_saved);
        CHECK(beeps() == 3);
        break;
    case SETTINGS_SAVE_UNCHANGED:
    case SETTINGS_SAVE_WRITTEN:
        CHECK_BYTES(host_lcd[7], saved, sizeof saved);
        CHECK(beeps() == 2);
        break;
    }
}

/* MAIN MENU's last row is the temperature again: no save message is up. */
static void no_save_message(void)
{
    CHECK(lcd_text(7, 1, "OVEN", false) || lcd_text(7, 4, "OVEN", false) || lcd_text(7, 7, "OVEN", false));
}

/* SELECT PROFILE opens at the selected profile; browse from there to id. */
static void browse_to(unsigned id)
{
    unsigned from = settings_get_last_profile_id();
    for (unsigned i = (id + PROFILE_ID_COUNT - from) % PROFILE_ID_COUNT; i > 0U; --i)
        tap(DOWN_Pin);
}

/* From MAIN MENU with the cursor on SELECT PROFILE: select id, which leaves the cursor on RUN. */
static void choose_profile(unsigned id)
{
    tap(OK_START_Pin);
    browse_to(id);
    tap(OK_START_Pin);
    if (id >= PROFILE_BUILTIN_COUNT)
        tap(OK_START_Pin); /* USE */
}

/* The same, but EDIT the custom profile id. */
static void edit_profile(unsigned id)
{
    tap(OK_START_Pin);
    browse_to(id);
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
}

/* From MAIN MENU after a choice, with the cursor on RUN: back to SELECT PROFILE. */
static void reopen_select(void)
{
    CHECK(main_menu(MENU_RUN));
    tap(UP_Pin);
    tap(OK_START_Pin);
}

static void builtin_feedback(void)
{
    boot_app();
    CHECK(main_menu(MENU_SELECT));
    tap(OK_START_Pin); /* SELECT PROFILE, at SAC305. */
    CHECK(lcd_text(0, 0, "SAC305", false) && browsing());
    host_flash_fail_erase = 1;
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_FAILED);
    reopen_select();
    idle_heat();

    unsigned erases = host_flash_erases;
    host_flash_fail_erase = 0;
    tap(OK_START_Pin);
    no_save_message();
    CHECK(beeps() == 1);
    CHECK(host_flash_erases == erases + 1);
    reopen_select();
    idle_heat();

    erases = host_flash_erases;
    tap(OK_START_Pin);
    no_save_message();
    CHECK(beeps() == 1);
    CHECK(host_flash_erases == erases);
    CHECK(main_menu(MENU_RUN));
    tap(OK_START_Pin); /* RUN is highlighted after selection. */
    CHECK(profiles_get_status()->active);
    CHECK(host_eeprom_writes == 0);
}

/* Every built-in has run on an oven, so the mark is drawn only when a test says one has not. A custom profile never
 * takes it: the real function answers for those. */
static bool mark_builtins;
bool __real_profiles_marked_untested(unsigned id);
bool __wrap_profiles_marked_untested(unsigned id);
bool __wrap_profiles_marked_untested(unsigned id)
{
    return (mark_builtins && id < PROFILE_BUILTIN_COUNT) || __real_profiles_marked_untested(id);
}

static void builtin_preview_label(void)
{
    static const uint8_t glyph_r[] = {0x7F,0x09,0x19,0x29,0x46,0};

    /* Which built-ins have been run on an oven, in list order. The change that marks one tested says so here too. */
    static const bool tested[] = {true, true, true, true, true};
    _Static_assert(sizeof tested == PROFILE_BUILTIN_COUNT * sizeof tested[0], "one entry for each built-in");

    boot_app();
    tap(OK_START_Pin); /* SELECT PROFILE. */
    for (unsigned id = settings_get_last_profile_id(); id > 0; --id)
        tap(UP_Pin);

    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        CHECK(__real_profiles_marked_untested(id) == !tested[id]);
        bool untested = mark_builtins || !tested[id];
        CHECK(small_text(14, 9, "UNTESTED", false) == untested); /* Inside the graph, before it is chosen. */
        if (id == PROFILE_BUILTIN_SAC305_RAMP) /* The R of RAMP: the preview shows the whole name. */
            CHECK_BYTES(&host_lcd[0][42], glyph_r, sizeof glyph_r);
        tap(OK_START_Pin);
        CHECK(settings_get_last_profile_id() == id);
        CHECK(menu_profile_row(profiles_get_by_id(id)->name, untested)); /* MAIN MENU. */
        reopen_select();
        tap(DOWN_Pin);
    }

    CHECK(lcd_text(0, 0, "CUSTOM 1", false));
    CHECK(!small_text(14, 9, "UNTESTED", false));
    tap(OK_START_Pin);
    tap(OK_START_Pin); /* USE */
    CHECK(main_menu(MENU_RUN));
    CHECK(menu_profile_row("CUSTOM 1", false));
    idle_heat();
}

/* The profile's name in MAIN MENU's inverted row, with UNTESTED beside it when it is so marked. */
static bool menu_names(const char *name)
{
    return menu_profile_row(name, profiles_marked_untested(settings_get_last_profile_id()));
}

static void custom_buttons(void)
{
    boot_app();
    tap(OK_START_Pin); /* SELECT PROFILE, at SAC305. */
    browse_to(PROFILE_BUILTIN_COUNT);
    unsigned selected = settings_get_last_profile_id();
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        char name[] = "CUSTOM 1";
        name[7] += i;
        unsigned id = PROFILE_BUILTIN_COUNT + i;
        CHECK(lcd_text(0, 0, name, false) && browsing());
        unsigned erases = host_flash_erases;

        tap(OK_START_Pin);
        CHECK(boxes(BOX_USE));
        static const unsigned down[] = {BOX_EDIT, BOX_BACK, BOX_USE};
        static const unsigned up[] = {BOX_BACK, BOX_EDIT, BOX_USE};
        for (unsigned move = 0; move < 3; ++move) {
            tap(DOWN_Pin);
            CHECK(boxes(down[move]));
        }
        for (unsigned move = 0; move < 3; ++move) {
            tap(UP_Pin);
            CHECK(boxes(up[move]));
        }
        tap(UP_Pin);
        tap(OK_START_Pin); /* BACK closes the boxes. */
        CHECK(lcd_text(0, 0, name, false) && browsing());
        /* Looking, opening the boxes and BACK select and write nothing. */
        CHECK(settings_get_last_profile_id() == selected && host_flash_erases == erases);
        idle_heat();

        tap(OK_START_Pin);
        tap(DOWN_Pin);
        tap(OK_START_Pin); /* EDIT selects the profile and opens the graph editor. */
        CHECK(side_box(0U, 8U, true) && small_text(109U, 2U, "POINT", true));
        CHECK(settings_get_last_profile_id() == id && !strcmp(profiles_get_profile()->name, name));
        tap(UP_Pin); /* Editor BACK. */
        tap(OK_START_Pin);
        CHECK(lcd_text(0, 0, name, false) && browsing());

        tap(OK_START_Pin);
        tap(OK_START_Pin); /* USE */
        CHECK(main_menu(MENU_RUN) && menu_names(name));
        CHECK(settings_get_last_profile_id() == id && !strcmp(profiles_get_profile()->name, name));
        idle_heat();
        reopen_select();
        selected = id;
        tap(DOWN_Pin);
    }
    CHECK(lcd_text(0, 0, "SN63PB37", false)); /* Past the last slot it wraps to the first built-in. */
    tap(UP_Pin);
    CHECK(lcd_text(0, 0, "CUSTOM 8", false));
    idle_heat();
}

static void remembered_profiles(void)
{
    boot_app();
    choose_profile(PROFILE_BUILTIN_LOWTEMP);
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_LOWTEMP);
    boot_app();
    CHECK_BYTES(profiles_get_profile()->name, "LOWTEMP SNBI", sizeof "LOWTEMP SNBI");
    CHECK(main_menu(MENU_SELECT) && menu_names("LOWTEMP SNBI"));
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "LOWTEMP SNBI", false));
    tap(OK_START_Pin); /* Already on LOWTEMP. */
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_LOWTEMP);

    reopen_select();
    browse_to(PROFILE_ID_COUNT - 1U); /* Slot 8. */
    tap(OK_START_Pin);
    host_flash_fail_erase = 1;
    tap(OK_START_Pin); /* USE */
    check_feedback(SETTINGS_SAVE_FAILED);
    CHECK(settings_get_last_profile_id() == PROFILE_ID_COUNT - 1);
    CHECK(!strcmp(profiles_get_profile()->name, "CUSTOM 8"));
    reopen_select(); /* Still at the session's choice. */
    CHECK(lcd_text(0, 0, "CUSTOM 8", false));
    idle_heat();
    host_flash_fail_erase = 0;
    tap(OK_START_Pin);
    tap(OK_START_Pin); /* Retry the settings save for the same slot. */
    boot_app();
    CHECK(!strcmp(profiles_get_profile()->name, "CUSTOM 8"));
    CHECK(menu_names("CUSTOM 8"));
    open_setup(tap, SET_UNITS);
    CHECK(!strcmp(profiles_get_profile()->name, "CUSTOM 8"));
    tap(UP_Pin); /* Wraps to BACK. */
    tap(OK_START_Pin);
    CHECK(!strcmp(profiles_get_profile()->name, "CUSTOM 8"));
    CHECK(main_menu(MENU_SETUP));
    tap(DOWN_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "CUSTOM 8", false));
    browse_to(PROFILE_BUILTIN_SAC305);
    tap(OK_START_Pin);
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305);
}

static void invalid_remembered_profile(void)
{
    settings_init();
    static flash_record_t record = {.version = SETTINGS_VERSION, .sequence = 1U, .mark = VALID_MARK};
    record.data = *settings_get();
    record.data.last_profile_id = PROFILE_STORED_CODE_MAX + 1U;
    seed(SETTINGS_SLOT_A_ADDR, record);
    boot_app();
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305);
    CHECK(!strcmp(profiles_get_profile()->name, "SAC305"));
    CHECK(main_menu(MENU_SELECT) && menu_names("SAC305"));
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "SAC305", false));
    tap(OK_START_Pin);
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305);
    idle_heat();
}

static void check_long_name(unsigned page, unsigned x, bool selected)
{
    static const uint8_t glyphs[] = {
        0x3e,0x41,0x51,0x21,0x5e,0, 0x61,0x51,0x49,0x45,0x43,0,
        0,0,0x5f,0,0,0, 0x40,0x40,0x40,0x40,0x40,0,
        0x7f,2,4,2,0x7f,0, 0,0x41,0x7f,0x41,0,0,
        0x63,0x14,8,0x14,0x63,0, 8,8,8,8,8,0,
        0x14,0x7f,0x14,0x7f,0x14,0, 0x36,0x49,0x49,0x49,0x36,0,
        0,0x7f,0x41,0x41,0,0, 0x3e,0x41,0x41,0x41,0x3e,0,
        0x7f,8,0x14,0x22,0x41,0, 0,0x41,0x41,0x7f,0,0,
        8,4,8,0x10,8,0, 0x7e,0x11,0x11,0x11,0x7e,0,
        2,1,0x51,9,6,0, 0x63,0x14,8,0x14,0x63,0
    };
    unsigned mask = selected ? 0xff : 0;
    for (unsigned i = 0; i < sizeof glyphs; ++i)
        CHECK((host_lcd[page][x + i] ^ mask) == glyphs[i]);
    /* SELECT PROFILE's side column starts at 108. */
    for (unsigned i = x + sizeof glyphs; i < (selected ? 128U : 108U); ++i)
        CHECK(host_lcd[page][i] == mask);
}

static void run_named_slot_eight(void)
{
    static profile_t slots[PROFILE_CUSTOM_SLOTS];
    static const char name[] = "qz!_mix-#8[ok]~a?x";
    _Static_assert(sizeof name == 19, "18-character fixture");
    boot_app();
    snapshot_slots(slots);
    memcpy(slots[7].name, name, sizeof name);
    slots[7].count = 1;
    memset(slots[7].values, 0, sizeof slots[7].values);
    slots[7].values[0] = 300;
    slots[7].values[1] = 5;
    CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, slots, NULL) == STORAGE_SAVE_WRITTEN);
    boot_app();

    tap(OK_START_Pin); /* SELECT PROFILE. */
    browse_to(PROFILE_ID_COUNT - 1U);
    check_long_name(0, 0, false);
    tap(OK_START_Pin);
    check_long_name(0, 0, false);
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* EDIT */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Enter TEMP. */
    tap(UP_Pin);
    tap(OK_START_Pin); /* Save slot 8. */
    check_feedback(SETTINGS_SAVE_WRITTEN);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 305);
    tap(UP_Pin);
    tap(UP_Pin);
    settings_set_graph_temp_scale_extra_percent(100);
    tap(OK_START_Pin); /* Editor BACK. */
    check_long_name(0, 0, false);
    tap(OK_START_Pin);
    tap(OK_START_Pin); /* USE */
    CHECK(main_menu(MENU_RUN));
    check_long_name(6, 10, true);
    idle_heat();

    /* Leave two control periods between choosing the profile and pressing RUN. */
    for (unsigned cycle = 0; cycle < 3; ++cycle) {
        unsigned polls = host_adc_polls;
        while (host_adc_polls == polls)
            step();
    }
    /* A full TX ring can postpone the event, so drain it while the run advances. */
    serial_log_init(host_tick);
    tap(OK_START_Pin); /* START */
    CHECK(profiles_get_status()->active && profiles_get_status()->step_count == 1U);
    CHECK(strcmp(profiles_get_profile()->name, name) == 0);
    /* This low-temperature profile offers ABORT only during the run. */
    CHECK(run_abort(true) && run_pause(NULL, false));
    static char wire[512];
    unsigned used = 0;
    while (profiles_get_status()->active) {
        int byte;
        while ((byte = host_usart_step()) >= 0) {
            if (used < sizeof wire - 1)
                wire[used++] = (char)byte;
        }
        step();
        CHECK(supervisor_stop()->cause == STOP_NONE);
    }
    CHECK(strstr(wire, "Starting reflow with profile: qz!_mix-#8[ok]~a?x\n"));
    CHECK(profiles_get_status()->completed);
    idle_heat();
    boot_app();
    CHECK(!strcmp(profiles_get_profile()->name, name));
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 305);
    for (unsigned i = 0; i < 7; ++i) {
        profiles_select_slot(i);
        check_profile(&slots[i]);
    }
    CHECK(app_factory_reset() == SETTINGS_SAVE_WRITTEN);
    boot_app();
    CHECK(!strcmp(profiles_get_slot_name(7), "CUSTOM 8"));
}

static void custom_target_limit(void)
{
    boot_app();
    edit_profile(PROFILE_BUILTIN_COUNT);
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Enter TEMP. */

    const profile_t *profile = profiles_get_profile();
    CHECK(profiles_segment(profile, 0).target_c_x10 == 1500);
    for (unsigned i = 0; i < 220; ++i) /* 0.5 C per tap from 150 to 260 C. */
        tap(UP_Pin);
    CHECK(profiles_segment(profile, 0).target_c_x10 == 2600);
    tap(UP_Pin);
    CHECK(profiles_segment(profile, 0).target_c_x10 == 2600);
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_WRITTEN);
    boot_app();
    CHECK(profiles_segment(profile, 0).target_c_x10 == 2600);
    idle_heat();
}

enum { POINT, TEMP, TIME, ADD, DELETE, BACK };

/* A field is being changed: part of the top row is inverted. */
static bool editor_entered(void)
{
    for (unsigned x = 0; x < 108U; ++x)
        if (lcd_pixel(x, 7U))
            return true;
    return false;
}

/* The six boxes (three for a curve): this one selected, and showing the two arrows instead of its name when
 * entered. */
static void editor_row(unsigned field, bool entered)
{
    static const char *const names[] = {"POINT", "TEMP", "TIME", "ADD", "DEL", "BACK"};
    static const unsigned left[] = {109, 111, 111, 113, 113, 111};
    bool curve = profiles_get_profile()->kind == PROFILE_CURVE;
    for (unsigned box = POINT; box <= BACK; ++box) {
        unsigned y = 9U * box;
        if (curve && (box == TIME || box == ADD || box == DELETE)) {
            for (unsigned row = y; row < y + 9U; ++row)
                for (unsigned x = 108U; x < 128U; ++x)
                    CHECK(!lcd_pixel(x, row));
            continue;
        }
        bool selected = box == field;
        CHECK(side_box(y, y + 8U, selected));
        if (selected && entered)
            CHECK(!lcd_pixel(113U, y + 3U) && !lcd_pixel(111U, y + 5U) && /* Up, */
                  !lcd_pixel(122U, y + 5U) && !lcd_pixel(120U, y + 3U) && /* and down. */
                  lcd_pixel(111U, y + 3U) && lcd_pixel(120U, y + 5U));
        else
            CHECK(small_text(left[box], y + 2U, names[box], selected));
    }
    CHECK(editor_entered() == entered);
    idle_heat();
}

/* From MAIN MENU with the cursor on SELECT PROFILE and custom slot 1 selected. */
static void editor_open(void)
{
    tap(OK_START_Pin); /* SELECT PROFILE, at slot 1. */
    tap(OK_START_Pin); /* USE, EDIT, BACK. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* EDIT. */
    editor_row(POINT, false);
}

static void editor_fixture(bool curve, unsigned count)
{
    static profile_t slots[PROFILE_CUSTOM_SLOTS];
    boot_app();
    snapshot_slots(slots);
    for (unsigned slot = 0; slot < PROFILE_CUSTOM_SLOTS; ++slot) {
        profile_t *profile = &slots[slot];
        profile->kind = curve ? PROFILE_CURVE : PROFILE_STEPS;
        profile->count = count;
        memset(profile->values, 0, sizeof profile->values);
        for (unsigned i = 0; i < count; ++i) {
            if (curve)
                profile->values[i] = i == 0 ? 100 : 150;
            else {
                profile->values[2 * i] = 1000 + 100 * i;
                profile->values[2 * i + 1] = 30;
            }
        }
    }
    CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, slots, NULL) != STORAGE_SAVE_FAILED);
    settings_set_last_profile_id(PROFILE_BUILTIN_COUNT);
    CHECK(settings_save() != SETTINGS_SAVE_FAILED);
    idle(); /* Reset the flash controller and instrumentation, preserving pages. */
    boot_app();
}

static void editor_button_matrix(void)
{
    static const unsigned steps[] = {POINT, TEMP, TIME, ADD, DELETE, BACK};
    static const unsigned curve[] = {POINT, TEMP, BACK};
    for (unsigned fixture = 0; fixture < 3; ++fixture) {
        bool is_curve = fixture == 2;
        unsigned count = is_curve ? 48 : (fixture == 0 ? 1 : 8);
        const unsigned *fields = is_curve ? curve : steps;
        unsigned n = is_curve ? 3 : 6;
        for (unsigned field = 0; field < n; ++field) {
            for (unsigned move = 0; move < 2; ++move) {
                editor_fixture(is_curve, count);
                editor_open();
                for (unsigned j = 0; j < field; ++j)
                    tap(DOWN_Pin);
                editor_row(fields[field], false);
                tap(move ? UP_Pin : DOWN_Pin);
                unsigned next = (field + (move ? n - 1 : 1)) % n;
                editor_row(fields[next], false);
                tap(OK_START_Pin);
                if (fields[next] <= TIME) {
                    editor_row(fields[next], true);
                    tap(UP_Pin);
                    editor_row(fields[next], true);
                    tap(DOWN_Pin);
                    editor_row(fields[next], true);
                    tap(OK_START_Pin); /* Return to browsing. */
                    editor_row(fields[next], false);
                    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
                } else if (fields[next] == BACK) {
                    CHECK(lcd_text(0, 0, "CUSTOM 1", false) && browsing());
                    tap(OK_START_Pin);
                    tap(DOWN_Pin);
                    tap(OK_START_Pin); /* Reopen EDIT. */
                    editor_row(POINT, false);
                } else {
                    editor_row(fields[next], false);
                    bool allowed = fields[next] == ADD ? count < 8 : count > 1;
                    unsigned expected = fields[next] == ADD ? count + allowed : count - allowed;
                    CHECK(profiles_get_profile()->count == expected);
                    CHECK(host_flash_erases == allowed);
                    if (!allowed)
                        CHECK(lcd_text(0, 0, fields[next] == ADD ? "MAX 8 STEPS" : "MIN 1 STEP", false));
                }
                idle_heat();
            }
        }
    }
}

static void editor_no_record_on_unchanged_leave(void)
{
    boot_app();
    edit_profile(PROFILE_BUILTIN_COUNT);
    editor_row(POINT, false);
    unsigned erases = host_flash_erases;
    unsigned programs = host_flash_programs;
    tap(OK_START_Pin);
    tap(UP_Pin);
    tap(OK_START_Pin); /* POINT changed, with no profile record yet. */
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(OK_START_Pin); /* Unchanged TEMP. */
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(OK_START_Pin); /* Unchanged TIME. */
    CHECK(host_flash_erases == erases && host_flash_programs == programs);
    idle_heat();
}

static void editor_cycle_power(void)
{
    static profile_t saved_profile;
    saved_profile = *profiles_get_profile();
    CHECK(host_flash_erases == 1);
    CHECK(host_flash_programs == PROFILE_FLASH_BODY_SIZE / 2U + 1U);
    check_feedback(SETTINGS_SAVE_WRITTEN);
    idle();
    boot_app();
    check_profile(&saved_profile);
    editor_open();
}

static void editor_retry_failed_save(void)
{
    for (unsigned field = TEMP; field <= TIME; ++field) {
        editor_fixture(false, 3);
        editor_open();
        tap(DOWN_Pin); /* TEMP */
        tap(OK_START_Pin);
        tap(UP_Pin);
        host_flash_fail_unlock = 1;
        tap(OK_START_Pin);
        check_feedback(SETTINGS_SAVE_FAILED);
        CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1005);
        CHECK(host_flash_erases == 0 && host_flash_programs == 0);

        host_flash_fail_unlock = 0;
        if (field == TIME)
            tap(DOWN_Pin);
        tap(OK_START_Pin);
        tap(OK_START_Pin); /* Leave the field unchanged. */
        CHECK(host_flash_erases == 1);
        check_feedback(SETTINGS_SAVE_WRITTEN);

        tap(OK_START_Pin);
        tap(OK_START_Pin); /* A successful retry clears the pending save. */
        CHECK(memcmp(host_lcd[7], saved, sizeof saved) != 0);
        CHECK(host_flash_erases == 1);
        CHECK(host_flash_programs == PROFILE_FLASH_BODY_SIZE / 2U + 1U);

        tap(OK_START_Pin);
        tap(UP_Pin);
        host_flash_fail_unlock = 1;
        tap(OK_START_Pin);
        check_feedback(SETTINGS_SAVE_FAILED);
        idle();
        boot_app();
        CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1005);
        CHECK(profiles_segment(profiles_get_profile(), 0).duration_ms == 30000);
        editor_open();
        tap(DOWN_Pin);
        tap(OK_START_Pin);
        tap(OK_START_Pin);
        CHECK(memcmp(host_lcd[7], saved, sizeof saved) != 0);
        CHECK(host_flash_erases == 0 && host_flash_programs == 0);
    }
}

static void profile_save_buttons(void)
{
    editor_fixture(false, 3);
    editor_open();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    unsigned lcd_writes = host_lcd_writes;
    tap(OK_START_Pin);
    CHECK(host_lcd_writes_at_erase == lcd_writes);
    CHECK(host_lcd_writes > lcd_writes);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1005);
    editor_cycle_power();

    tap(DOWN_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    CHECK(profiles_segment(profiles_get_profile(), 0).duration_ms == 25000);
    editor_cycle_power();

    for (unsigned i = 0; i < 3; ++i)
        tap(DOWN_Pin);
    tap(OK_START_Pin);
    CHECK(profiles_get_profile()->count == 4);
    CHECK(profiles_get_edit_step() == 1);
    CHECK(profiles_segment(profiles_get_profile(), 1).target_c_x10 == 1005);
    CHECK(profiles_segment(profiles_get_profile(), 1).duration_ms == 30000);
    CHECK(profiles_segment(profiles_get_profile(), 2).target_c_x10 == 1100);
    editor_cycle_power();

    tap(OK_START_Pin);
    tap(UP_Pin);
    tap(OK_START_Pin);
    CHECK(host_flash_erases == 0);
    tap(UP_Pin); /* BACK */
    tap(UP_Pin); /* DELETE */
    tap(OK_START_Pin);
    CHECK(profiles_get_profile()->count == 3);
    CHECK(profiles_segment(profiles_get_profile(), 0).duration_ms == 25000);
    CHECK(profiles_segment(profiles_get_profile(), 1).target_c_x10 == 1100);
    editor_cycle_power();
}

static void editor_stop(void)
{
    editor_fixture(false, 3);
    editor_open();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    host_flash_fail_unlock = 1;
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_FAILED);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1005);
    host_flash_fail_unlock = 0;
    tap(OK_START_Pin); /* TEMP re-enters. */
    tap(UP_Pin);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1010);
    latch_stop();
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1005);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
    idle_heat();
    acknowledge_stop(); /* Slot 1 is still selected. */
    editor_open();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    tap(OK_START_Pin);
    CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1010);
    editor_cycle_power();
}

static void editor_cancel_point_and_time(void)
{
    editor_fixture(false, 3);
    editor_open();
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(profiles_get_edit_step() == 1);
    latch_stop();
    CHECK(profiles_get_edit_step() == 0);
    acknowledge_stop();
    editor_open();
    tap(DOWN_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(profiles_segment(profiles_get_profile(), 0).duration_ms == 35000);
    latch_stop();
    CHECK(profiles_segment(profiles_get_profile(), 0).duration_ms == 30000);
    acknowledge_stop(); /* The acknowledging OK saves nothing. */
    CHECK(profiles_segment(profiles_get_profile(), 0).duration_ms == 30000);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
    idle_heat();
}

static void editor_reopens_at_first_point(void)
{
    editor_fixture(false, 3);
    editor_open();
    tap(OK_START_Pin); /* Enter POINT. */
    tap(UP_Pin);
    tap(OK_START_Pin);
    CHECK(profiles_get_edit_step() == 1);
    tap(UP_Pin); /* BACK. */
    tap(OK_START_Pin);
    CHECK(profiles_get_edit_step() == 1);
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* EDIT again. */
    editor_row(POINT, false);
    CHECK(profiles_get_edit_step() == 0);
}

static void editor_curve_limits(void)
{
    editor_fixture(true, 48);
    editor_open();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    for (unsigned i = 0; i < 100; ++i)
        tap(DOWN_Pin);
    CHECK(profiles_get_profile()->values[0] == 1);
    for (unsigned i = 0; i < 260; ++i)
        tap(UP_Pin);
    CHECK(profiles_get_profile()->values[0] == 260);
    CHECK(host_flash_erases == 0);
}

/* A 5 by 5 block on the point, cut where the side column begins. */
static void editor_marker(unsigned x, unsigned y)
{
    for (unsigned col = x - 2U; col <= x + 2U && col < 108U; ++col)
        for (unsigned row = y - 2U; row <= y + 2U; ++row)
            CHECK(lcd_pixel(col, row));
}

static void editor_curve_pixels(void)
{
    editor_fixture(true, 48);
    editor_open();
    editor_marker(13, 38); /* 100 C at the start. */
    CHECK(lcd_text(0, 0, "0/47 100.0C 0S", false));
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(profiles_get_profile()->values[0] == 101);
    for (unsigned i = 0; i < 29; ++i)
        tap(UP_Pin);
    CHECK(profiles_get_profile()->values[0] == 130);
    editor_marker(13, 32);
    CHECK(!lcd_pixel(14, 40));
    CHECK(lcd_text(0, 30U, "130.0C", true) && lcd_text(0, 0, "0/47", false));
    CHECK(host_flash_erases == 0);
    tap(OK_START_Pin);
    editor_cycle_power();
    tap(OK_START_Pin);
    for (unsigned i = 0; i < 48; ++i)
        tap(UP_Pin);
    CHECK(profiles_get_edit_step() == 47);
    editor_marker(106, 29);
    CHECK(lcd_text(0, 0, "47/47", true) && lcd_text(0, 36U, "150.0C", false) && lcd_text(0, 78U, "470S", false));
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    CHECK(profiles_get_profile()->values[47] == 149);
    CHECK(profiles_get_total_duration_ms(profiles_get_profile()) == 470000U);
    latch_stop(); /* Roll back the last point. */
    CHECK(profiles_get_profile()->values[47] == 150);
    CHECK(host_flash_erases == 0);
}

static void editor_step_pixels(void)
{
    editor_fixture(false, 3);
    editor_open();
    editor_marker(44, 38);
    CHECK(lcd_pixel(22, 47)); /* First ramp, away from the marker. */
    CHECK(lcd_text(0, 0, "1/3 100.0C 30S", false));
    settings_set_display_units_f(true);
    tap(DOWN_Pin);
    editor_row(TEMP, false);
    CHECK(lcd_text(0, 0, "1/3 212.0F 30S", false));
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(profiles_segment(profiles_get_profile(), 0).duration_ms == 35000U);
    editor_marker(47, 38);
    CHECK(!lcd_pixel(22, 47) && lcd_pixel(22, 48));
    CHECK(!lcd_pixel(42, 36));
    CHECK(lcd_text(0, 6U * 11U, "35S", true)); /* Being changed. */
    CHECK(lcd_text(0, 0, "1/3", false) && lcd_text(0, 24, "212.0F", false));
    CHECK(host_flash_erases == 0);
}

static void editor_navigation_lock(void)
{
    for (unsigned run = 0; run < 2; ++run) {
        editor_fixture(false, 3);
        editor_open();
        tap(OK_START_Pin);
        if (run)
            app_toggle_profile(host_tick);
        else
            app_toggle_heat_force(host_tick);
        step();
        if (run) {
            CHECK(run_pause("PAUSE", true));
        } else {
            CHECK(!editor_entered()); /* The entered POINT field did not stay. */
        }
        tap(DOWN_Pin);
        tap(OK_START_Pin);
        CHECK(!profiles_get_status()->active && !control_get_status()->enabled);
    }
}

static void manual_feedback(void)
{
    boot_app();
    tap(UP_Pin);
    tap(OK_START_Pin); /* Manual hold menu. */
    tap(OK_START_Pin); /* Edit target. */
    tap(UP_Pin);
    int16_t edited_target = settings_get()->hold_target_c_x10;
    host_flash_corrupt_program = 1;
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_FAILED);
    CHECK(settings_get()->hold_target_c_x10 == edited_target);
    tap(OK_START_Pin); /* Re-enters edit, with heat still idle. */
    idle_heat();
}

static void manual_target(void)
{
    boot_app();
    int16_t initial_target = settings_get()->hold_target_c_x10;
    tap(UP_Pin);
    tap(OK_START_Pin); /* Manual hold menu. */
    tap(OK_START_Pin); /* Edit target. */
    tap(UP_Pin);
    CHECK(settings_get()->hold_target_c_x10 == initial_target + 5);
    tap(UP_Pin);
    CHECK(settings_get()->hold_target_c_x10 == initial_target + 10);
    tap(DOWN_Pin);
    CHECK(settings_get()->hold_target_c_x10 == initial_target + 5);
    CHECK(host_flash_erases == 0);
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_WRITTEN);
    CHECK(host_flash_erases == 1);

    boot_app();
    CHECK(settings_get()->hold_target_c_x10 == initial_target + 5);
    tap(UP_Pin);
    tap(OK_START_Pin); /* Manual hold menu. */
    tap(DOWN_Pin); /* TIME */
    tap(DOWN_Pin); /* Select START HOLD. */
    for (unsigned i = 0; i < 50; ++i)
        step();
    tap(OK_START_Pin);
    for (unsigned i = 0; i < 25; ++i)
        step();
    CHECK(control_get_status()->enabled);
    CHECK(control_get_status()->target_c_x10 == initial_target + 5);
}

static void manual_open(void)
{
    tap(UP_Pin);
    tap(OK_START_Pin);
}

static void check_manual_selection(unsigned item)
{
    CHECK(bake_selection(item));
}

static void manual_buttons(void)
{
    static const uint16_t keys[] = {UP_Pin, DOWN_Pin, OK_START_Pin};
    for (unsigned item = 0; item < 4; ++item) {
        for (unsigned key = 0; key < 3; ++key) {
            boot_app();
            manual_open();
            for (unsigned i = 0; i < item; ++i)
                tap(DOWN_Pin);
            check_manual_selection(item);
            for (unsigned i = 0; i < 50; ++i)
                step();
            tap(keys[key]);
            unsigned action = item;
            if (key != 2) {
                action = (item + (key == 0 ? 3 : 1)) % 4;
                check_manual_selection(action);
                idle_heat();
                tap(OK_START_Pin);
            }
            if (action == 2) {
                CHECK(control_get_status()->enabled);
                tap(OK_START_Pin);
                check_manual_selection(3);
            } else if (action == 3) {
                CHECK(main_menu(MENU_BAKE));
                tap(OK_START_Pin);
                check_manual_selection(0);
            } else {
                CHECK(bake_editing(action));
                tap(OK_START_Pin);
                CHECK_BYTES(host_lcd[7], saved, sizeof saved);
                check_manual_selection(action);
            }
            idle_heat();
        }
    }
}

static void bake_edit(void)
{
    boot_app();
    manual_open();
    CHECK(lcd_text(2, 0, "TIMER OFF", false));
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    CHECK(settings_get()->bake_minutes == 0);
    tap(DOWN_Pin);
    CHECK(settings_get()->bake_minutes == 0);
    tap(UP_Pin);
    CHECK(settings_get()->bake_minutes == 1);
    tap(DOWN_Pin);
    CHECK(settings_get()->bake_minutes == 0);

    button(UP_Pin, true);
    for (unsigned i = 0; i < 100 && settings_get()->bake_minutes == 1; ++i)
        step();
    CHECK(settings_get()->bake_minutes == 11);
    for (unsigned i = 0; i < 800 && settings_get()->bake_minutes < 720; ++i)
        step();
    button(UP_Pin, false);
    CHECK(settings_get()->bake_minutes == 720);
    tap(UP_Pin);
    CHECK(settings_get()->bake_minutes == 720);
    tap(DOWN_Pin);
    CHECK(settings_get()->bake_minutes == 719);
    CHECK(host_flash_erases == 0);
    idle_heat();
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_WRITTEN);
    CHECK(host_flash_erases == 1);
    boot_app();
    CHECK(settings_get()->bake_minutes == 719);
    manual_open();
    CHECK(lcd_text(2, 0, "TIMER 719 MIN", false));
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    button(DOWN_Pin, true);
    for (unsigned i = 0; i < 800 && settings_get()->bake_minutes != 0; ++i)
        step();
    button(DOWN_Pin, false);
    CHECK(settings_get()->bake_minutes == 0);
    host_flash_fail_erase = 1;
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_FAILED);
    CHECK(settings_get()->bake_minutes == 0);
    tap(OK_START_Pin);
    idle_heat();
    CHECK(bake_editing(BAKE_TIMER));
    boot_app();
    CHECK(settings_get()->bake_minutes == 719);
}

static void bake_edit_cancel(void)
{
    boot_app();
    manual_open();
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(settings_get()->bake_minutes == 1);
    latch_stop();
    CHECK(settings_get()->bake_minutes == 0);
    CHECK(host_flash_erases == 0);
    idle_heat();
}

static void save_feedback_cleared_by(uint16_t pin)
{
    for (unsigned fail = 0; fail <= 1; ++fail) {
        boot_app();
        tap(UP_Pin);
        tap(OK_START_Pin); /* Manual hold menu. */
        tap(OK_START_Pin); /* Edit target. */
        tap(UP_Pin);
        host_flash_fail_erase = fail;
        tap(OK_START_Pin);
        check_feedback(fail ? SETTINGS_SAVE_FAILED : SETTINGS_SAVE_WRITTEN);
        tap(pin);
        CHECK_BYTES(host_lcd[7], blank_row, sizeof blank_row);
        idle_heat();
    }
}

static void up_clears_feedback(void) { save_feedback_cleared_by(UP_Pin); }
static void down_clears_feedback(void) { save_feedback_cleared_by(DOWN_Pin); }

static void stop_clears_save_feedback(void)
{
    boot_app();
    tap(OK_START_Pin);
    host_flash_fail_erase = 1;
    tap(OK_START_Pin);
    CHECK(main_menu(MENU_RUN));
    tap(OK_START_Pin); /* A rapid RUN after NOT SAVED is ignored. */
    idle_heat();
    CHECK_BYTES(host_lcd[7], not_saved, sizeof not_saved);

    host_adc_fail[6] = 1;
    for (unsigned i = 0; i < 100 && supervisor_stop()->cause == STOP_NONE; ++i)
        step();
    CHECK(supervisor_stop()->cause == STOP_CJ);
    CHECK_BYTES(host_lcd[7], blank_row, sizeof blank_row);

    host_adc_fail[6] = 0;
    for (unsigned i = 0; i < 100 && !supervisor_stop()->ready; ++i)
        step();
    CHECK(supervisor_stop()->ready);
    tap(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    CHECK(main_menu(MENU_SELECT));
    no_save_message();
}

static void enter_units_edit(void)
{
    open_setup(tap, SET_UNITS);
    tap(OK_START_Pin); /* Edit units. */
}

static void units_hold_saves_on_confirm(void)
{
    boot_app();
    enter_units_edit();

    unsigned erases = host_flash_erases;
    uint8_t initial_units = app_get_status()->display_units_f;
    button(UP_Pin, true);
    uint8_t units = app_get_status()->display_units_f;
    CHECK(units != initial_units && settings_get()->display_units_f == units);
    CHECK(host_flash_erases == erases);
    unsigned repeats = 0;
    for (unsigned i = 0; i < 100 && repeats < 2; ++i) {
        step();
        uint8_t current_units = app_get_status()->display_units_f;
        repeats += current_units != units;
        units = current_units;
        CHECK(settings_get()->display_units_f == units);
        CHECK(host_flash_erases == erases);
    }
    CHECK(repeats == 2 && units != initial_units);
    button(UP_Pin, false);
    CHECK(host_flash_erases == erases);
    CHECK_BYTES(host_lcd[7], blank_row, sizeof blank_row);

    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_WRITTEN);
    CHECK(host_flash_erases == erases + 1);
    tap(OK_START_Pin); /* Re-enter edit and confirm without changing units. */
    idle_heat();
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_UNCHANGED);
    CHECK(host_flash_erases == erases + 1 && host_eeprom_writes == 0);
}

static void manual_stop_restores(void)
{
    boot_app();
    settings_data_t initial = *settings_get();
    tap(UP_Pin);
    tap(OK_START_Pin); /* BAKE/MANUAL MODE. */
    tap(OK_START_Pin); /* Edit the setpoint. */
    tap(UP_Pin);
    CHECK(settings_get()->hold_target_c_x10 == initial.hold_target_c_x10 + 5);

    latch_stop();
    CHECK_BYTES(settings_get(), &initial, sizeof initial);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
    acknowledge_stop();

    settings_set_control_deadband_c_x10(initial.control_deadband_c_x10 + 5);
    CHECK(app_save_settings() == SETTINGS_SAVE_WRITTEN);
    boot_app();
    CHECK(settings_get()->hold_target_c_x10 == initial.hold_target_c_x10);
    CHECK(settings_get()->control_deadband_c_x10 == initial.control_deadband_c_x10 + 5);
}

static void units_stop_restores(void)
{
    boot_app();
    enter_units_edit();
    settings_data_t initial = *settings_get();
    tap(UP_Pin);
    CHECK(settings_get()->display_units_f != initial.display_units_f);
    CHECK(app_get_status()->display_units_f == settings_get()->display_units_f);

    host_adc_fail[6] = 1;
    for (unsigned i = 0; i < 100 && supervisor_stop()->cause == STOP_NONE; ++i)
        step();
    CHECK(supervisor_stop()->cause == STOP_CJ);
    CHECK_BYTES(settings_get(), &initial, sizeof initial);
    CHECK(app_get_status()->display_units_f == initial.display_units_f);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);

    host_adc_fail[6] = 0;
    for (unsigned i = 0; i < 100 && !supervisor_stop()->ready; ++i)
        step();
    CHECK(supervisor_stop()->ready);
    tap(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE);
    CHECK_BYTES(settings_get(), &initial, sizeof initial);
    CHECK(app_get_status()->display_units_f == initial.display_units_f);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
}

static void check_setup_records(const settings_data_t *settings, const profile_t *profile,
                                  const uint8_t *flash)
{
    CHECK_BYTES(settings_get(), settings, sizeof *settings);
    CHECK_BYTES(profiles_get_profile(), profile, sizeof *profile);
    CHECK(app_get_status()->display_units_f == settings->display_units_f);
    CHECK(control_get_status()->target_c_x10 == settings->hold_target_c_x10);
    CHECK(control_get_status()->deadband_c_x10 == settings->control_deadband_c_x10);
    CHECK(control_get_status()->cool_margin_c_x10 == settings->control_cool_margin_c_x10);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0 && host_eeprom_writes == 0);
    CHECK_BYTES(host_flash, flash, HOST_FLASH_SIZE);
    CHECK(host_resets == 0 && supervisor_stop()->cause == STOP_NONE);
}

/* Two OK presses on each row of SETUP do that row's action and nothing else: no heat, and no record changes. */
static void setup_two_presses(void)
{
    static uint8_t flash[HOST_FLASH_SIZE];
    static profile_t slots[PROFILE_CUSTOM_SLOTS];
    editor_fixture(false, 3); /* Valid flash records with all eight slots non-default. */
    change_settings(1);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    idle();
    boot_app();
    settings_data_t settings = *settings_get();
    snapshot_slots(slots);
    profiles_select_slot(0);
    memcpy(flash, host_flash, sizeof flash);

    for (unsigned item = 0; item < SET_COUNT; ++item) {
        boot_app();
        storage_diag_reset();
        open_setup(tap, item);
        for (unsigned press = 0; press < 2; ++press) {
            for (unsigned i = 0; i < 50; ++i)
                step(); /* Beyond the simulated start guard. */
            tap(OK_START_Pin);
            CHECK(!control_get_status()->enabled && !profiles_get_status()->active);
            CHECK((app_get_status()->fan_forced_on != 0) == (item == SET_MANUAL_FAN && press == 0));
            CHECK((storage_diag_has_run() != 0) == (item == SET_DIAG && press == 1));
            check_setup_records(&settings, &slots[0], flash);
        }
        if (item == SET_RESET || item == SET_AUTO_TUNE || item == SET_HEATER_MODEL)
            CHECK(setup_selected(item)); /* BACK is what the page it opens offers first. */
        if (item == SET_BACK)
            CHECK(setup_selected(SET_UNITS)); /* Out to MAIN MENU and in again. */
        for (unsigned slot = 0; slot < PROFILE_CUSTOM_SLOTS; ++slot) {
            profiles_select_slot(slot);
            check_profile(&slots[slot]);
        }
    }

    boot_app();
    open_setup(tap, SET_RESET);
    tap(OK_START_Pin); /* FACTORY RESET with BACK selected. */
    tap(UP_Pin);       /* Explicitly select RESET. */
    tap(OK_START_Pin);
    CHECK(host_resets == 1);
    boot_app();
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305);
    for (unsigned slot = 0; slot < PROFILE_CUSTOM_SLOTS; ++slot) {
        profiles_select_slot(slot);
        CHECK(profiles_get_profile()->count == 4);
        CHECK(profiles_segment(profiles_get_profile(), 0).target_c_x10 == 1500);
    }
}

static void reset_through_buttons(settings_save_result_t result)
{
    boot_app(); /* Whatever page the last call left, start from MAIN MENU. */
    open_setup(tap, SET_RESET);
    tap(OK_START_Pin);
    tap(UP_Pin); /* Select RESET. */
    unsigned resets = host_resets;
    button(OK_START_Pin, true);
    CHECK(host_resets == resets + 1);
    boot_app();
    const uint8_t *feedback = result == SETTINGS_SAVE_FAILED ? not_saved : saved;
    size_t feedback_size = result == SETTINGS_SAVE_FAILED ? sizeof not_saved : sizeof saved;
    uint8_t home_items[3][sizeof host_lcd[2]];
    for (unsigned i = 0; i < 3; ++i)
        memcpy(home_items[i], host_lcd[2 + 2 * i], sizeof home_items[i]);
    for (unsigned tick = 0; tick < 4; ++tick) {
        CHECK(!(GPIOB->IDR & OK_START_Pin));
        step();
        CHECK_BYTES(host_lcd[7], feedback, feedback_size);
        for (unsigned i = 0; i < 3; ++i)
            CHECK_BYTES(host_lcd[2 + 2 * i], home_items[i], sizeof home_items[i]);
    }
    check_feedback(result); /* Also count the beeps with OK still held. */
    button(OK_START_Pin, false);
    CHECK_BYTES(host_lcd[7], feedback, feedback_size);
}

static void factory_reset_feedback(void)
{
    boot_app();
    settings_data_t defaults = *settings_get();
    static profile_t profile_defaults;
    profiles_select_slot(0U);
    profile_defaults = *profiles_get_profile();
    change_settings(1);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    settings_data_t old = *settings_get();
    change_profile(1);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    profile_t old_profile = *profiles_get_profile();

    host_flash_fail_erase = 1;
    reset_through_buttons(SETTINGS_SAVE_FAILED);
    CHECK(!strcmp(profiles_get_profile()->name, "SAC305"));
    CHECK(main_menu(MENU_SELECT));
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "SAC305", false) && browsing());
    CHECK(memcmp(host_lcd[7], not_saved, sizeof not_saved) != 0);
    idle_heat();
    settings_init();
    CHECK_BYTES(settings_get(), &old, sizeof old);
    profiles_init();
    check_profile(&old_profile);

    host_flash_fail_erase = 0;
    reset_through_buttons(SETTINGS_SAVE_WRITTEN);
    tap(OK_START_Pin);
    CHECK(lcd_text(0, 0, "SAC305", false) && browsing());
    CHECK(memcmp(host_lcd[7], saved, sizeof saved) != 0);
    idle_heat();
    settings_init();
    CHECK_BYTES(settings_get(), &defaults, sizeof defaults);
    profiles_init();
    check_profile(&profile_defaults);

    unsigned erases = host_flash_erases;
    reset_through_buttons(SETTINGS_SAVE_UNCHANGED);
    tap(OK_START_Pin);
    idle_heat();
    CHECK(host_flash_erases == erases && host_eeprom_writes == 0);
}

static void factory_reset_profile_save_failure(void)
{
    boot_app();
    settings_data_t defaults = *settings_get();
    change_settings(1);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    profiles_select_slot(0U);
    change_profile(1);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    profile_t old_profile = *profiles_get_profile();

    /* Let the settings record finish, then fail the first profile halfword. */
    host_flash_fail_program = host_flash_programs + RECORD_SIZE / 2U + 1U;
    settings_save_result_t result = app_factory_reset();
    CHECK(host_flash_programs == host_flash_fail_program);
    CHECK(host_flash_last_program == PROFILE_SLOT_B_ADDR);
    boot_app();
    CHECK_BYTES(settings_get(), &defaults, sizeof defaults);
    profiles_select_slot(0U);
    check_profile(&old_profile);
    CHECK(result == SETTINGS_SAVE_FAILED);
}

/* A chip that reports under 128 KB gets no store write by any route. What it holds still loads. */
static void small_flash_refuses_every_write(void)
{
    static const uint32_t measured[HEAT_CONSTANTS] = {31000000U, 6500000U, 2100000U, 3200U, 250000U};
    static const uint16_t small[] = {0U, 64U, 127U};
    static uint8_t body[PROFILE_FLASH_BODY_SIZE];
    static uint8_t before[HOST_FLASH_SIZE];
    boot_app();
    change_settings(1);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    profiles_select_slot(0U);
    change_profile(1);
    CHECK(profiles_save() == STORAGE_SAVE_WRITTEN);
    settings_data_t settings = *settings_get();
    profile_t slot = *profiles_get_by_id(PROFILE_BUILTIN_COUNT);
    profile_t other = slot;
    memcpy(other.name, "REFUSED", sizeof "REFUSED");
    memset(other.name + sizeof "REFUSED", 0, sizeof other.name - sizeof "REFUSED");
    memcpy(before, host_flash, sizeof before);

    for (unsigned i = 0; i < sizeof small / sizeof small[0]; ++i) {
        host_flash_size_kb = small[i];
        CHECK(storage_flash_too_small() && storage_flash_size_kb() == small[i]);
        idle();
        settings_init();
        profiles_init();
        CHECK_BYTES(settings_get(), &settings, sizeof settings);
        CHECK_BYTES(profiles_get_by_id(PROFILE_BUILTIN_COUNT), &slot, sizeof slot);

        change_settings(2);
        CHECK(settings_save() == SETTINGS_SAVE_FAILED);
        CHECK(settings_set_heat_model(measured));
        CHECK(settings_save() == SETTINGS_SAVE_FAILED);
        profiles_select_slot(0U);
        change_profile(2);
        CHECK(profiles_save() == STORAGE_SAVE_FAILED);
        CHECK(profiles_replace_slot(1U, &other) == STORAGE_SAVE_FAILED);
        CHECK(profiles_restore_defaults() == STORAGE_SAVE_FAILED);
        CHECK(app_factory_reset() == SETTINGS_SAVE_FAILED);
        static const uint32_t pages[] = {SETTINGS_SLOT_A_ADDR, SETTINGS_SLOT_B_ADDR,
                                         PROFILE_SLOT_A_ADDR, PROFILE_SLOT_B_ADDR};
        for (unsigned page = 0; page < 4U; ++page)
            CHECK(storage_write_flash_page(pages[page], body,
                                           page < 2U ? SETTINGS_FLASH_BODY_SIZE : PROFILE_FLASH_BODY_SIZE,
                                           VALID_MARK) != 0);
        CHECK(host_flash_erases == 0 && host_flash_programs == 0 && host_flash_locked);
        CHECK_BYTES(host_flash, before, sizeof before);
    }

    host_flash_size_kb = STORAGE_FLASH_MIN_KB;
    CHECK(!storage_flash_too_small());
    idle();
    settings_init();
    change_settings(2);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
}

/* The panel's saves and its factory reset show NOT SAVED on a small chip. */
static void small_flash_shows_not_saved(void)
{
    host_flash_size_kb = 64U;
    boot_app();
    tap(UP_Pin);
    tap(OK_START_Pin); /* Manual hold menu. */
    tap(OK_START_Pin); /* Edit target. */
    tap(UP_Pin);
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_FAILED);
    boot_app();
    reset_through_buttons(SETTINGS_SAVE_FAILED);
    CHECK(host_flash_erases == 0 && host_flash_programs == 0);
}

/* SETUP's value rows: what each reads, its step, the larger step of a held key, its limits and how the limits
 * show in each unit. Temperature differences convert without the 32 degrees. */
static int set_duty(void) { return settings_get()->profile_fan_duty_percent; }
static int set_case(void) { return settings_get()->case_fan_cj_setpoint_c_x10; }
static int set_left_gain(void) { return settings_get()->left_gain_x1000; }
static int set_left_offset(void) { return settings_get()->left_offset_c_x10; }
static int set_right_gain(void) { return settings_get()->right_gain_x1000; }
static int set_right_offset(void) { return settings_get()->right_offset_c_x10; }
static int set_deadband(void) { return settings_get()->control_deadband_c_x10; }
static int set_graph_temp(void) { return settings_get_graph_temp_scale_extra_percent(); }

typedef struct {
    unsigned item;
    int (*read)(void);
    int step, fast, min, max;
    const char *shown[2][2]; /* C then F; at the lower limit, then the upper. */
} setup_value_t;

/* The place along DEFAULT, OFF, the ten tunes by name, 0.1 S to 20.0 S. */
static int read_finish_beep(void)
{
    int beep = settings_get()->finish_beep;
    for (unsigned i = 0; i < tunes_count(); ++i)
        if (tunes_get(i)->number == beep)
            return 2 + (int)i;
    return beep == 0 ? 0 : beep == 251 ? 1 : beep + 11;
}

static int read_unified_offset(void) { return settings_get()->unified_offset_c_x10; }

static const setup_value_t setup_values[] = {
    {SET_PROFILE_FAN, set_duty, 1, 5, 0, 100, {{"0%", "100%"}, {"0%", "100%"}}},
    {SET_CASE_FAN, set_case, 5, 4, 200, 700, {{"20.0C", "70.0C"}, {"68.0F", "158.0F"}}},
    {SET_LEFT_GAIN, set_left_gain, 1, 10, 800, 1200, {{"0.800", "1.200"}, {"0.800", "1.200"}}},
    {SET_LEFT_OFFSET, set_left_offset, 1, 10, -200, 200, {{"-20.0C", "20.0C"}, {"-36.0F", "36.0F"}}},
    {SET_RIGHT_GAIN, set_right_gain, 1, 10, 800, 1200, {{"0.800", "1.200"}, {"0.800", "1.200"}}},
    {SET_RIGHT_OFFSET, set_right_offset, 1, 10, -200, 200, {{"-20.0C", "20.0C"}, {"-36.0F", "36.0F"}}},
    {SET_UNIFIED_OFFSET, read_unified_offset, 5, 2, -300, 300, {{"-30.0C", "30.0C"}, {"-54.0F", "54.0F"}}},
    {SET_DEADBAND, set_deadband, 5, 4, 5, 300, {{"0.5C", "30.0C"}, {"0.9F", "54.0F"}}},
    {SET_GRAPH_TEMP, set_graph_temp, 5, 2, 0, 100, {{"+0%", "+100%"}, {"+0%", "+100%"}}},
    {SET_FINISH_BEEP, read_finish_beep, 1, 10, 0, 211, {{"DEFAULT", "20.0S"}, {"DEFAULT", "20.0S"}}},
};

/* Holds the key until the value reaches limit. Every change is the step or, later, the larger step (the last may be
 * cut short by the limit), and both are seen when the range allows. */
static void hold_to(const setup_value_t *value, uint16_t pin, int limit)
{
    int direction = limit > value->read() ? 1 : -1;
    int distance = (limit - value->read()) * direction;
    int last = value->read();
    bool small = false, large = false;
    button(pin, true);
    for (unsigned i = 0; i < 20000U; ++i) {
        int now = value->read();
        if (now != last) {
            int delta = (now - last) * direction;
            if (now == limit)
                CHECK(delta > 0 && delta <= value->step * value->fast);
            else if (delta == value->step) {
                CHECK(!large); /* Once fast, it stays fast. */
                small = true;
            } else {
                CHECK(delta == value->step * value->fast);
                large = true;
            }
            last = now;
        }
        if (now == limit)
            break;
        step();
    }
    CHECK(value->read() == limit);
    if (distance > 14 * value->step)
        CHECK(small && large);
    button(pin, false);
    tap(pin);
    CHECK(value->read() == limit); /* A press beyond the limit changes nothing. */
}

static bool value_shown(unsigned item, const char *text)
{
    if (item == SET_UNIFIED_OFFSET)
        return setup_unified_value(setup_page(item), text, true);
    return setup_value(setup_page(item), text, true);
}

static void setup_edits_every_value(void)
{
    for (unsigned fahrenheit = 0; fahrenheit < 2; ++fahrenheit) {
        for (unsigned i = 0; i < sizeof setup_values / sizeof setup_values[0]; ++i) {
            const setup_value_t *value = &setup_values[i];
            host_flash_reset_controller();
            boot_app();
            settings_set_defaults();
            settings_set_display_units_f((uint8_t)fahrenheit);
            app_refresh_settings_display();
            CHECK(settings_save() != SETTINGS_SAVE_FAILED);
            boot_app();
            int before = value->read();
            open_setup(tap, value->item);
            unsigned erases = host_flash_erases, programs = host_flash_programs;
            tap(UP_Pin); /* Not editing: the cursor moves and the value stays. */
            tap(DOWN_Pin);
            CHECK(value->read() == before && setup_selected(value->item));
            tap(OK_START_Pin);
            CHECK(ui_editing() && side_box(40U, 54U, true) && small_text(111U, 48U, "SAVE", true));
            tap(UP_Pin);
            CHECK(value->read() == (before + value->step > value->max ? value->max : before + value->step));
            hold_to(value, DOWN_Pin, value->min);
            CHECK(value_shown(value->item, value->shown[fahrenheit][0]));
            hold_to(value, UP_Pin, value->max);
            CHECK(value_shown(value->item, value->shown[fahrenheit][1]));
            CHECK(host_flash_erases == erases && host_flash_programs == programs);
            tap(OK_START_Pin);
            CHECK(!ui_editing());
            check_feedback(SETTINGS_SAVE_WRITTEN);
            boot_app();
            CHECK(value->read() == value->max);
            idle_heat();
        }
    }
}

static void setup_stop_restores_every_value(void)
{
    for (unsigned i = 0; i <= sizeof setup_values / sizeof setup_values[0]; ++i) {
        bool units = i == sizeof setup_values / sizeof setup_values[0];
        boot_app();
        settings_data_t before = *settings_get();
        unsigned erases = host_flash_erases, programs = host_flash_programs;
        open_setup(tap, units ? SET_UNITS : setup_values[i].item);
        tap(OK_START_Pin);
        tap(DOWN_Pin);
        tap(UP_Pin);
        tap(units || i != 0 ? UP_Pin : DOWN_Pin);
        CHECK(memcmp(settings_get(), &before, sizeof before));
        latch_stop();
        CHECK(!ui_editing());
        CHECK_BYTES(settings_get(), &before, sizeof before);
        CHECK(host_flash_erases == erases && host_flash_programs == programs);
        acknowledge_stop();
        CHECK_BYTES(settings_get(), &before, sizeof before);
    }
}

static void setup_shows_the_probe_being_calibrated(void)
{
    boot_app();
    open_setup(tap, SET_LEFT_GAIN);
    CHECK(lcd_text(6, 0, "TEMP 25.0C", false));
    tap(DOWN_Pin);
    CHECK(setup_selected(SET_LEFT_OFFSET) && lcd_text(6, 0, "TEMP 25.0C", false));
    tap(OK_START_Pin);
    button(DOWN_Pin, true);
    for (unsigned i = 0; i < 2000U && settings_get()->left_offset_c_x10 > -100; ++i)
        step();
    button(DOWN_Pin, false);
    for (unsigned i = 0; i < 100; ++i)
        step();
    char temp[24], expect[40];
    int shown = app_get_status()->temps.left_display_x10;
    CHECK(shown < 200);
    snprintf(temp, sizeof temp, "%d.%dC", shown / 10, shown % 10);
    snprintf(expect, sizeof expect, "TEMP %s", temp);
    CHECK(lcd_text(6, 0, expect, false));
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    CHECK(setup_selected(SET_RIGHT_GAIN) && lcd_text(6, 0, "TEMP 25.0C", false));
    tap(DOWN_Pin);
    CHECK(setup_selected(SET_RIGHT_OFFSET) && lcd_text(6, 0, "TEMP 25.0C", false));
    tap(DOWN_Pin);
    CHECK(setup_selected(SET_UNIFIED_OFFSET) && lcd_text(6, 0, "AT 200 C", false));
    CHECK(setup_unified_value(setup_page(SET_UNIFIED_OFFSET), "0.0C", true));
    tap(DOWN_Pin);
    CHECK(setup_selected(SET_DEADBAND));
    for (unsigned x = 0; x < 108; ++x)
        CHECK(host_lcd[6][x] == 0);
    idle_heat();
}

static void idle_diagnostics_prompt(void)
{
    boot_app();
    open_setup(tap, SET_DIAG);
    tap(OK_START_Pin);
    CHECK(storage_diag_has_run() == 0U);
    CHECK(lcd_text(6, 0, "OK TEST EEPROM", false));
}

int main(void)
{
    int failed = test_case("power cut at every save operation across both pages", power_loss);
    failed |= test_case("a store written by 9295408 loads unchanged", previous_firmware_image);
    failed |= test_case("a store written by stage6 loads unchanged", stage6_image);
    failed |= test_case("a store written by 2b67a7b loads with no unified offset", image_2b67a7b);
    failed |= test_case("old records' spare byte, 0 or 255, gives the old sound", old_records_sound_as_before);
    failed |= test_case("a small flash size refuses every store write", small_flash_refuses_every_write);
    failed |= test_case("the panel shows NOT SAVED on a small flash size", small_flash_shows_not_saved);
    failed |= test_case("the heater model is stored whole, range checked and defaulted", heat_model_record);
    failed |= test_case("power loss while the model is saved leaves the old set or the new", heat_model_power_loss);
    failed |= test_case("flash selects newest, validates metadata, handles wrap and avoids wear", newest_and_no_wear);
    failed |= test_case("old settings version loads defaults without migration", previous_settings_record);
    failed |= test_case("direct flash safety and page guards", storage_guards);
    failed |= test_case("flash error and read-back paths relock and preserve the old record", failed_writes);
    failed |= test_case("each invalid loaded field falls back independently", range_checks);
    failed |= test_case("flash budget accounts for stalls without feeding the watchdog", flash_feed_budget);
    failed |= test_case("flash budget includes elapsed time since the last feed", flash_elapsed_since_feed);
    failed |= test_case("flash budget caps reservations at 500 ms", flash_deadline);
    failed |= test_case("an actual flash save charges exactly 42 ms", flash_save_charge);
    failed |= test_case("custom profile survives reboot, skips unchanged saves and excludes built-ins", profile_round_trip);
    failed |= test_case("profile survives a cut at every operation in either slot", profile_power_loss);
    failed |= test_case("invalid profile records fall back to the older copy or defaults, idle", profile_invalid_records);
    failed |= test_case("profile record charges exactly 74 ms and refuses at 73 ms left", profile_save_charge);
    failed |= test_case("eight named slots, working step edits, limits and factory reset", custom_slot_edits);
    failed |= test_case("profile flash refusals keep the custom edit in RAM until reboot", profile_save_refusals);
    failed |= test_case("built-in selection feedback and guarded RUN", builtin_feedback);
    failed |= test_case("no built-in that has run on an oven is marked UNTESTED", builtin_preview_label);
    mark_builtins = true;
    failed |= test_case("UNTESTED marks a built-in not yet run on SELECT PROFILE and MAIN MENU, and no custom", builtin_preview_label);
    mark_builtins = false;
    failed |= test_case("SELECT PROFILE and its USE, EDIT and BACK boxes keep the chosen slot and heat idle", custom_buttons);
    failed |= test_case("built-in and custom selection survive reboot and a failed save holds for the session", remembered_profiles);
    failed |= test_case("out-of-range remembered profile boots to SAC305", invalid_remembered_profile);
    failed |= test_case("slot 8 keeps all 18 name characters on LCD and serial and leaves slots 1-7 unchanged", run_named_slot_eight);
    failed |= test_case("custom target editor saves 260 C and clamps higher edits", custom_target_limit);
    failed |= test_case("editor button matrix on one step, eight steps and 48 curve points", editor_button_matrix);
    failed |= test_case("POINT and unchanged TEMP or TIME never create a flash record", editor_no_record_on_unchanged_leave);
    failed |= test_case("unchanged TEMP and TIME retry a failed profile save", editor_retry_failed_save);
    failed |= test_case("editor save points write one record and survive reboot", profile_save_buttons);
    failed |= test_case("editor refuses saves and rolls back on a stop", editor_stop);
    failed |= test_case("a stop cancels POINT and TIME, and the acknowledging OK saves nothing", editor_cancel_point_and_time);
    failed |= test_case("EDIT reopens at the first point", editor_reopens_at_first_point);
    failed |= test_case("SETUP rows preserve records and only their own OK action acts", setup_two_presses);
    failed |= test_case("SETUP edits every value in steps, within its limits, in either unit", setup_edits_every_value);
    failed |= test_case("a stop restores the SETUP value being edited", setup_stop_restores_every_value);
    failed |= test_case("SETUP shows the temperature of the probe being calibrated", setup_shows_the_probe_being_calibrated);
    failed |= test_case("curve edits clamp to whole degrees 1 through 260", editor_curve_limits);
    failed |= test_case("curve marker tracks point zero, temperature and the last point", editor_curve_pixels);
    failed |= test_case("step marker follows time changes and temperature uses display units", editor_step_pixels);
    failed |= test_case("run and hold navigation bypass the editor", editor_navigation_lock);
    failed |= test_case("manual save feedback and safe next OK", manual_feedback);
    failed |= test_case("manual target moves both ways, persists and is used by START HOLD", manual_target);
    failed |= test_case("MAN HOLD idle buttons and the next OK in every selection", manual_buttons);
    failed |= test_case("bake editor steps, repeats, clamps, saves on OK and reports failure", bake_edit);
    failed |= test_case("a latched stop reverts the timer being edited", bake_edit_cancel);
    failed |= test_case("UP clears SAV and NOT SAVED", up_clears_feedback);
    failed |= test_case("DOWN clears SAV and NOT SAVED", down_clears_feedback);
    failed |= test_case("failed save guards RUN and stop screen clears feedback", stop_clears_save_feedback);
    failed |= test_case("holding UP in UNITS saves only on OK", units_hold_saves_on_confirm);
    failed |= test_case("a stop restores the setpoint being edited before a later save", manual_stop_restores);
    failed |= test_case("a latched stop restores unconfirmed units before acknowledgement", units_stop_restores);
    failed |= test_case("factory reset boot feedback and safe next OK", factory_reset_feedback);
    failed |= test_case("factory reset reports failure when only the profile write fails", factory_reset_profile_save_failure);
    failed |= test_case("idle Diagnostics displays OK TEST EEPROM", idle_diagnostics_prompt);
    return failed;
}
