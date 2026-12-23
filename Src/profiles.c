#include "profiles.h"
#include <string.h>

#define PROFILE_DEFAULT_STEP_COUNT 4U
#define PROFILE_MIN_STEP_COUNT     1U
#define PROFILE_MAX_STEP_COUNT_UI  PROFILE_MAX_STEPS
#define PROFILE_TARGET_MIN_C_X10   300
#define PROFILE_TARGET_MAX_C_X10   2600
#define PROFILE_DURATION_MIN_S     5
#define PROFILE_LOOKAHEAD_MS 10000U
#define PROFILE_MAX_WAIT_TEMP_C_X10 1500
#define PROFILE_WAIT_PEAK_MARGIN_C_X10 600
#define PROFILE_WAIT_LAG_C_X10 150
#define PROFILE_STOP_LAG_C_X10 400
#define PROFILE_FLASH_VERSION 1U

/* The custom name is fixed. Store whole seconds, as edited on the LCD. */
typedef struct
{
    uint16_t step_count;
    int16_t targets_c_x10[PROFILE_MAX_STEPS];
    uint16_t durations_s[PROFILE_MAX_STEPS];
} profile_data_t;

_Static_assert(sizeof(profile_data_t) == (1U + 2U * PROFILE_MAX_STEPS) * sizeof(uint16_t),
               "profile data must have no padding");
_Static_assert(sizeof(profile_data_t) + 3U * sizeof(uint32_t) == PROFILE_FLASH_BODY_SIZE,
               "profile record layout changed");

static const profile_t g_default_profile =
{
    .name = "SAC305",
    .steps =
    {
        { 1200, 90000U },
        { 1500, 90000U },
        { 2150, 45000U },
        { 1800, 60000U },
        {    0,     0U }
    },
    .step_count = PROFILE_DEFAULT_STEP_COUNT
};

static const profile_t g_sn63pb37_profile =
{
    .name = "SN63PB37",
    .steps =
    {
        { 1100, 90000U },
        { 1400, 90000U },
        { 2050, 35000U },
        { 1700, 50000U },
        {    0,     0U }
    },
    .step_count = PROFILE_DEFAULT_STEP_COUNT
};

static const profile_t g_sn60pb40_profile =
{
    .name = "SN60PB40",
    .steps =
    {
        { 1100, 90000U },
        { 1450, 90000U },
        { 2100, 40000U },
        { 1700, 50000U },
        {    0,     0U }
    },
    .step_count = PROFILE_DEFAULT_STEP_COUNT
};

static const profile_t g_lowtemp_profile =
{
    .name = "LOWTEMP",
    .steps =
    {
        { 1000, 90000U },
        { 1300, 90000U },
        { 1800, 50000U },
        { 1500, 50000U },
        {    0,     0U }
    },
    .step_count = PROFILE_DEFAULT_STEP_COUNT
};


static const profile_t g_nc191ax50_profile =
{
    .name = "NC191AX50",
    .steps =
    {
        /* Chip Quik NC191AX50 recommended Sn63/Pb37 curve points:
         * 25C @ 0s, 100C @ 30s, 150C @ 120s, 183C @ 150s,
         * 235C @ 210s, then 183C @ 240s. With the current 5-step
         * profile engine, the first ramp starts at the measured oven temperature.
         * Durations are the datasheet time deltas between plotted target points.
         * The firmware peak setpoint is capped at 215 C.
         */
        { 1000, 30000U },
        { 1500, 90000U },
        { 1830, 30000U },
        { 2150, 60000U },
        { 1830, 30000U }
    },
    .step_count = PROFILE_MAX_STEPS
};

static profile_t g_profile;
static profile_t g_saved_profile;
static bool g_builtin_selected;
static profile_status_t g_status;
static uint32_t g_profile_start_ms;
static uint32_t g_total_ms, g_peak_ms, g_last_clock_ms, g_wait_ms, g_paused_ms;
static int16_t g_peak_c_x10, g_wait_limit_c_x10;
static uint32_t g_pause_start_ms;
static uint8_t g_waiting, g_peak_checked;
static uint8_t g_edit_step;

