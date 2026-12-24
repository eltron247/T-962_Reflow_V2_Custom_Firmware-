/* Run inside a checkout of 9295408: writes a settings image with that commit's own settings and storage code. */
#include <stdio.h>
#include <string.h>
#include "main.h"
#include "settings.h"
#include "supervisor.h"
#include "storage.h"

static const settings_data_t first = {
    .left_gain_x1000 = 1010, .left_offset_c_x10 = -31, .bake_minutes = 17, .right_gain_x1000 = 990,
    .right_offset_c_x10 = 12, .hold_target_c_x10 = 1230, .control_deadband_c_x10 = 40,
    .control_cool_margin_c_x10 = 90, .display_units_f = 1, .profile_fan_duty_percent = 55, .last_profile_id = 3,
    .graph_temp_scale_extra_percent = 15, .graph_time_scale_extra_percent = 20,
    .case_fan_cj_setpoint_c_x10 = 400, .calib_left_offset_c_x10 = -7, .calib_right_offset_c_x10 = 9};

int main(void)
{
    memset(host_flash, 0xff, sizeof host_flash);
    host_flash_reset_controller();
    host_tick = 0;
    if (supervisor_init(host_tick))
        fprintf(stderr, "supervisor init\n");
    settings_init();
    settings_restore(&first);
    if (settings_save() != SETTINGS_SAVE_WRITTEN)
        return 1;
    /* A second save, so that both slots hold a record and the newer one has to win. */
    settings_data_t second = first;
    second.left_gain_x1000 = 1191;
    second.left_offset_c_x10 = 112;
    second.right_gain_x1000 = 1187;
    second.right_offset_c_x10 = 26;
    second.hold_target_c_x10 = 1455;
    second.bake_minutes = 241;
    second.calib_left_offset_c_x10 = 18;
    second.calib_right_offset_c_x10 = -22;
    settings_restore(&second);
    if (settings_save() != SETTINGS_SAVE_WRITTEN || memcmp(settings_get(), &second, sizeof second) != 0)
        return 1;
    settings_init();
    if (memcmp(settings_get(), &second, sizeof second) != 0) {
        fprintf(stderr, "9295408 did not read back what it wrote\n");
        return 1;
    }
    printf("/* Written by tests/gen_settings_image.sh with the settings and storage code of commit 9295408: the whole\n"
           " * settings flash after two saves. The values are the second save's. Do not edit. */\n");
    printf("static const settings_data_t IMAGE_9295408_VALUES = {\n"
           "    .left_gain_x1000 = %ld, .left_offset_c_x10 = %d, .bake_minutes = %u, .right_gain_x1000 = %ld,\n"
           "    .right_offset_c_x10 = %d, .hold_target_c_x10 = %d, .control_deadband_c_x10 = %d,\n"
           "    .control_cool_margin_c_x10 = %d, .display_units_f = %u, .profile_fan_duty_percent = %u,\n"
           "    .last_profile_id = %u, .graph_temp_scale_extra_percent = %u,\n"
           "    .graph_time_scale_extra_percent = %u, .case_fan_cj_setpoint_c_x10 = %d,\n"
           "    .calib_left_offset_c_x10 = %d, .calib_right_offset_c_x10 = %d};\n",
           (long)second.left_gain_x1000, second.left_offset_c_x10, second.bake_minutes,
           (long)second.right_gain_x1000, second.right_offset_c_x10, second.hold_target_c_x10,
           second.control_deadband_c_x10, second.control_cool_margin_c_x10, second.display_units_f,
           second.profile_fan_duty_percent, second.last_profile_id, second.graph_temp_scale_extra_percent,
           second.graph_time_scale_extra_percent, second.case_fan_cj_setpoint_c_x10,
           second.calib_left_offset_c_x10, second.calib_right_offset_c_x10);
    size_t end = sizeof host_flash;
    while (end && host_flash[end - 1] == 0xff)
        --end;
    printf("static const uint8_t IMAGE_9295408[%zu] = {", end); /* The rest of the flash is erased. */
    for (size_t i = 0; i < end; ++i)
        printf("%s0x%02x,", i % 16 ? " " : "\n    ", host_flash[i]);
    printf("\n};\n");
    return 0;
}
