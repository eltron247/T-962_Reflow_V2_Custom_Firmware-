#include "app.h"
#include "control.h"
#include "storage.h"
#include "supervisor.h"
#include "ui.h"
#include "test.h"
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

static void boot_app(void)
{
    host_adc[0] = 0U;
    host_adc[2] = 0U;
    host_adc[6] = 1992U;
    app_init();
    CHECK(supervisor_stop()->cause == STOP_NONE);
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

static void interrupt_save(unsigned operation)
{
    host_flash_power_cut = cut_power;
    host_flash_cut_at = operation;
    if (setjmp(power_cut) == 0) {
        settings_save();
        CHECK(0 && "save did not reach the selected operation");
    }
    CHECK(host_flash_ops == operation);
    idle();
    settings_init();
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
                interrupt_save(operation);
                bool committed = memcmp(page_at(target), after + (target - HOST_FLASH_BASE),
                                        RECORD_SIZE) == 0;
                CHECK_BYTES(settings_get(), committed ? &next : &old, sizeof old);
                CHECK_BYTES(page_at(newest), before + (newest - HOST_FLASH_BASE),
                            SETTINGS_PAGE_SIZE);
                CHECK_BYTES(page_at(0x0800F800U), before + 2U * SETTINGS_PAGE_SIZE,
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

static void check_refusal(uint32_t address)
{
    uint8_t body[SETTINGS_FLASH_BODY_SIZE] = {0};
    uint8_t before[HOST_FLASH_SIZE];
    memcpy(before, host_flash, sizeof before);
    CHECK(storage_write_settings_page(address, body, sizeof body, VALID_MARK) != 0);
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
    check_refusal(0x0800F800U);
    idle();
    RCC->CR = RCC_CR_HSION;
    check_refusal(SETTINGS_SLOT_A_ADDR);
    idle();
    RCC->CR = RCC_CR_HSIRDY;
    check_refusal(SETTINGS_SLOT_A_ADDR);

    idle();
    uint8_t body[SETTINGS_FLASH_BODY_SIZE] = {0};
    unsigned off_writes = host_heat_off_writes;
    CHECK(storage_write_settings_page(SETTINGS_SLOT_A_ADDR, body, sizeof body, VALID_MARK) == 0);
    CHECK(host_flash_erases == 1 && host_flash_heat_low_at_erase);
    CHECK(host_flash_heat_off_writes_at_erase > off_writes && host_flash_locked);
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
            .calib_left_offset_c_x10 = 200, .calib_right_offset_c_x10 = -200,
            .hold_target_c_x10 = 2600, .control_deadband_c_x10 = 300,
            .control_cool_margin_c_x10 = 10, .display_units_f = 1,
            .profile_fan_duty_percent = 100, .case_fan_cj_setpoint_c_x10 = 200,
            .graph_temp_scale_extra_percent = 0, .graph_time_scale_extra_percent = 100,
            .last_builtin_profile_plus1 = PROFILE_BUILTIN_SAC305 == 0 ? PROFILE_BUILTIN_COUNT : 1U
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
    BAD_FIELD(calib_left_offset_c_x10, -201); BAD_FIELD(calib_left_offset_c_x10, 201);
    BAD_FIELD(calib_right_offset_c_x10, -201); BAD_FIELD(calib_right_offset_c_x10, 201);
    BAD_FIELD(hold_target_c_x10, 299);       BAD_FIELD(hold_target_c_x10, 2601);
    BAD_FIELD(control_deadband_c_x10, 4);    BAD_FIELD(control_deadband_c_x10, 301);
    BAD_FIELD(control_cool_margin_c_x10, 9); BAD_FIELD(control_cool_margin_c_x10, 501);
    BAD_FIELD(display_units_f, 2);
    BAD_FIELD(profile_fan_duty_percent, 101);
    BAD_FIELD(case_fan_cj_setpoint_c_x10, 199); BAD_FIELD(case_fan_cj_setpoint_c_x10, 701);
    BAD_FIELD(graph_temp_scale_extra_percent, 101);
    BAD_FIELD(graph_time_scale_extra_percent, 101);
    BAD_FIELD(last_builtin_profile_plus1, 0);
    BAD_FIELD(last_builtin_profile_plus1, PROFILE_BUILTIN_COUNT + 1);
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

static void service_menu(void)
{
    button(UP_Pin | DOWN_Pin, true);
    for (unsigned i = 0; i < 130; ++i)
        step();
    button(UP_Pin | DOWN_Pin, false);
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

static void builtin_feedback(void)
{
    boot_app();
    tap(OK_START_Pin); /* Built-in menu. */
    host_flash_fail_erase = 1;
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_FAILED);
    tap(DOWN_Pin); /* Highlight BACK. */
    tap(OK_START_Pin); /* Back from preview, with heat still idle. */
    idle_heat();

    unsigned erases = host_flash_erases;
    host_flash_fail_erase = 0;
    tap(OK_START_Pin);
    CHECK_BYTES(host_lcd[7], blank_row, sizeof blank_row);
    CHECK(beeps() == 1);
    CHECK(host_flash_erases == erases + 1);
    tap(DOWN_Pin);
    tap(OK_START_Pin);
    idle_heat();

    erases = host_flash_erases;
    tap(OK_START_Pin);
    CHECK_BYTES(host_lcd[7], blank_row, sizeof blank_row);
    CHECK(beeps() == 1);
    CHECK(host_flash_erases == erases);
    tap(OK_START_Pin); /* START is highlighted after selection. */
    CHECK(profiles_get_status()->active);
    CHECK(host_eeprom_writes == 0);
}

static void builtin_preview_label(void)
{
    static const uint8_t untested[] = {
        0x3F,0x40,0x40,0x40,0x3F,0, 0x7F,0x02,0x0C,0x10,0x7F,0, 0x01,0x01,0x7F,0x01,0x01,0,
        0x7F,0x49,0x49,0x49,0x41,0, 0x46,0x49,0x49,0x49,0x31,0, 0x01,0x01,0x7F,0x01,0x01,0,
        0x7F,0x49,0x49,0x49,0x41,0, 0x7F,0x41,0x41,0x22,0x1C,0
    };
    static const uint8_t glyph_x[] = {0x63,0x14,0x08,0x14,0x63,0};

    boot_app();
    tap(OK_START_Pin); /* Built-in menu. */
    for (unsigned id = settings_get_last_builtin_profile_id(); id > 0; --id)
        tap(UP_Pin);

    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        tap(OK_START_Pin);
        CHECK(settings_get_last_builtin_profile_id() == id);
        CHECK_BYTES(&host_lcd[0][80], untested, sizeof untested);
        if (id == PROFILE_BUILTIN_NC191AX50)
            CHECK_BYTES(&host_lcd[0][36], glyph_x, sizeof glyph_x);
        tap(DOWN_Pin); /* Highlight BACK. */
        tap(OK_START_Pin);
        tap(DOWN_Pin); /* Next built-in or menu BACK. */
    }

    tap(OK_START_Pin); /* Home. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Custom menu. */
    tap(OK_START_Pin); /* Custom preview. */
    CHECK_BYTES(&host_lcd[0][80], blank_row, sizeof untested);
    idle_heat();
}

static void custom_target_limit(void)
{
    boot_app();
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Custom menu. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Edit custom. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Target page. */
    tap(OK_START_Pin); /* Edit the first target. */

    const profile_t *profile = profiles_get_profile();
    CHECK(profile->steps[0].target_c_x10 == 1200);
    for (unsigned i = 0; i < 280; ++i) /* 0.5 C per tap from 120 to 260 C. */
        tap(UP_Pin);
    CHECK(profile->steps[0].target_c_x10 == 2600);
    tap(UP_Pin);
    CHECK(profile->steps[0].target_c_x10 == 2600);
    tap(OK_START_Pin);
    profiles_select_saved();
    CHECK(profile->steps[0].target_c_x10 == 2600);
    idle_heat();
}

static void manual_feedback(void)
{
    boot_app();
    tap(UP_Pin);
    tap(OK_START_Pin); /* Manual hold menu. */
    tap(OK_START_Pin); /* Edit target. */
    tap(UP_Pin);
    host_flash_corrupt_program = 1;
    tap(OK_START_Pin);
    check_feedback(SETTINGS_SAVE_FAILED);
    tap(OK_START_Pin); /* Re-enters edit, with heat still idle. */
    idle_heat();
}

static void stop_clears_save_feedback(void)
{
    boot_app();
    tap(OK_START_Pin);
    host_flash_fail_erase = 1;
    tap(OK_START_Pin);
    tap(OK_START_Pin); /* A rapid START after NOT SAVED is ignored. */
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
    CHECK_BYTES(host_lcd[7], blank_row, sizeof blank_row);
}

static void units_hold_saves_on_confirm(void)
{
    boot_app();
    service_menu();
    for (unsigned i = 0; i < 3; ++i)
        tap(DOWN_Pin);
    tap(OK_START_Pin); /* Settings group. */
    for (unsigned i = 0; i < 3; ++i)
        tap(DOWN_Pin);
    tap(OK_START_Pin); /* Edit units. */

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

static void reset_through_buttons(void)
{
    service_menu();
    tap(UP_Pin); /* Wrap to Factory Reset. */
    tap(OK_START_Pin);
    tap(UP_Pin); /* Select Reset All. */
    unsigned resets = host_resets;
    button(OK_START_Pin, true);
    CHECK(host_resets == resets + 1);
    boot_app();
    button(OK_START_Pin, false);
}

static void factory_reset_feedback(void)
{
    boot_app();
    settings_data_t defaults = *settings_get();
    change_settings(1);
    CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
    settings_data_t old = *settings_get();

    host_flash_fail_erase = 1;
    reset_through_buttons();
    check_feedback(SETTINGS_SAVE_FAILED);
    tap(OK_START_Pin);
    idle_heat();
    settings_init();
    CHECK_BYTES(settings_get(), &old, sizeof old);

    host_flash_fail_erase = 0;
    reset_through_buttons();
    check_feedback(SETTINGS_SAVE_WRITTEN);
    tap(OK_START_Pin);
    idle_heat();
    settings_init();
    CHECK_BYTES(settings_get(), &defaults, sizeof defaults);

    unsigned erases = host_flash_erases;
    reset_through_buttons();
    check_feedback(SETTINGS_SAVE_UNCHANGED);
    tap(OK_START_Pin);
    idle_heat();
    CHECK(host_flash_erases == erases && host_eeprom_writes == 0);
}

int main(void)
{
    int failed = test_case("power cut at every save operation across both pages", power_loss);
    failed |= test_case("flash selects newest, validates metadata, handles wrap and avoids wear", newest_and_no_wear);
    failed |= test_case("direct flash safety and page guards", storage_guards);
    failed |= test_case("flash error and read-back paths relock and preserve the old record", failed_writes);
    failed |= test_case("each invalid loaded field falls back independently", range_checks);
    failed |= test_case("flash budget accounts for stalls without feeding the watchdog", flash_feed_budget);
    failed |= test_case("built-in selection feedback and guarded START", builtin_feedback);
    failed |= test_case("UNTESTED appears in every built-in preview and is absent from custom", builtin_preview_label);
    failed |= test_case("custom target editor saves 260 C and clamps higher edits", custom_target_limit);
    failed |= test_case("manual save feedback and safe next OK", manual_feedback);
    failed |= test_case("failed save guards START and stop screen clears feedback", stop_clears_save_feedback);
    failed |= test_case("holding UP in UNITS saves only on OK", units_hold_saves_on_confirm);
    failed |= test_case("factory reset boot feedback and safe next OK", factory_reset_feedback);
    return failed;
}