static void profiles_copy_defaults(profile_t *dst)
{
    memcpy(dst, &g_default_profile, sizeof(*dst));
}

static const profile_t *profiles_get_builtin_profile(profile_builtin_id_t builtin_id)
{
    switch (builtin_id)
    {
        case PROFILE_BUILTIN_SN63PB37:
            return &g_sn63pb37_profile;

        case PROFILE_BUILTIN_SN60PB40:
            return &g_sn60pb40_profile;

        case PROFILE_BUILTIN_LOWTEMP:
            return &g_lowtemp_profile;

        case PROFILE_BUILTIN_NC191AX50:
            return &g_nc191ax50_profile;

        case PROFILE_BUILTIN_SAC305:
        default:
            return &g_default_profile;
    }
}

const char *profiles_get_builtin_name(profile_builtin_id_t builtin_id)
{
    return profiles_get_builtin_profile(builtin_id)->name;
}

static void profiles_select_working_profile(const profile_t *src)
{
    g_builtin_selected = false;
    memcpy(&g_profile, src, sizeof(g_profile));

    if ((g_profile.step_count < PROFILE_MIN_STEP_COUNT) ||
        (g_profile.step_count > PROFILE_MAX_STEP_COUNT_UI))
    {
        profiles_copy_defaults(&g_profile);
    }

    if (g_edit_step >= g_profile.step_count)
    {
        g_edit_step = (uint8_t)(g_profile.step_count - 1U);
    }

    g_status.step_count = g_profile.step_count;
}

static int16_t clamp_i16(int16_t value, int16_t min_v, int16_t max_v)
{
    if (value < min_v) return min_v;
    if (value > max_v) return max_v;
    return value;
}

static bool profile_data_valid(const void *bytes)
{
    profile_data_t data;
    memcpy(&data, bytes, sizeof(data));
    if (data.step_count < PROFILE_MIN_STEP_COUNT || data.step_count > PROFILE_MAX_STEP_COUNT_UI)
        return false;

    for (uint8_t i = 0U; i < PROFILE_MAX_STEPS; ++i)
    {
        int16_t target = data.targets_c_x10[i];
        uint16_t duration = data.durations_s[i];
        if (i < data.step_count)
        {
            if (target < PROFILE_TARGET_MIN_C_X10 || target > PROFILE_TARGET_MAX_C_X10 ||
                duration < PROFILE_DURATION_MIN_S || duration > PROFILE_MAX_STEP_SECONDS)
                return false;
        }
        else if (target != 0 || duration != 0U)
        {
            return false;
        }
    }
    return true;
}

void profiles_init(void)
{
    profile_data_t data;
    memset(&g_status, 0, sizeof(g_status));
    profiles_copy_defaults(&g_saved_profile);
    if (storage_load_record(PROFILE_SLOT_A_ADDR, PROFILE_FLASH_VERSION, &data, profile_data_valid))
    {
        g_saved_profile.step_count = (uint8_t)data.step_count;
        for (uint8_t i = 0U; i < PROFILE_MAX_STEPS; ++i)
        {
            g_saved_profile.steps[i].target_c_x10 = data.targets_c_x10[i];
            g_saved_profile.steps[i].duration_ms = (uint32_t)data.durations_s[i] * 1000U;
        }
    }
    g_edit_step = 0U;
    profiles_select_working_profile(&g_saved_profile);
}

typedef struct
{
    int16_t target_c_x10;
    uint8_t step;
    uint8_t rising;
    uint32_t elapsed_ms;
    uint32_t remaining_ms;
} curve_point_t;

