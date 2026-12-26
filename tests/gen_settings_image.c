/* Run inside a checkout of an older commit by gen_settings_image.sh: writes the whole 4 KB store with that commit's
 * own settings, profile and storage code, and prints it with the values that commit reads back from it.
 * Usage: gen NAME COMMIT. HAS_MODEL is defined for a commit that stores the heater model, HAS_BEEP for one whose
 * spare byte is finish_beep, and HAS_UNIFIED for one with the unified offset in calib_left_offset_c_x10's place. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "main.h"
#include "profiles.h"
#include "settings.h"
#include "supervisor.h"
#include "storage.h"

#ifndef HAS_UNIFIED
#define unified_offset_c_x10 calib_left_offset_c_x10
#endif

static const settings_data_t first = {
    .left_gain_x1000 = 1010, .left_offset_c_x10 = -31, .bake_minutes = 17, .right_gain_x1000 = 990,
    .right_offset_c_x10 = 12, .hold_target_c_x10 = 1230, .control_deadband_c_x10 = 40,
    .control_cool_margin_c_x10 = 90, .display_units_f = 1, .profile_fan_duty_percent = 55, .last_profile_id = 3,
    .graph_temp_scale_extra_percent = 15, .graph_time_scale_extra_percent = 20,
    .case_fan_cj_setpoint_c_x10 = 400, .unified_offset_c_x10 = -7, .calib_right_offset_c_x10 = 9};

#ifdef HAS_MODEL
static const uint32_t models[2][HEAT_CONSTANTS] = {
    {20000000U, 12000000U, 3000000U, 900U, 100000U},
    {31000000U, 6500000U, 2100000U, 3200U, 250000U},
};
#endif

static const profile_t custom_steps = {
    .name = "LEAD FREE BOARD 18", .kind = PROFILE_STEPS, .count = 3,
    .values = {1500, 90, 1800, 120, 2450, 40}};
static const profile_t custom_curve = {
    .name = "my curve", .kind = PROFILE_CURVE, .count = 6, .values = {60, 120, 160, 205, 230, 180}};

static void save_settings(const settings_data_t *data, unsigned generation)
{
    settings_restore(data);
#ifdef HAS_MODEL
    if (!settings_set_heat_model(models[generation]))
        fprintf(stderr, "model %u refused\n", generation);
#else
    (void)generation;
#endif
    if (settings_save() != SETTINGS_SAVE_WRITTEN) {
        fprintf(stderr, "settings save %u failed\n", generation);
        exit(1);
    }
}

static void print_slots(const char *prefix, const char *name, const char *suffix)
{
    printf("static const profile_t %s_%s_%s[%u] = {\n", prefix, name, suffix, (unsigned)PROFILE_CUSTOM_SLOTS);
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        const profile_t *slot = profiles_get_by_id(PROFILE_BUILTIN_COUNT + i);
        printf("    {.name = \"%s\", .kind = %u, .count = %u,\n     .values = {", slot->name, slot->kind,
               slot->count);
        unsigned used = slot->count * (slot->kind == PROFILE_STEPS ? 2U : 1U);
        for (unsigned j = 0; j < used; ++j)
            printf("%s%u", j ? ", " : "", slot->values[j]);
        printf("}},\n");
    }
    printf("};\n");
}

/* The store up to its last written byte; the rest is erased. Returns that length. */
static size_t print_store(const char *prefix, const char *name, const char *suffix)
{
    size_t end = sizeof host_flash;
    while (end && host_flash[end - 1] == 0xff)
        --end;
    printf("static const uint8_t %s_%s%s[%zu] = {", prefix, name, suffix, end);
    for (size_t i = 0; i < end; ++i)
        printf("%s0x%02x,", i % 16 ? " " : "\n    ", host_flash[i]);
    printf("\n};\n");
    return end;
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    const char *name = argv[1], *commit = argv[2];

    memset(host_flash, 0xff, sizeof host_flash);
    host_flash_reset_controller();
    host_tick = 0;
    if (supervisor_init(host_tick))
        fprintf(stderr, "supervisor init\n");

    /* Two saves of each, so that both slots hold a record and the newer one has to win. */
    settings_init();
    save_settings(&first, 0);
    settings_data_t second = first;
    second.left_gain_x1000 = 1191;
    second.left_offset_c_x10 = 112;
    second.right_gain_x1000 = 1187;
    second.right_offset_c_x10 = 26;
    second.hold_target_c_x10 = 1455;
    second.bake_minutes = 241;
    /* No firmware wrote this field before the unified offset, so 2b67a7b, which the oven runs, holds 0 there. The
     * older images keep a value, to show that the loader takes what is there. */
    second.unified_offset_c_x10 = strcmp(name, "2B67A7B") ? 18 : 0;
    second.calib_right_offset_c_x10 = -22;
    save_settings(&second, 1);

    profiles_init();
    if (profiles_replace_slot(0, &custom_steps) != STORAGE_SAVE_WRITTEN ||
        profiles_replace_slot(PROFILE_CUSTOM_SLOTS - 1U, &custom_curve) != STORAGE_SAVE_WRITTEN) {
        fprintf(stderr, "profile save failed\n");
        return 1;
    }

    settings_init();
    profiles_init();
    if (memcmp(settings_get(), &second, sizeof second) != 0 ||
        memcmp(profiles_get_by_id(PROFILE_BUILTIN_COUNT), &custom_steps, sizeof custom_steps) != 0 ||
        memcmp(profiles_get_by_id(PROFILE_ID_COUNT - 1U), &custom_curve, sizeof custom_curve) != 0
#ifdef HAS_MODEL
        || memcmp(settings_get_heat_model(), models[1], sizeof models[1]) != 0
#endif
        ) {
        fprintf(stderr, "%s did not read back what it wrote\n", commit);
        return 1;
    }

    printf("/* Written by tests/gen_settings_image.sh with the settings, profile and storage code of commit\n"
           " * %s: the whole 4 KB store after two saves of each record. The values are what that\n"
           " * commit read back. Do not edit. */\n", commit);
    printf("static const settings_data_t IMAGE_%s_VALUES = {\n"
           "    .left_gain_x1000 = %ld, .left_offset_c_x10 = %d, .bake_minutes = %u, .right_gain_x1000 = %ld,\n"
           "    .right_offset_c_x10 = %d, .hold_target_c_x10 = %d, .control_deadband_c_x10 = %d,\n"
           "    .control_cool_margin_c_x10 = %d, .display_units_f = %u, .profile_fan_duty_percent = %u,\n"
           "    .last_profile_id = %u, .graph_temp_scale_extra_percent = %u,\n"
           "    .graph_time_scale_extra_percent = %u, .case_fan_cj_setpoint_c_x10 = %d,\n"
           "    .unified_offset_c_x10 = %d, .calib_right_offset_c_x10 = %d};\n",
           name, (long)second.left_gain_x1000, second.left_offset_c_x10, second.bake_minutes,
           (long)second.right_gain_x1000, second.right_offset_c_x10, second.hold_target_c_x10,
           second.control_deadband_c_x10, second.control_cool_margin_c_x10, second.display_units_f,
           second.profile_fan_duty_percent, second.last_profile_id, second.graph_temp_scale_extra_percent,
           second.graph_time_scale_extra_percent, second.case_fan_cj_setpoint_c_x10,
           second.unified_offset_c_x10, second.calib_right_offset_c_x10);
#ifdef HAS_MODEL
    printf("static const uint32_t IMAGE_%s_MODEL[%u] = {", name, (unsigned)HEAT_CONSTANTS);
    for (unsigned i = 0; i < HEAT_CONSTANTS; ++i)
        printf("%s%luU", i ? ", " : "", (unsigned long)settings_get_heat_model()[i]);
    printf("};\n");
#endif
    print_slots("IMAGE", name, "SLOTS");
    size_t end = print_store("IMAGE", name, "");

    /* One record for each profile choice the firmware had, saved by its own setter. */
    printf("/* For each choice 0 to %u: what this firmware called it, and the record it saved for it. */\n",
           PROFILE_ID_COUNT - 1U);
    printf("static const char *const CHOICE_NAMES_%s[%u] = {", name, PROFILE_ID_COUNT);
    memset(host_flash, 0xff, sizeof host_flash);
    profiles_init();
    for (unsigned id = 0; id < PROFILE_ID_COUNT; ++id)
        printf("%s\"%s\",", id % 5 ? " " : "\n    ", profiles_get_by_id(id)->name);
    printf("\n};\n");
    size_t length = 0;
    for (unsigned id = 0; id < PROFILE_ID_COUNT; ++id) {
        memset(host_flash, 0xff, sizeof host_flash);
        host_flash_reset_controller();
        (void)supervisor_init(host_tick); /* A new boot: the flash time between watchdog feeds is bounded. */
        settings_init();
        settings_restore(&second);
        settings_set_last_profile_id((uint8_t)id);
        if (settings_save() != SETTINGS_SAVE_WRITTEN)
            return 1;
        end = sizeof host_flash;
        while (end && host_flash[end - 1] == 0xff)
            --end;
        if (!id) {
            length = end;
            printf("static const uint8_t CHOICE_%s[%u][%zu] = {\n", name, PROFILE_ID_COUNT, length);
        }
        if (end != length)
            return 1;
        printf("    {");
        for (size_t i = 0; i < end; ++i)
            printf("%s0x%02x,", i && i % 16 == 0 ? "\n     " : i ? " " : "", host_flash[i]);
        printf("},\n");
    }
    printf("};\n");

    /* The same settings saved with 255 in the spare byte, which this firmware never read. The record above holds 0
     * there. */
    memset(host_flash, 0xff, sizeof host_flash);
    host_flash_reset_controller();
    (void)supervisor_init(host_tick);
    settings_init();
    settings_data_t spare = second;
#ifdef HAS_BEEP
    spare.finish_beep = 0xff;
#else
    spare.reserved[0] = 0xff;
#endif
    save_settings(&spare, 1);
    print_store("IMAGE", name, "_SPARE_255");

    if (strcmp(name, "STAGE6"))
        return 0;

    /* A store with points of its own in all eight slots, to load stage6's choices beside. */
    memset(host_flash, 0xff, sizeof host_flash);
    profiles_init();
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i) {
        profile_t own = {.kind = PROFILE_STEPS, .count = 2,
                         .values = {1000 + 50 * i, 60 + 5 * i, 1800 + 50 * i, 30 + 5 * i}};
        snprintf(own.name, sizeof own.name, "CUSTOM %u", i + 1U);
        host_flash_reset_controller();
        (void)supervisor_init(host_tick);
        if (profiles_replace_slot((uint8_t)i, &own) != STORAGE_SAVE_WRITTEN)
            return 1;
    }
    profiles_init();
    print_slots("IMAGE", name, "OWN_SLOTS");
    print_store("IMAGE", name, "_OWN_STORE");
    return 0;
}
