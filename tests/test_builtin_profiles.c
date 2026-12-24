/* The built-in table and the numbers a settings record holds for a chosen profile. docs/PROFILES.md has the sources
 * of the table; tests/builtin_ovens.c runs it on the simulated ovens. Time is the simulated tick. */
#include "app.h"
#include "main.h"
#include "profiles.h"
#include "settings.h"
#include "supervisor.h"
#include "test.h"
#include "settings_9295408.h"

/* ---- The table ---- */

typedef struct
{
    const char *name;
    int16_t melting_c_x10;
    uint8_t stored_code, count;
    uint16_t values[10]; /* Target in 0.1 C and seconds, for each step. */
} curve_t;

static const curve_t NEW[] = {
    [PROFILE_BUILTIN_SN63PB37] = {"SN63PB37", 1830, 0, 4, {1300, 90, 1600, 80, 2050, 45, 1700, 40}},
    [PROFILE_BUILTIN_SN63PB37_RAMP] = {"SN63PB37 RAMP", 1830, 13, 2, {2050, 180, 1700, 40}},
    [PROFILE_BUILTIN_SAC305] = {"SAC305", 2170, 2, 4, {1500, 100, 1700, 80, 2150, 45, 1800, 40}},
    [PROFILE_BUILTIN_LOWTEMP] = {"LOWTEMP SNBI", 1380, 3, 5, {900, 90, 1300, 90, 1380, 30, 1650, 30, 1380, 30}},
    [PROFILE_BUILTIN_SAC305_RAMP] = {"SAC305 RAMP", 2170, 14, 2, {2150, 190, 1800, 40}},
};
#define BUILTINS (sizeof NEW / sizeof NEW[0])

static void table(void)
{
    CHECK(PROFILE_BUILTIN_COUNT == 5 && BUILTINS == 5);
    profiles_init();
    for (unsigned id = 0; id < BUILTINS; ++id) {
        const profile_t *profile = profiles_get_by_id(id);
        CHECK(!strcmp(profile->name, NEW[id].name));
        size_t length = strlen(profile->name);
        CHECK(length > 0 && length <= PROFILE_NAME_LENGTH);
        for (size_t i = 0; i < length; ++i)
            CHECK(profile->name[i] >= 0x20 && profile->name[i] <= 0x7e);
        CHECK(profile->kind == PROFILE_STEPS && profiles_segment_count(profile) == NEW[id].count);
        for (unsigned i = 0; i < NEW[id].count; ++i) {
            CHECK(profiles_segment(profile, i).target_c_x10 <= 2150);
            CHECK(profiles_segment(profile, i).target_c_x10 == NEW[id].values[2 * i]);
            CHECK(profiles_segment(profile, i).duration_ms == NEW[id].values[2 * i + 1] * 1000U);
        }
        profiles_select_builtin((profile_builtin_id_t)id);
        CHECK(profiles_get_profile() == profile);
        /* A peak of 0 would be guessed as 138 C: a built-in states its own. */
        CHECK(profiles_get_melting_c_x10(0) == NEW[id].melting_c_x10);
        CHECK(profiles_stored_code((uint8_t)id) == NEW[id].stored_code);
    }
    profiles_select_default();
    CHECK(!strcmp(profiles_get_profile()->name, "SAC305"));
}

/* ---- Stored numbers ---- */

/* Says which choice is wrong and goes on, so that one run lists them all. */
static bool gives(const char *from, unsigned number, unsigned id, const char *expected)
{
    const profile_t *found = profiles_get_by_id(id);
    if (found && !strcmp(found->name, expected))
        return true;
    fprintf(stderr, "%s %u gives %s, expected %s\n", from, number, found ? found->name : "no profile", expected);
    return false;
}

static void power_up(void)
{
    host_flash_reset_controller();
    CHECK(!supervisor_init(host_tick));
}