static curve_point_t curve_point(const profile_t *profile, uint32_t elapsed_ms, int16_t start_c_x10)
{
    curve_point_t point = {.target_c_x10 = start_c_x10};
    if (profile->step_count < PROFILE_MIN_STEP_COUNT || profile->step_count > PROFILE_MAX_STEPS)
        return point;

    for (uint8_t step = 0; step < profile->step_count; ++step)
    {
        uint32_t duration_ms = profile->steps[step].duration_ms;
        int16_t end_c_x10 = profile->steps[step].target_c_x10;
        point.step = step;
        if (elapsed_ms < duration_ms)
        {
            int32_t delta = end_c_x10 - point.target_c_x10;
            point.rising = delta > 0;
            point.target_c_x10 += delta * (int32_t)elapsed_ms / (int32_t)duration_ms;
            point.elapsed_ms = elapsed_ms;
            point.remaining_ms = duration_ms - elapsed_ms;
            return point;
        }
        elapsed_ms -= duration_ms;
        point.target_c_x10 = end_c_x10;
        point.elapsed_ms = duration_ms;
    }
    return point;
}

static void update_setpoint(uint32_t elapsed_ms)
{
    curve_point_t point = curve_point(&g_profile, elapsed_ms, g_status.start_c_x10);
    g_status.elapsed_ms = elapsed_ms;
    g_status.current_step = point.step;
    g_status.step_elapsed_ms = point.elapsed_ms;
    g_status.step_remaining_ms = point.remaining_ms;
    g_status.current_target_c_x10 = point.target_c_x10;
    g_status.aim_c_x10 = point.target_c_x10;
    g_status.rising = point.rising;
    g_status.heat_allowed = elapsed_ms < g_peak_ms;
    if (point.rising && elapsed_ms < g_peak_ms)
    {
        uint32_t ahead_ms = elapsed_ms + PROFILE_LOOKAHEAD_MS;
        if (ahead_ms > g_peak_ms)
            ahead_ms = g_peak_ms;
        g_status.aim_c_x10 = curve_point(&g_profile, ahead_ms, g_status.start_c_x10).target_c_x10;
    }
}

void profiles_start(uint32_t now_ms, int16_t start_c_x10)
{
    g_status = (profile_status_t){
        .active = 1U, .step_count = g_profile.step_count, .start_c_x10 = start_c_x10,
    };
    g_profile_start_ms = g_last_clock_ms = now_ms;
    g_paused_ms = g_wait_ms = 0U;
    g_waiting = g_peak_checked = 0U;
    g_total_ms = g_peak_ms = 0U;
    g_peak_c_x10 = g_profile.steps[0].target_c_x10;
    for (uint8_t step = 0; step < g_profile.step_count; ++step)
    {
        g_total_ms += g_profile.steps[step].duration_ms;
        if (g_profile.steps[step].target_c_x10 >= g_peak_c_x10)
        {
            g_peak_c_x10 = g_profile.steps[step].target_c_x10;
            g_peak_ms = g_total_ms;
        }
    }
    g_wait_limit_c_x10 = g_peak_c_x10 - PROFILE_WAIT_PEAK_MARGIN_C_X10;
    if (g_wait_limit_c_x10 > PROFILE_MAX_WAIT_TEMP_C_X10)
        g_wait_limit_c_x10 = PROFILE_MAX_WAIT_TEMP_C_X10;
    update_setpoint(0U);
}

void profiles_abort(void)
{
    g_status.active = 0U;
    g_status.paused = 0U;
    g_status.heat_allowed = 0U;
    g_status.cannot_follow = 0U;
}

/* A wait decision applies until the next sample or pause, with exact budget accounting. */
static uint32_t wait_since_last_clock(uint32_t now_ms)
{
    if (!g_waiting)
        return 0U;
    uint32_t interval_ms = now_ms - g_last_clock_ms;
    uint32_t budget_ms = PROFILE_WAIT_MAX_MS - g_wait_ms;
    return interval_ms < budget_ms ? interval_ms : budget_ms;
}

