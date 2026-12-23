#include "settings.h"
#include "profiles.h"
#include "storage.h"
#include <stdbool.h>
#include <stddef.h>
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
#define SETTINGS_VALID_MARK 0xA55AU

typedef struct
{
    uint32_t version;
    uint32_t sequence;
    settings_data_t data;
    uint32_t crc;
    uint16_t valid;
} settings_block_t;

#define SETTINGS_BODY_SIZE offsetof(settings_block_t, valid)
#define SETTINGS_RECORD_SIZE (SETTINGS_BODY_SIZE + sizeof(uint16_t))

_Static_assert(sizeof(settings_data_t) == 32U, "settings data layout changed");
_Static_assert(SETTINGS_BODY_SIZE == SETTINGS_FLASH_BODY_SIZE, "settings record layout changed");

static uint32_t settings_crc(const settings_block_t *block)
{
    const uint8_t *bytes = (const uint8_t *)block;
    uint32_t crc = UINT32_MAX;

    for (size_t i = 0; i < offsetof(settings_block_t, crc); ++i)
    {
        crc ^= bytes[i];
        for (unsigned j = 0; j < 8U; ++j)
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320U : 0U);
    }
    return ~crc;
}

static bool settings_block_is_valid(const settings_block_t *block)
{
    return block->valid == SETTINGS_VALID_MARK && block->version == SETTINGS_VERSION &&
           block->crc == settings_crc(block);
}

static uint32_t settings_read_newest(settings_block_t *newest)
{
    settings_block_t a, b;
    storage_read_settings_page(SETTINGS_SLOT_A_ADDR, &a, SETTINGS_RECORD_SIZE);
    storage_read_settings_page(SETTINGS_SLOT_B_ADDR, &b, SETTINGS_RECORD_SIZE);
    bool valid_a = settings_block_is_valid(&a);
    bool valid_b = settings_block_is_valid(&b);

    /* Serial number comparison also handles wrap from UINT32_MAX to zero. */
    if (valid_b && (!valid_a || b.sequence - a.sequence < 0x80000000U))
    {
        memcpy(newest, &b, SETTINGS_RECORD_SIZE);
        return SETTINGS_SLOT_B_ADDR;
    }
    if (valid_a)
    {
        memcpy(newest, &a, SETTINGS_RECORD_SIZE);
        return SETTINGS_SLOT_A_ADDR;
    }
    return 0U;
}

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
    settings_block_t newest;
    settings_set_defaults();
    if (settings_read_newest(&newest) != 0U)
        settings_load_checked(&newest.data);
}

settings_save_result_t settings_save(void)
{
    settings_block_t newest;
    uint32_t active = settings_read_newest(&newest);
    if (active != 0U && memcmp(&g_settings, &newest.data, sizeof(g_settings)) == 0)
        return SETTINGS_SAVE_UNCHANGED;

    settings_block_t next = {
        .version = SETTINGS_VERSION,
        .sequence = active != 0U ? newest.sequence + 1U : 1U,
        .data = g_settings
    };
    next.crc = settings_crc(&next);
    uint32_t target = active == SETTINGS_SLOT_A_ADDR ? SETTINGS_SLOT_B_ADDR : SETTINGS_SLOT_A_ADDR;
    return storage_write_settings_page(target, &next, SETTINGS_BODY_SIZE, SETTINGS_VALID_MARK) == 0
           ? SETTINGS_SAVE_WRITTEN : SETTINGS_SAVE_FAILED;
}
