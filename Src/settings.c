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

/* Element lag s, probe lag s, heat rate C/s, loss per s, convected share: see docs/CONTROL_STRATEGY.md. */
static const uint32_t g_heat_model_default[HEAT_CONSTANTS] = {25000000U, 10482000U, 2457700U, 1500U, 500000U};
static const uint32_t g_heat_model_min[HEAT_CONSTANTS] = {12000000U, 2200000U, 1500000U, 0U, 0U};
static const uint32_t g_heat_model_max[HEAT_CONSTANTS] = {45000000U, 40000000U, 5500000U, 15000U, 600000U};
static uint32_t g_heat_model[HEAT_CONSTANTS];
_Static_assert(sizeof g_heat_model + sizeof(uint32_t) == SETTINGS_FLASH_TAIL_SIZE,
               "settings record tail layout changed");
_Static_assert(sizeof(settings_data_t) == 32U, "settings data layout changed");
_Static_assert(sizeof(settings_data_t) + 3U * sizeof(uint32_t) == SETTINGS_FLASH_BODY_SIZE,
               "settings record layout changed");

void settings_set_defaults(void)
{
    memset(&g_settings, 0, sizeof(g_settings));
    memcpy(g_heat_model, g_heat_model_default, sizeof g_heat_model);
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
    g_settings.last_profile_id = profiles_stored_code(PROFILE_BUILTIN_SAC305);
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
    LOAD_FIELD(unified_offset_c_x10, -SETTINGS_UNIFIED_OFFSET_MAX_C_X10, SETTINGS_UNIFIED_OFFSET_MAX_C_X10);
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
    LOAD_FIELD(last_profile_id, 0, PROFILE_STORED_CODE_MAX);
    LOAD_FIELD(finish_beep, 1, SETTINGS_BEEP_OFF);
#undef LOAD_FIELD
}

const settings_data_t *settings_get(void)
{
    return &g_settings;
}

const uint32_t *settings_get_heat_model(void)
{
    return g_heat_model;
}

const uint32_t *settings_default_heat_model(void)
{
    return g_heat_model_default;
}

bool settings_heat_model_valid(const uint32_t millionths[HEAT_CONSTANTS])
{
    for (unsigned i = 0U; i < HEAT_CONSTANTS; ++i)
        if (millionths[i] < g_heat_model_min[i] || millionths[i] > g_heat_model_max[i])
            return false;
    return true;
}

bool settings_set_heat_model(const uint32_t millionths[HEAT_CONSTANTS])
{
    if (!settings_heat_model_valid(millionths))
        return false;
    memcpy(g_heat_model, millionths, sizeof g_heat_model);
    return true;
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

void settings_set_finish_beep(uint8_t beep)
{
    g_settings.finish_beep = beep <= SETTINGS_BEEP_OFF ? beep : SETTINGS_BEEP_DEFAULT;
}

void settings_set_unified_offset_c_x10(int16_t offset_c_x10)
{
    if (offset_c_x10 < -SETTINGS_UNIFIED_OFFSET_MAX_C_X10)
        offset_c_x10 = -SETTINGS_UNIFIED_OFFSET_MAX_C_X10;
    if (offset_c_x10 > SETTINGS_UNIFIED_OFFSET_MAX_C_X10)
        offset_c_x10 = SETTINGS_UNIFIED_OFFSET_MAX_C_X10;
    g_settings.unified_offset_c_x10 = offset_c_x10;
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

uint8_t settings_get_last_profile_id(void)
{
    return profiles_id_from_stored(g_settings.last_profile_id);
}

void settings_set_last_profile_id(uint8_t id)
{
    if (id >= (uint8_t)PROFILE_ID_COUNT)
    {
        id = (uint8_t)PROFILE_BUILTIN_SAC305;
    }

    g_settings.last_profile_id = profiles_stored_code(id);
}


void settings_init(void)
{
    settings_data_t data;
    uint32_t heat_model[HEAT_CONSTANTS];
    settings_set_defaults();
    if (storage_load_record(SETTINGS_SLOT_A_ADDR, SETTINGS_VERSION, &data, NULL))
        settings_load_checked(&data);
    /* A missing, damaged or out-of-range set leaves the defaults. */
    if (storage_load_extension(SETTINGS_SLOT_A_ADDR, SETTINGS_VERSION, heat_model, sizeof heat_model))
        (void)settings_set_heat_model(heat_model);
}

settings_save_result_t settings_save(void)
{
    /* The defaults are not written, so their record is the one firmware without the model wrote. */
    bool custom = memcmp(g_heat_model, g_heat_model_default, sizeof g_heat_model) != 0;
    return storage_save_record_with_extension(SETTINGS_SLOT_A_ADDR, SETTINGS_VERSION, &g_settings,
                                              custom ? g_heat_model : NULL,
                                              custom ? sizeof g_heat_model : 0U, NULL);
}