static uint32_t advance_clock(uint32_t now_ms)
{
    g_wait_ms += wait_since_last_clock(now_ms);
    g_last_clock_ms = now_ms;
    return now_ms - g_profile_start_ms - g_paused_ms - g_wait_ms;
}

uint8_t profiles_can_pause(uint32_t now_ms)
{
    if (!g_status.active || g_status.paused)
        return 0U;
    uint32_t elapsed_ms = now_ms - g_profile_start_ms - g_paused_ms -
                          g_wait_ms - wait_since_last_clock(now_ms);
    return elapsed_ms < g_total_ms &&
           curve_point(&g_profile, elapsed_ms, g_status.start_c_x10).target_c_x10 < g_wait_limit_c_x10;
}

void profiles_toggle_pause(uint32_t now_ms)
{
    if (g_status.paused)
    {
        g_paused_ms += now_ms - g_pause_start_ms;
        g_last_clock_ms = now_ms;
        g_status.paused = 0U;
    }
    else if (profiles_can_pause(now_ms))
    {
        update_setpoint(advance_clock(now_ms));
        g_pause_start_ms = now_ms;
        g_status.paused = 1U;
        g_waiting = 0U;
    }
}

void profiles_update(uint32_t now_ms, uint8_t average_valid, int16_t current_temp_c_x10)
{
    if (!g_status.active || g_status.paused)
        return;

    uint32_t elapsed_ms = advance_clock(now_ms);
    update_setpoint(elapsed_ms < g_total_ms ? elapsed_ms : g_total_ms);
    g_waiting = average_valid && g_wait_ms < PROFILE_WAIT_MAX_MS && elapsed_ms < g_peak_ms &&
                g_status.current_target_c_x10 < g_wait_limit_c_x10 &&
                g_status.current_target_c_x10 - current_temp_c_x10 > PROFILE_WAIT_LAG_C_X10;
    /* A run ending at the peak has no cooling sample to check later. */
    if (!g_peak_checked && average_valid && (elapsed_ms > g_peak_ms || elapsed_ms == g_total_ms))
    {
        g_peak_checked = 1U;
        g_status.cannot_follow = g_peak_c_x10 - current_temp_c_x10 > PROFILE_STOP_LAG_C_X10;
    }
    if (elapsed_ms >= g_total_ms && !g_status.cannot_follow)
    {
        g_status.active = 0U;
        g_status.completed = 1U;
        g_status.heat_allowed = 0U;
    }
}

const profile_status_t *profiles_get_status(void)
{
    return &g_status;
}

const profile_t *profiles_get_profile(void)
{
    return &g_profile;
}

uint32_t profiles_get_total_duration_ms(const profile_t *profile)
{
    uint32_t total_ms = 0U;
    uint8_t i;

    if (profile == 0)
    {
        profile = &g_profile;
    }

    if ((profile->step_count < PROFILE_MIN_STEP_COUNT) ||
        (profile->step_count > PROFILE_MAX_STEP_COUNT_UI))
    {
        return 0U;
    }

    for (i = 0U; i < profile->step_count; i++)
    {
        total_ms += profile->steps[i].duration_ms;
    }

    return total_ms;
}

int16_t profiles_get_curve_target_c_x10(const profile_t *profile, uint32_t elapsed_ms, int16_t start_c_x10)
{
    return curve_point(profile ? profile : &g_profile, elapsed_ms, start_c_x10).target_c_x10;
}

void profiles_set_edit_step(uint8_t step_index)
{
    if (step_index >= g_profile.step_count)
    {
        if (g_profile.step_count == 0U)
        {
            g_edit_step = 0U;
        }
        else
        {
            g_edit_step = (uint8_t)(g_profile.step_count - 1U);
        }
    }
    else
    {
        g_edit_step = step_index;
    }
}

uint8_t profiles_get_edit_step(void)
{
    return g_edit_step;
}

