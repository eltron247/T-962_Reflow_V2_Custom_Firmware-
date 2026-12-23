#include "settings.h"
#include "profiles.h"
#include "storage.h"
#include <string.h>

#define SETTINGS_DEFAULT_HOLD_TARGET_C_X10       750
#define SETTINGS_DEFAULT_DEADBAND_C_X10           50
#define SETTINGS_DEFAULT_COOL_MARGIN_C_X10       100
#define SETTINGS_DEFAULT_PROFILE_FAN_DUTY_PCT     33U
#define SETTINGS_DEFAULT_CASE_FAN_CJ_C_X10        378  /* 100F */
#define SETTINGS_MIN_CASE_FAN_CJ_C_X10            200  /* 68F */
#define SETTINGS_MAX_CASE_FAN_CJ_C_X10            700  /* 158F */
#define SETTINGS_DEFAULT_GRAPH_TEMP_SCALE_EXTRA_PCT 10U
#define SETTINGS_MIN_GRAPH_SCALE_EXTRA_PCT          0U
#define SETTINGS_MAX_GRAPH_SCALE_EXTRA_PCT        100U
#define SETTINGS_DEFAULT_GRAPH_TIME_SCALE_EXTRA_PCT 10U

static settings_data_t g_settings;
_Static_assert(sizeof(settings_data_t) == 32U, "settings data layout changed");
_Static_assert(sizeof(settings_data_t) + 3U * sizeof(uint32_t) == SETTINGS_FLASH_BODY_SIZE,
               "settings record layout changed");

void settings_set_defaults(void)
{
    memset(&g_settings, 0, sizeof(g_settings));
    g_settings.left_gain_x1000 = 1000;
    g_settings.left_offset_c_x10 = 0;
    g_settings.right_gain_x1000 = 1000;
    g_settings.right_offset_c_x10 = 0;
    g_settings.hold_target_c_x10 = SETTINGS_DEFAULT_HOLD_TARGET_C_X10;
    g_settings.control_deadband_c_x10 = SETTINGS_DEFAULT_DEADBAND_C_X10;
    g_settings.control_cool_margin_c_x10 = SETTINGS_DEFAULT_COOL_MARGIN_C_X10;
    g_settings.display_units_f = 0U;
    g_settings.profile_fan_duty_percent = SETTINGS_DEFAULT_PROFILE_FAN_DUTY_PCT;
    g_settings.case_fan_cj_setpoint_c_x10 = SETTINGS_DEFAULT_CASE_FAN_CJ_C_X10;
    g_settings.graph_temp_scale_extra_percent = SETTINGS_DEFAULT_GRAPH_TEMP_SCALE_EXTRA_PCT;
    g_settings.graph_time_scale_extra_percent = SETTINGS_DEFAULT_GRAPH_TIME_SCALE_EXTRA_PCT;
    g_settings.last_builtin_profile_plus1 = (uint8_t)PROFILE_BUILTIN_SAC305 + 1U;
}


static void settings_load_checked(const settings_data_t *data)
{
    /* g_settings already contains the defaults for any fields we reject. */
#define LOAD_FIELD(field, min, max) \
    do { \
        int32_t value = data->field; \
        if (value >= (min) && value <= (max)) \
            g_settings.field = data->field; \
    } while (0)
    LOAD_FIELD(left_gain_x1000, 800, 1200);
    LOAD_FIELD(right_gain_x1000, 800, 1200);
    LOAD_FIELD(left_offset_c_x10, -200, 200);
    LOAD_FIELD(right_offset_c_x10, -200, 200);
    LOAD_FIELD(calib_left_offset_c_x10, -200, 200);
    LOAD_FIELD(calib_right_offset_c_x10, -200, 200);
    LOAD_FIELD(hold_target_c_x10, 300, 2600);
    LOAD_FIELD(bake_minutes, 0, SETTINGS_BAKE_MAX_MINUTES);
    LOAD_FIELD(control_deadband_c_x10, 5, 300);
    LOAD_FIELD(control_cool_margin_c_x10, 10, 500);
    LOAD_FIELD(display_units_f, 0, 1);
    LOAD_FIELD(profile_fan_duty_percent, 0, 100);
    LOAD_FIELD(case_fan_cj_setpoint_c_x10, SETTINGS_MIN_CASE_FAN_CJ_C_X10, SETTINGS_MAX_CASE_FAN_CJ_C_X10);
    LOAD_FIELD(graph_temp_scale_extra_percent, 0, SETTINGS_MAX_GRAPH_SCALE_EXTRA_PCT);
    LOAD_FIELD(graph_time_scale_extra_percent, 0, SETTINGS_MAX_GRAPH_SCALE_EXTRA_PCT);
    LOAD_FIELD(last_builtin_profile_plus1, 1, PROFILE_BUILTIN_COUNT);
#undef LOAD_FIELD
}