/* Every number the byte can hold, written to a record as it is and loaded. */
static void stored_numbers(void)
{
    static const char *const meaning[] = {
        "SN63PB37", "SN63PB37", "SAC305", "LOWTEMP SNBI", "SN63PB37",
        "CUSTOM 1", "CUSTOM 2", "CUSTOM 3", "CUSTOM 4", "CUSTOM 5", "CUSTOM 6", "CUSTOM 7", "CUSTOM 8",
        "SN63PB37 RAMP", "SAC305 RAMP",
    };
    CHECK(PROFILE_STORED_CODE_MAX + 1U == sizeof meaning / sizeof meaning[0]);
    profiles_init();
    bool good = true;
    for (unsigned code = 0; code <= UINT8_MAX; ++code) {
        power_up();
        settings_init();
        settings_data_t data = *settings_get();
        data.last_profile_id = (uint8_t)code;
        data.hold_target_c_x10 = (int16_t)(1000 + code); /* Shows that this record is the one loaded. */
        settings_restore(&data);
        CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
        settings_init();
        CHECK(settings_get()->hold_target_c_x10 == (int16_t)(1000 + code));
        const char *expected = code <= PROFILE_STORED_CODE_MAX ? meaning[code] : "SAC305";
        good &= gives("stored number", code, settings_get_last_profile_id(), expected);
    }
    CHECK(good);
}

/* What the setter writes, and what comes back after a restart. */
static void save_and_restart(void)
{
    static const uint8_t stored[PROFILE_ID_COUNT] = {0, 13, 2, 3, 14, 5, 6, 7, 8, 9, 10, 11, 12};
    power_up();
    settings_init();
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305 && settings_get()->last_profile_id == 2);
    for (unsigned id = 0; id < PROFILE_ID_COUNT; ++id) {
        power_up();
        settings_set_last_profile_id((uint8_t)id);
        CHECK(settings_save() != SETTINGS_SAVE_FAILED);
        settings_set_defaults();
        settings_init();
        CHECK(settings_get_last_profile_id() == id && settings_get()->last_profile_id == stored[id]);
    }
    settings_set_last_profile_id(PROFILE_ID_COUNT);
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305 && settings_get()->last_profile_id == 2);
    settings_set_last_profile_id(UINT8_MAX);
    CHECK(settings_get_last_profile_id() == PROFILE_BUILTIN_SAC305 && settings_get()->last_profile_id == 2);
}

static void boot_oven(void)
{
    host_adc[0] = host_adc[2] = 0U;
    host_adc[6] = 1992U;
    host_flash_reset_controller();
    app_init();
    CHECK(supervisor_stop()->cause == STOP_NONE);
}

/* The records firmware 9295408 saved for each of its choices: the same solder family, or the same custom. */
static void choices_of_9295408(void)
{
    static const struct { const char *was, *now; } choice[] = {
        {"SN63PB37", "SN63PB37"}, {"SN60PB40", "SN63PB37"}, {"SAC305", "SAC305"}, {"LOWTEMP", "LOWTEMP SNBI"},
        {"NC191AX50", "SN63PB37"}, {"CUSTOM 1", "CUSTOM 1"}, {"CUSTOM 2", "CUSTOM 2"},
        {"CUSTOM 3", "CUSTOM 3"}, {"CUSTOM 4", "CUSTOM 4"}, {"CUSTOM 5", "CUSTOM 5"},
        {"CUSTOM 6", "CUSTOM 6"}, {"CUSTOM 7", "CUSTOM 7"}, {"CUSTOM 8", "CUSTOM 8"},
    };
    bool good = true;
    for (unsigned old = 0; old < sizeof choice / sizeof choice[0]; ++old) {
        CHECK(!strcmp(CHOICE_NAMES_9295408[old], choice[old].was));
        memset(host_flash, 0xff, sizeof host_flash);
        memcpy(host_flash + (SETTINGS_SLOT_A_ADDR - HOST_FLASH_BASE), CHOICE_9295408[old],
               sizeof CHOICE_9295408[old]);
        boot_oven();
        CHECK(settings_get()->hold_target_c_x10 == IMAGE_9295408_VALUES.hold_target_c_x10);
        good &= gives("9295408 choice", old, settings_get_last_profile_id(), choice[old].now);
        if (strcmp(profiles_get_profile()->name, choice[old].now)) {
            fprintf(stderr, "9295408 choice %u starts %s\n", old, profiles_get_profile()->name);
            good = false;
        }
        /* A later save of something else keeps the choice. */
        settings_set_hold_target_c_x10(1300);
        CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
        boot_oven();
        CHECK(settings_get()->hold_target_c_x10 == 1300);
        good &= !strcmp(profiles_get_profile()->name, choice[old].now);
    }
    CHECK(good);
}

int main(void)
{
    int failed = test_case("the built-in table, its melting points and stored numbers", table);
    failed |= test_case("every stored number loads as its profile, the rest as SAC305", stored_numbers);
    failed |= test_case("every choice survives a save and a restart", save_and_restart);
    failed |= test_case("a choice saved by 9295408 keeps its solder family or its custom slot", choices_of_9295408);
    return failed;
}
