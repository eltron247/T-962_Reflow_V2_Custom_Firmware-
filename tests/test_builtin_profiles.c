/* The built-in table, its setpoint curves from a hot and a 25 C start, and the numbers a settings record holds for a
 * chosen profile. docs/PROFILES.md has the sources of the table; tests/builtin_ovens.c runs it on the simulated ovens.
 * Time is the simulated tick, or the curve's own time. */
#include "app.h"
#include "main.h"
#include "profiles.h"
#include "settings.h"
#include "supervisor.h"
#include "test.h"
#include "settings_9295408.h"
#include "settings_stage6.h"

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
    [PROFILE_BUILTIN_SN63PB37_RAMP] = {"SN63PB37 RAMP", 1830, 13, 3, {1000, 75, 2050, 105, 1700, 40}},
    [PROFILE_BUILTIN_SAC305] = {"SAC305", 2170, 2, 4, {1500, 100, 1700, 80, 2150, 45, 1800, 40}},
    [PROFILE_BUILTIN_LOWTEMP] = {"LOWTEMP SNBI", 1380, 3, 5, {900, 90, 1300, 90, 1380, 30, 1650, 30, 1380, 30}},
    [PROFILE_BUILTIN_SAC305_RAMP] = {"SAC305 RAMP", 2170, 14, 3, {1000, 75, 2150, 115, 1800, 40}},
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

/* ---- The curves ---- */

#define SAMPLE_MS 100U /* Of curve time. */

/* A profile started on a hot oven: the curve starts at the oven's temperature and its first step pulls it down. On a
 * leaded curve the first stretch above 183 C is then to end within 45 s of curve time: the longest computed one is
 * 42.3 s, SN63PB37 from 230 C, whose first step falls to 130 C in 90 s. */
static void hot_start(void)
{
    static const int16_t starts[] = {2300, 1900};
    bool good = true;
    profiles_init();
    for (unsigned id = 0; id < BUILTINS; ++id) {
        const profile_t *profile = profiles_get_by_id(id);
        const profile_step_t first = profiles_segment(profile, 0);
        for (unsigned s = 0; s < sizeof starts / sizeof starts[0]; ++s) {
            uint32_t above_cap_ms = 0, above_melt_until_ms = UINT32_MAX;
            int16_t before = starts[s];
            bool falls = first.target_c_x10 <= 1500;
            for (uint32_t ms = 0; ms <= profiles_get_total_duration_ms(profile); ms += SAMPLE_MS) {
                int16_t setpoint = profiles_get_curve_target_c_x10(profile, ms, starts[s]);
                if (ms > 0 && ms <= first.duration_ms)
                    falls &= setpoint <= before;
                if (ms == 1000)
                    falls &= setpoint < starts[s];
                before = setpoint;
                above_cap_ms += setpoint > 2150 ? SAMPLE_MS : 0;
                if (setpoint <= 1830 && above_melt_until_ms == UINT32_MAX)
                    above_melt_until_ms = ms;
            }
            bool leaded = NEW[id].melting_c_x10 == 1830;
            if (!falls || above_cap_ms >= 20000 || (leaded && above_melt_until_ms >= 45000)) {
                fprintf(stderr, "%s from %d C: %s, %.1f s above 215 C", profile->name, starts[s] / 10,
                        falls ? "falls first" : "does not fall first", above_cap_ms / 1000.0);
                if (leaded)
                    fprintf(stderr, ", above 183 C until %.1f s", above_melt_until_ms / 1000.0);
                fprintf(stderr, "\n");
                good = false;
            }
        }
    }
    CHECK(good);
}