const settings_data_t *settings_get(void)
{
    return &g_settings;
}

void settings_restore(const settings_data_t *snapshot)
{
    g_settings = *snapshot;
}

void settings_set_display_units_f(uint8_t display_units_f)
{
    g_settings.display_units_f = (display_units_f != 0U) ? 1U : 0U;
}

void settings_set_left_calibration(int32_t gain_x1000, int16_t offset_c_x10)
{
    g_settings.left_gain_x1000 = gain_x1000;
    g_settings.left_offset_c_x10 = offset_c_x10;
}

void settings_set_right_calibration(int32_t gain_x1000, int16_t offset_c_x10)
{
    g_settings.right_gain_x1000 = gain_x1000;
    g_settings.right_offset_c_x10 = offset_c_x10;
}

void settings_set_hold_target_c_x10(int16_t target_c_x10)
{
    g_settings.hold_target_c_x10 = target_c_x10;
}

void settings_set_bake_minutes(int16_t minutes)
{
    if (minutes < 0)
        minutes = 0;
    if (minutes > SETTINGS_BAKE_MAX_MINUTES)
        minutes = SETTINGS_BAKE_MAX_MINUTES;
    g_settings.bake_minutes = (uint16_t)minutes;
}

void settings_set_control_deadband_c_x10(int16_t deadband_c_x10)
{
    g_settings.control_deadband_c_x10 = deadband_c_x10;
}

void settings_set_control_cool_margin_c_x10(int16_t cool_margin_c_x10)
{
    g_settings.control_cool_margin_c_x10 = cool_margin_c_x10;
}

void settings_set_profile_fan_duty_percent(uint8_t duty_percent)
{
    if (duty_percent > 100U)
    {
        duty_percent = 100U;
    }
    g_settings.profile_fan_duty_percent = duty_percent;
}

void settings_set_case_fan_cj_setpoint_c_x10(int16_t setpoint_c_x10)
{
    if (setpoint_c_x10 < SETTINGS_MIN_CASE_FAN_CJ_C_X10)
    {
        setpoint_c_x10 = SETTINGS_MIN_CASE_FAN_CJ_C_X10;
    }
    if (setpoint_c_x10 > SETTINGS_MAX_CASE_FAN_CJ_C_X10)
    {
        setpoint_c_x10 = SETTINGS_MAX_CASE_FAN_CJ_C_X10;
    }

    g_settings.case_fan_cj_setpoint_c_x10 = setpoint_c_x10;
}


void settings_set_graph_temp_scale_extra_percent(uint8_t extra_percent)
{
    if (extra_percent < SETTINGS_MIN_GRAPH_SCALE_EXTRA_PCT)
    {
        extra_percent = SETTINGS_MIN_GRAPH_SCALE_EXTRA_PCT;
    }
    if (extra_percent > SETTINGS_MAX_GRAPH_SCALE_EXTRA_PCT)
    {
        extra_percent = SETTINGS_MAX_GRAPH_SCALE_EXTRA_PCT;
    }

    g_settings.graph_temp_scale_extra_percent = extra_percent;
}

void settings_set_graph_time_scale_extra_percent(uint8_t extra_percent)
{
    if (extra_percent < SETTINGS_MIN_GRAPH_SCALE_EXTRA_PCT)
    {
        extra_percent = SETTINGS_MIN_GRAPH_SCALE_EXTRA_PCT;
    }
    if (extra_percent > SETTINGS_MAX_GRAPH_SCALE_EXTRA_PCT)
    {
        extra_percent = SETTINGS_MAX_GRAPH_SCALE_EXTRA_PCT;
    }

    g_settings.graph_time_scale_extra_percent = extra_percent;
}

uint8_t settings_get_graph_temp_scale_extra_percent(void)
{
    return g_settings.graph_temp_scale_extra_percent;
}

uint8_t settings_get_graph_time_scale_extra_percent(void)
{
    return g_settings.graph_time_scale_extra_percent;
}

uint8_t settings_get_last_builtin_profile_id(void)
{
    return (uint8_t)(g_settings.last_builtin_profile_plus1 - 1U);
}

void settings_set_last_builtin_profile_id(uint8_t builtin_id)
{
    if (builtin_id >= (uint8_t)PROFILE_BUILTIN_COUNT)
    {
        builtin_id = (uint8_t)PROFILE_BUILTIN_SAC305;
    }

    g_settings.last_builtin_profile_plus1 = (uint8_t)(builtin_id + 1U);
}


void settings_init(void)
{
    settings_data_t data;
    settings_set_defaults();
    if (storage_load_record(SETTINGS_SLOT_A_ADDR, SETTINGS_VERSION, &data, NULL))
        settings_load_checked(&data);
}

settings_save_result_t settings_save(void)
{
    return storage_save_record(SETTINGS_SLOT_A_ADDR, SETTINGS_VERSION, &g_settings, NULL);
}