void profiles_adjust_edit_target_c_x10(int16_t delta_c_x10)
{
    int16_t value = (int16_t)(g_profile.steps[g_edit_step].target_c_x10 + delta_c_x10);
    g_profile.steps[g_edit_step].target_c_x10 = clamp_i16(value, PROFILE_TARGET_MIN_C_X10, PROFILE_TARGET_MAX_C_X10);
}

void profiles_adjust_edit_duration_s(int16_t delta_s)
{
    int32_t value_s = (int32_t)(g_profile.steps[g_edit_step].duration_ms / 1000U) + delta_s;

    if (value_s < PROFILE_DURATION_MIN_S) value_s = PROFILE_DURATION_MIN_S;
    if (value_s > (int32_t)PROFILE_MAX_STEP_SECONDS) value_s = (int32_t)PROFILE_MAX_STEP_SECONDS;

    g_profile.steps[g_edit_step].duration_ms = (uint32_t)value_s * 1000U;
}

void profiles_adjust_step_count(int8_t delta)
{
    int16_t count = (int16_t)g_profile.step_count + delta;

    if (count < PROFILE_MIN_STEP_COUNT) count = PROFILE_MIN_STEP_COUNT;
    if (count > PROFILE_MAX_STEP_COUNT_UI) count = PROFILE_MAX_STEP_COUNT_UI;
    for (uint8_t i = g_profile.step_count; i < count; ++i)
    {
        g_profile.steps[i].target_c_x10 = PROFILE_TARGET_MIN_C_X10;
        g_profile.steps[i].duration_ms = PROFILE_DURATION_MIN_S * 1000U;
    }
    g_profile.step_count = (uint8_t)count;

    for (uint8_t i = g_profile.step_count; i < PROFILE_MAX_STEPS; i++)
    {
        g_profile.steps[i].target_c_x10 = 0;
        g_profile.steps[i].duration_ms = 0U;
    }

    if (g_edit_step >= g_profile.step_count)
    {
        g_edit_step = (uint8_t)(g_profile.step_count - 1U);
    }
}

storage_save_result_t profiles_save(void)
{
    if (g_builtin_selected)
        return STORAGE_SAVE_FAILED;

    g_saved_profile = g_profile;
    profile_data_t data = {.step_count = g_saved_profile.step_count};
    for (uint8_t i = 0U; i < g_saved_profile.step_count; ++i)
    {
        data.targets_c_x10[i] = g_saved_profile.steps[i].target_c_x10;
        data.durations_s[i] = (uint16_t)(g_saved_profile.steps[i].duration_ms / 1000U);
    }
    return storage_save_record(PROFILE_SLOT_A_ADDR, PROFILE_FLASH_VERSION, &data, profile_data_valid);
}

storage_save_result_t profiles_restore_defaults(void)
{
    profiles_select_working_profile(&g_default_profile);
    g_edit_step = 0U;
    return profiles_save();
}

void profiles_select_default(void)
{
    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
}

void profiles_select_builtin(profile_builtin_id_t builtin_id)
{
    if (g_status.active != 0U)
    {
        return;
    }

    g_builtin_selected = true;
    memcpy(&g_profile, profiles_get_builtin_profile(builtin_id), sizeof(g_profile));
    g_edit_step = 0U;
    g_status.completed = 0U;
    g_status.current_step = 0U;
    g_status.current_target_c_x10 = 0;
    g_status.step_elapsed_ms = 0U;
    g_status.step_remaining_ms = 0U;
    g_status.step_count = g_profile.step_count;
}

void profiles_select_saved(void)
{
    if (g_status.active != 0U)
    {
        return;
    }

    profiles_select_working_profile(&g_saved_profile);
    g_status.completed = 0U;
    g_status.current_step = 0U;
    g_status.current_target_c_x10 = 0;
    g_status.step_elapsed_ms = 0U;
    g_status.step_remaining_ms = 0U;
}