/* From 25 C a straight ramp is 1.0 C/s to its peak, then 40 s down, whatever its steps. */
static void ramps_from_25_c(void)
{
    static const struct { profile_builtin_id_t id; struct { uint32_t ms; int16_t setpoint; } at[10]; } ramps[] = {
        {PROFILE_BUILTIN_SN63PB37_RAMP,
         {{0, 250}, {1000, 260}, {30000, 550}, {74900, 999}, {75000, 1000}, {75100, 1001}, {120000, 1450},
          {180000, 2050}, {200000, 1875}, {220000, 1700}}},
        {PROFILE_BUILTIN_SAC305_RAMP,
         {{0, 250}, {1000, 260}, {30000, 550}, {74900, 999}, {75000, 1000}, {75100, 1001}, {180000, 2050},
          {190000, 2150}, {210000, 1975}, {230000, 1800}}},
    };
    profiles_init();
    bool good = true;
    for (unsigned r = 0; r < sizeof ramps / sizeof ramps[0]; ++r) {
        const profile_t *profile = profiles_get_by_id(ramps[r].id);
        CHECK(profiles_get_total_duration_ms(profile) == ramps[r].at[9].ms);
        for (unsigned i = 0; i < 10; ++i) {
            int16_t setpoint = profiles_get_curve_target_c_x10(profile, ramps[r].at[i].ms, 250);
            if (setpoint != ramps[r].at[i].setpoint) {
                fprintf(stderr, "%s at %u ms: %d, expected %d\n", profile->name, (unsigned)ramps[r].at[i].ms,
                        setpoint, ramps[r].at[i].setpoint);
                good = false;
            }
        }
    }
    CHECK(good);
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

/* The records stage6's last head saved for each of its choices, beside a profile store it wrote with points of its
 * own in all eight slots. Saving again leaves the stored number alone. */
static void choices_of_stage6(void)
{
    static const char *const now[] = {
        "SN63PB37", "SN63PB37", "SAC305", "LOWTEMP SNBI", "SN63PB37",
        "CUSTOM 1", "CUSTOM 2", "CUSTOM 3", "CUSTOM 4", "CUSTOM 5", "CUSTOM 6", "CUSTOM 7", "CUSTOM 8",
    };
    CHECK(sizeof now / sizeof now[0] == sizeof CHOICE_STAGE6 / sizeof CHOICE_STAGE6[0]);
    for (unsigned a = 0; a < PROFILE_CUSTOM_SLOTS; ++a)
        for (unsigned b = a + 1U; b < PROFILE_CUSTOM_SLOTS; ++b)
            CHECK(memcmp(IMAGE_STAGE6_OWN_SLOTS[a].values, IMAGE_STAGE6_OWN_SLOTS[b].values,
                         sizeof IMAGE_STAGE6_OWN_SLOTS[a].values) != 0);
    bool good = true;
    for (unsigned old = 0; old < sizeof now / sizeof now[0]; ++old) {
        memset(host_flash, 0xff, sizeof host_flash);
        memcpy(host_flash + (STORAGE_STORE_ADDR - HOST_FLASH_BASE), IMAGE_STAGE6_OWN_STORE,
               sizeof IMAGE_STAGE6_OWN_STORE);
        memcpy(host_flash + (SETTINGS_SLOT_A_ADDR - HOST_FLASH_BASE), CHOICE_STAGE6[old], sizeof CHOICE_STAGE6[old]);
        for (unsigned restart = 0; restart < 2U; ++restart) {
            boot_oven();
            good &= gives("stage6 choice", old, settings_get_last_profile_id(), now[old]);
            const profile_t *loaded = profiles_get_profile();
            if (strcmp(loaded->name, now[old])) {
                fprintf(stderr, "stage6 choice %u starts %s\n", old, loaded->name);
                good = false;
            }
            if (old >= 5U) /* The custom slots, with their own points. */
                CHECK_BYTES(loaded, &IMAGE_STAGE6_OWN_SLOTS[old - 5U], sizeof *loaded);
            CHECK(settings_get()->last_profile_id == old);
            if (!restart) { /* A later save of something else. */
                settings_set_hold_target_c_x10(1300);
                CHECK(settings_save() == SETTINGS_SAVE_WRITTEN);
            } else {
                CHECK(settings_get()->hold_target_c_x10 == 1300);
            }
        }
    }
    CHECK(good);
}

/* Gives the firmware a serial line and runs it until the reply to it has ended. */
static const char *serial_line(const char *line)
{
    static char wire[16384];
    unsigned length = 0;
    wire[0] = '\0';
    for (; *line; ++line)
        host_usart_receive((uint8_t)*line, USART_SR_RXNE);
    for (unsigned pass = 0; !strstr(wire, "# ok\n") && !strstr(wire, "# error: "); ++pass) {
        CHECK(pass < 100000); /* Only stops a hung test. */
        host_tick += 10U;
        app_task(host_tick);
        int byte;
        while ((byte = host_usart_step()) >= 0) {
            CHECK(length + 1 < sizeof wire);
            wire[length++] = (char)byte;
            wire[length] = '\0';
        }
    }
    return wire;
}

/* An oven that had NC191AX50 chosen under 9295408. List number 4 is now SAC305 RAMP: choosing it over serial with a
 * flash write that fails leaves SN63PB37 in use, at once and after a restart. */
static void failed_select_of_list_4(void)
{
    enum { CHOICE_NC191AX50 = 4 };
    enum { NONE, ERASE, FIRST_PROGRAM, LATER_PROGRAM, FAULTS };
    CHECK(!strcmp(CHOICE_NAMES_9295408[CHOICE_NC191AX50], "NC191AX50"));
    for (unsigned fault = NONE; fault < FAULTS; ++fault) {
        memset(host_flash, 0xff, sizeof host_flash);
        memcpy(host_flash + (SETTINGS_SLOT_A_ADDR - HOST_FLASH_BASE), CHOICE_9295408[CHOICE_NC191AX50],
               sizeof CHOICE_9295408[CHOICE_NC191AX50]);
        boot_oven();
        CHECK(settings_get()->last_profile_id == 4);
        CHECK(!strcmp(profiles_get_profile()->name, "SN63PB37"));

        host_flash_fail_erase = fault == ERASE;
        if (fault == FIRST_PROGRAM || fault == LATER_PROGRAM)
            host_flash_fail_program = host_flash_programs + (fault == FIRST_PROGRAM ? 1U : 8U);
        unsigned erases = host_flash_erases;
        const char *reply = serial_line("select profile 4\n");
        host_flash_fail_erase = 0;
        host_flash_fail_program = 0;
        CHECK(host_flash_erases > erases); /* The write was tried. */

        /* Without a fault the same line does choose it: the failures below are the flash's. */
        const char *expected = fault == NONE ? "SAC305 RAMP" : "SN63PB37";
        /* The EEPROM dump the firmware starts with may still be sending lines between the two of a reply. */
        CHECK(strstr(reply, fault == NONE ? "Selected profile 4: SAC305 RAMP\n" : "# error: not saved\n"));
        CHECK(!strstr(reply, "Selected") == (fault != NONE));
        CHECK(!strcmp(profiles_get_profile()->name, expected));
        CHECK(!strcmp(profiles_get_by_id(settings_get_last_profile_id())->name, expected));
        CHECK(settings_get()->last_profile_id == (fault == NONE ? 14 : 4));
        boot_oven();
        CHECK(!strcmp(profiles_get_profile()->name, expected));
        CHECK(settings_get()->last_profile_id == (fault == NONE ? 14 : 4));
    }
}

int main(void)
{
    int failed = test_case("the built-in table, its melting points and stored numbers", table);
    failed |= test_case("a start on a hot oven falls first and is soon under 215 C and, leaded, 183 C", hot_start);
    failed |= test_case("from 25 C each straight ramp is one line to its peak", ramps_from_25_c);
    failed |= test_case("every stored number loads as its profile, the rest as SAC305", stored_numbers);
    failed |= test_case("every choice survives a save and a restart", save_and_restart);
    failed |= test_case("a choice saved by 9295408 keeps its solder family or its custom slot", choices_of_9295408);
    failed |= test_case("a choice saved by stage6 loads its profile and a later save keeps it", choices_of_stage6);
    failed |= test_case("a serial select that cannot be saved keeps a 9295408 choice", failed_select_of_list_4);
    return failed;
}
