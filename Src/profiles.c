#include "profiles.h"
#include <string.h>
#include "heat_model.h"
#include "temps.h"

#define PROFILE_TARGET_MIN_C_X10   300
#define PROFILE_TARGET_MAX_C_X10   2600
#define PROFILE_DURATION_MIN_S     5
#define PROFILE_MAX_WAIT_TEMP_C_X10 1500
#define PROFILE_WAIT_PEAK_MARGIN_C_X10 600
#define PROFILE_WAIT_LAG_C_X10 150
#define PROFILE_STOP_LAG_C_X10 400
#define PROFILE_FLASH_VERSION 2U
/* A preheat is sized by the curve's rise over this much of its start. */
#define PREHEAT_RISE_MS 30000U
/* The curve bends to a flatter rise when its rise drops by more than this, in thousandths of a C/s: 0.1 C/s. */
#define BEND_DROP_MC_S 100

_Static_assert(PROFILE_CUSTOM_SLOTS * sizeof(profile_t) + 3U * sizeof(uint32_t) ==
               PROFILE_FLASH_BODY_SIZE, "profile record layout changed");

typedef struct
{
    profile_t profile;
    int16_t melting_c_x10;
    uint8_t stored_code;
    bool tested; /* It has run start to end with no stop on an oven (docs/PROFILES.md). False marks it UNTESTED. */
} builtin_t;

/* The setpoints are board temperatures, which with no unified offset are the air sensors', and stop at 215 C.
 * docs/PROFILES.md has the source of every number. A straight
 * ramp is two steps on one line from 25 C: the first pulls the setpoint of a hot oven down to 100 C. */
static const builtin_t g_builtins[PROFILE_BUILTIN_COUNT] =
{
    [PROFILE_BUILTIN_SN63PB37] =
    {
        .profile = {.name = "SN63PB37", .kind = PROFILE_STEPS, .count = 4U,
                    .values = {1300, 90, 1600, 80, 2050, 45, 1700, 40}},
        .melting_c_x10 = 1830, .stored_code = 0U, .tested = true,
    },
    [PROFILE_BUILTIN_SN63PB37_RAMP] =
    {
        .profile = {.name = "SN63PB37 RAMP", .kind = PROFILE_STEPS, .count = 3U,
                    .values = {1000, 75, 2050, 105, 1700, 40}},
        .melting_c_x10 = 1830, .stored_code = 13U, .tested = true,
    },
    [PROFILE_BUILTIN_SAC305] =
    {
        .profile = {.name = "SAC305", .kind = PROFILE_STEPS, .count = 4U,
                    .values = {1500, 100, 1700, 80, 2150, 45, 1800, 40}},
        .melting_c_x10 = 2170, .stored_code = 2U, .tested = true,
    },
    [PROFILE_BUILTIN_LOWTEMP] =
    {
        .profile = {.name = "LOWTEMP SNBI", .kind = PROFILE_STEPS, .count = 5U,
                    .values = {900, 90, 1300, 90, 1380, 30, 1650, 30, 1380, 30}},
        .melting_c_x10 = 1380, .stored_code = 3U, .tested = true,
    },
    [PROFILE_BUILTIN_SAC305_RAMP] =
    {
        .profile = {.name = "SAC305 RAMP", .kind = PROFILE_STEPS, .count = 3U,
                    .values = {1000, 75, 2150, 115, 1800, 40}},
        .melting_c_x10 = 2170, .stored_code = 14U, .tested = true,
    },
};

/* A stored number never changes meaning: 0 to 4 were the built-ins of firmware 9295408, 5 to 12 are CUSTOM 1
 * to 8, and a later built-in takes 13 or up. */
#define STORED_SN60PB40     1U /* Retired: loads as SN63PB37. */
#define STORED_NC191AX50    4U /* Retired: loads as SN63PB37. */
#define STORED_CUSTOM_FIRST 5U

static profile_t g_profile;
static profile_t g_slots[PROFILE_CUSTOM_SLOTS];
static bool g_save_pending;
static const profile_t *g_selected = &g_profile;
static uint8_t g_slot;
static profile_status_t g_status;
static uint32_t g_profile_start_ms;
static uint32_t g_total_ms, g_peak_ms, g_heat_ms, g_last_clock_ms, g_wait_ms, g_paused_ms;
static int16_t g_peak_c_x10, g_wait_limit_c_x10;
/* The segment that ends at the peak: when it begins, and its rise at its end, 0.1 C per second; 0 when the peak is
 * held. */
static uint32_t g_climb_ms;
static int16_t g_climb_c_x10;
static uint32_t g_pause_start_ms;
static uint8_t g_waiting, g_peak_checked;
static uint8_t g_edit_step;

static const profile_t *profiles_get_builtin_profile(profile_builtin_id_t builtin_id)
{
    if ((unsigned)builtin_id >= PROFILE_BUILTIN_COUNT)
        builtin_id = PROFILE_BUILTIN_SAC305;
    return &g_builtins[builtin_id].profile;
}

bool profiles_marked_untested(unsigned id)
{
    return id < PROFILE_BUILTIN_COUNT && !g_builtins[id].tested;
}

uint8_t profiles_stored_code(uint8_t id)
{
    if (id < PROFILE_BUILTIN_COUNT)
        return g_builtins[id].stored_code;
    return (uint8_t)(id - PROFILE_BUILTIN_COUNT + STORED_CUSTOM_FIRST);
}

uint8_t profiles_id_from_stored(uint8_t code)
{
    if (code >= STORED_CUSTOM_FIRST && code < STORED_CUSTOM_FIRST + PROFILE_CUSTOM_SLOTS)
        return (uint8_t)(PROFILE_BUILTIN_COUNT + code - STORED_CUSTOM_FIRST);
    if (code == STORED_SN60PB40 || code == STORED_NC191AX50)
        return PROFILE_BUILTIN_SN63PB37;
    for (uint8_t id = 0; id < PROFILE_BUILTIN_COUNT; ++id)
        if (g_builtins[id].stored_code == code)
            return id;
    return PROFILE_BUILTIN_SAC305;
}

uint8_t profiles_segment_count(const profile_t *profile)
{
    if (profile->kind == PROFILE_STEPS && profile->count <= PROFILE_MAX_STEPS)
        return (uint8_t)profile->count;
    if (profile->kind == PROFILE_CURVE && profile->count >= 2U &&
        profile->count <= PROFILE_MAX_VALUES)
        return (uint8_t)(profile->count - 1U);
    return 0U;
}

profile_step_t profiles_segment(const profile_t *profile, uint8_t index)
{
    if (index >= profiles_segment_count(profile))
        return (profile_step_t){0};
    if (profile->kind == PROFILE_CURVE)
        return (profile_step_t){ (int16_t)(profile->values[index + 1U] * 10U),
                                 PROFILE_CURVE_INTERVAL_MS };
    return (profile_step_t){ (int16_t)profile->values[2U * index],
                             (uint32_t)profile->values[2U * index + 1U] * 1000U };
}

static bool step_valid(uint16_t target_c_x10, uint16_t seconds)
{
    return target_c_x10 >= PROFILE_TARGET_MIN_C_X10 && target_c_x10 <= PROFILE_TARGET_MAX_C_X10 &&
           seconds >= PROFILE_DURATION_MIN_S && seconds <= PROFILE_MAX_STEP_SECONDS;
}

static bool curve_point_valid(uint16_t target_c)
{
    return target_c >= 1U && target_c <= PROFILE_TARGET_MAX_C_X10 / 10U;
}

static bool profile_valid(const profile_t *profile)
{
    bool ended = false;
    if (profile->name[0] == '\0' || profiles_segment_count(profile) == 0U)
        return false;

    for (unsigned i = 0; i < sizeof profile->name; ++i)
    {
        unsigned char c = (unsigned char)profile->name[i];
        if (c == '\0')
            ended = true;
        else if (ended || c < 0x20U || c > 0x7eU)
            return false;
    }
    if (!ended)
        return false;

    unsigned used = profile->count;
    if (profile->kind == PROFILE_STEPS)
    {
        used *= 2U;
        for (unsigned i = 0; i < used; i += 2U)
            if (!step_valid(profile->values[i], profile->values[i + 1U]))
                return false;
    }
    else
    {
        for (unsigned i = 0; i < used; ++i)
            if (!curve_point_valid(profile->values[i]))
                return false;
    }
    for (unsigned i = used; i < PROFILE_MAX_VALUES; ++i)
        if (profile->values[i] != 0U)
            return false;
    return true;
}

static bool profile_table_valid(const void *bytes)
{
    const uint8_t *data = bytes;
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
    {
        profile_t profile;
        memcpy(&profile, data + i * sizeof(profile), sizeof(profile));
        if (!profile_valid(&profile))
            return false;
    }
    return true;
}

static void reset_slots(void)
{
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
    {
        g_slots[i] = g_builtins[PROFILE_BUILTIN_SAC305].profile;
        memcpy(g_slots[i].name, "CUSTOM 1", sizeof "CUSTOM 1");
        g_slots[i].name[7] += i;
    }
}

void profiles_init(void)
{
    memset(&g_status, 0, sizeof(g_status));
    g_save_pending = false;
    if (!storage_load_record(PROFILE_SLOT_A_ADDR, PROFILE_FLASH_VERSION, g_slots, profile_table_valid))
        reset_slots();
    g_edit_step = 0U;
    profiles_select_slot(0U);
}

typedef struct
{
    int16_t target_c_x10;
    uint8_t step;
    uint8_t rising;
    uint32_t elapsed_ms;
    uint32_t remaining_ms;
} curve_point_t;

/* The curve as the run follows it, in sensor temperature: each step's target converted, the line between them
 * straight, and every point held to the sensors' limit. An oven that starts hotter than that falls from where it is. */
static curve_point_t curve_point(const profile_t *profile, uint32_t elapsed_ms, int16_t start_c_x10)
{
    curve_point_t point = {0};
    int16_t from_c_x10 = start_c_x10;
    int16_t limit_c_x10 = start_c_x10 > TEMPS_SETPOINT_MAX_C_X10 ? start_c_x10 : TEMPS_SETPOINT_MAX_C_X10;
    uint8_t count = profiles_segment_count(profile);
    for (uint8_t step = 0; step < count; ++step)
    {
        profile_step_t segment = profiles_segment(profile, step);
        uint32_t duration_ms = segment.duration_ms;
        int16_t end_c_x10 = temps_sensor_c_x10(segment.target_c_x10);
        point.step = step;
        if (elapsed_ms < duration_ms)
        {
            int32_t delta = end_c_x10 - from_c_x10;
            int16_t target_c_x10 = (int16_t)(from_c_x10 + delta * (int32_t)elapsed_ms / (int32_t)duration_ms);
            /* Flat at the limit is a hold, not a rise. */
            point.rising = delta > 0 && target_c_x10 < limit_c_x10;
            point.target_c_x10 = target_c_x10 < limit_c_x10 ? target_c_x10 : limit_c_x10;
            point.elapsed_ms = elapsed_ms;
            point.remaining_ms = duration_ms - elapsed_ms;
            return point;
        }
        elapsed_ms -= duration_ms;
        from_c_x10 = end_c_x10;
        limit_c_x10 = TEMPS_SETPOINT_MAX_C_X10;
        point.elapsed_ms = duration_ms;
    }
    point.target_c_x10 = from_c_x10 < limit_c_x10 ? from_c_x10 : limit_c_x10;
    return point;
}

static void update_setpoint(uint32_t elapsed_ms)
{
    curve_point_t point = curve_point(g_selected, elapsed_ms, g_status.start_c_x10);
    g_status.elapsed_ms = elapsed_ms;
    g_status.current_step = point.step;
    g_status.step_elapsed_ms = point.elapsed_ms;
    g_status.step_remaining_ms = point.remaining_ms;
    g_status.current_target_c_x10 = point.target_c_x10;
    g_status.aim_c_x10 = point.target_c_x10;
    g_status.rising = point.rising;
    g_status.heat_allowed = elapsed_ms < g_heat_ms;
    if (point.rising && elapsed_ms < g_peak_ms)
    {
        uint32_t ahead_ms = elapsed_ms + HEAT_LEAD_MS;
        if (ahead_ms > g_peak_ms)
            ahead_ms = g_peak_ms;
        g_status.aim_c_x10 = curve_point(g_selected, ahead_ms, g_status.start_c_x10).target_c_x10;
    }
}

int16_t profiles_curve_ahead_c_x10(uint32_t ahead_ms)
{
    uint32_t at_ms = g_status.elapsed_ms + ahead_ms;
    /* Up to the peak the plan does not see past it; after it, not past the end of heating. */
    uint32_t end_ms = g_status.elapsed_ms < g_peak_ms ? g_peak_ms : g_heat_ms;
    if (at_ms > end_ms)
        at_ms = end_ms;
    return curve_point(g_selected, at_ms, g_status.start_c_x10).target_c_x10;
}

/* A rise into the peak is carried on past it for the planner: a plan that saw the peak held would cut the heat
 * early. The coast is limited by profiles_coast_cap_c_x10 instead. */
int16_t profiles_plan_ahead_c_x10(uint32_t ahead_ms)
{
    uint32_t at_ms = g_status.elapsed_ms + ahead_ms;

    if (profiles_coast_cap_c_x10() != 0 && at_ms > g_peak_ms)
        return (int16_t)(g_peak_c_x10 + (int32_t)g_climb_c_x10 * (int32_t)(at_ms - g_peak_ms) / 1000);
    return profiles_curve_ahead_c_x10(ahead_ms);
}

int16_t profiles_coast_cap_c_x10(void)
{
    /* Not before the climb has begun: a hold, a soak or a rise before it is planned as any other. */
    return g_status.elapsed_ms >= g_climb_ms && g_status.elapsed_ms < g_peak_ms && g_climb_c_x10 > 0 ?
        (int16_t)(g_peak_c_x10 + PROFILE_COAST_ABOVE_C_X10) : 0;
}

bool profiles_flattens_ahead(void)
{
    uint32_t at_ms = 0U;
    int16_t from_c_x10 = g_status.start_c_x10;
    int32_t before_mc_s = 0;

    /* A custom profile keeps the one-power plan. */
    if (g_selected == &g_profile)
        return false;
    for (uint8_t step = 0; step < g_status.step_count; ++step)
    {
        profile_step_t segment = profiles_segment(g_selected, step);
        int16_t end_c_x10 = temps_sensor_c_x10(segment.target_c_x10);
        int32_t rise_mc_s = (end_c_x10 - from_c_x10) * 100000 / (int32_t)segment.duration_ms;

        if (at_ms > g_status.elapsed_ms && at_ms - g_status.elapsed_ms <= HEAT_PLAN_POINTS * HEAT_PLAN_STEP_MS &&
            at_ms < g_climb_ms && rise_mc_s >= 0 && before_mc_s - rise_mc_s > BEND_DROP_MC_S)
            return true;
        at_ms += segment.duration_ms;
        from_c_x10 = end_c_x10;
        before_mc_s = rise_mc_s;
    }
    return false;
}

void profiles_start(uint32_t now_ms, int16_t start_c_x10)
{
    g_status = (profile_status_t){
        .active = 1U, .step_count = profiles_segment_count(g_selected), .start_c_x10 = start_c_x10,
    };
    g_profile_start_ms = g_last_clock_ms = now_ms;
    g_paused_ms = g_wait_ms = 0U;
    g_waiting = g_peak_checked = 0U;
    g_total_ms = g_peak_ms = g_heat_ms = g_climb_ms = 0U;
    /* The profile's own numbers say which step is the peak and where heating ends, whatever the unified offset. */
    int16_t peak_asked_c_x10 = 0, before_asked_c_x10 = 0;
    for (uint8_t step = 0; step < g_status.step_count; ++step)
    {
        profile_step_t segment = profiles_segment(g_selected, step);
        g_total_ms += segment.duration_ms;
        if (segment.target_c_x10 >= peak_asked_c_x10)
        {
            g_climb_ms = g_total_ms - segment.duration_ms;
            peak_asked_c_x10 = segment.target_c_x10;
            g_peak_ms = g_total_ms;
        }
        /* Heating ends with the last step that holds or rises, and never before the peak: falling tails stay off. The
         * first step rises or falls from the start temperature, which is the sensors'. */
        bool holds = step == 0U ? temps_sensor_c_x10(segment.target_c_x10) >= start_c_x10 :
                                  segment.target_c_x10 >= before_asked_c_x10;
        if (holds || g_peak_ms == g_total_ms)
            g_heat_ms = g_total_ms;
        before_asked_c_x10 = segment.target_c_x10;
    }
    g_peak_c_x10 = temps_setpoint_c_x10(peak_asked_c_x10);
    g_climb_c_x10 = g_peak_ms < 2000U ? 0 :
        (int16_t)((g_peak_c_x10 - curve_point(g_selected, g_peak_ms - 2000U, start_c_x10).target_c_x10) / 2);
    g_wait_limit_c_x10 = g_peak_c_x10 - PROFILE_WAIT_PEAK_MARGIN_C_X10;
    if (g_wait_limit_c_x10 > PROFILE_MAX_WAIT_TEMP_C_X10)
        g_wait_limit_c_x10 = PROFILE_MAX_WAIT_TEMP_C_X10;
    update_setpoint(0U);
    g_status.preheating = profiles_first_rise_c_s() > 0.0f;
}

float profiles_first_rise_c_s(void)
{
    /* The curve's average rise over its first 30 s: one short first segment does not set it. */
    int rise_c_x10 = curve_point(g_selected, PREHEAT_RISE_MS, g_status.start_c_x10).target_c_x10 -
                     g_status.start_c_x10;
    return (float)rise_c_x10 * (100.0f / PREHEAT_RISE_MS);
}

void profiles_end_preheat(uint32_t now_ms)
{
    if (!g_status.preheating)
        return;
    g_status.preheating = 0U;
    g_profile_start_ms = g_last_clock_ms = now_ms;
    g_paused_ms = 0U;
}

void profiles_abort(void)
{
    g_status.active = 0U;
    g_status.paused = 0U;
    g_status.preheating = 0U;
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
    uint32_t elapsed_ms = g_status.preheating ? 0U : now_ms - g_profile_start_ms - g_paused_ms -
                          g_wait_ms - wait_since_last_clock(now_ms);
    return elapsed_ms < g_total_ms &&
           curve_point(g_selected, elapsed_ms, g_status.start_c_x10).target_c_x10 < g_wait_limit_c_x10;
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
        if (!g_status.preheating)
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

    if (g_status.preheating)
    {
        if (now_ms - g_profile_start_ms - g_paused_ms < PROFILE_PREHEAT_MAX_MS)
            return; /* The setpoint stays at the start of the curve. */
        profiles_end_preheat(now_ms);
    }

    uint32_t elapsed_ms = advance_clock(now_ms);
    update_setpoint(elapsed_ms < g_total_ms ? elapsed_ms : g_total_ms);
    g_waiting = average_valid && g_wait_ms < PROFILE_WAIT_MAX_MS && elapsed_ms < g_peak_ms &&
                g_status.current_target_c_x10 < g_wait_limit_c_x10 &&
                g_status.current_target_c_x10 - current_temp_c_x10 > PROFILE_WAIT_LAG_C_X10;
    if (!g_peak_checked && average_valid && elapsed_ms >= g_peak_ms)
    {
        g_peak_checked = 1U;
        g_status.cannot_follow = g_peak_c_x10 - current_temp_c_x10 > PROFILE_STOP_LAG_C_X10;
    }
    if (elapsed_ms >= g_total_ms && g_peak_checked && !g_status.cannot_follow)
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
    return g_selected;
}

int16_t profiles_get_melting_c_x10(int16_t peak_target_c_x10)
{
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id)
        if (g_selected == &g_builtins[id].profile)
            return g_builtins[id].melting_c_x10;
    return peak_target_c_x10 >= 2300 ? 2170 : peak_target_c_x10 >= 1900 ? 1830 : 1380;
}

uint32_t profiles_get_total_duration_ms(const profile_t *profile)
{
    if (profile == NULL)
        profile = g_selected;
    uint32_t total_ms = 0U;
    uint8_t count = profiles_segment_count(profile);
    for (uint8_t i = 0; i < count; ++i)
        total_ms += profiles_segment(profile, i).duration_ms;
    return total_ms;
}

int16_t profiles_get_highest_target_c_x10(const profile_t *profile)
{
    int16_t peak = 0;
    uint8_t count = profiles_segment_count(profile);
    for (uint8_t i = 0; i < count; ++i)
    {
        int16_t target = profiles_segment(profile, i).target_c_x10;
        if (target > peak)
            peak = target;
    }
    return peak;
}

int16_t profiles_get_curve_target_c_x10(const profile_t *profile, uint32_t elapsed_ms, int16_t start_c_x10)
{
    return curve_point(profile ? profile : g_selected, elapsed_ms, start_c_x10).target_c_x10;
}

static bool can_edit(profile_kind_t kind)
{
    return g_selected == &g_profile && !g_status.active && g_profile.kind == kind;
}

bool profiles_set_step(uint8_t index, uint16_t target_c_x10, uint16_t seconds)
{
    if (!can_edit(PROFILE_STEPS) || index >= g_profile.count || !step_valid(target_c_x10, seconds))
        return false;
    g_profile.values[2U * index] = target_c_x10;
    g_profile.values[2U * index + 1U] = seconds;
    return true;
}

bool profiles_set_curve_point(uint8_t index, uint16_t target_c)
{
    if (!can_edit(PROFILE_CURVE) || index >= g_profile.count || !curve_point_valid(target_c))
        return false;
    g_profile.values[index] = target_c;
    return true;
}

static void insert_step(uint8_t index, uint16_t target_c_x10, uint16_t seconds)
{
    uint16_t *pair = &g_profile.values[2U * index];
    memmove(pair + 2, pair, 2U * (g_profile.count - index) * sizeof(*pair));
    ++g_profile.count;
    profiles_set_step(index, target_c_x10, seconds);
}

bool profiles_insert_step_after(uint8_t index)
{
    if (!can_edit(PROFILE_STEPS) || index >= g_profile.count || g_profile.count >= PROFILE_MAX_STEPS)
        return false;
    insert_step(index + 1U, profiles_segment(&g_profile, index).target_c_x10, 30U);
    return true;
}

bool profiles_delete_step(uint8_t index)
{
    if (!can_edit(PROFILE_STEPS) || index >= g_profile.count || g_profile.count <= 1U)
        return false;
    uint16_t *pair = &g_profile.values[2U * index];
    --g_profile.count;
    memmove(pair, pair + 2, 2U * (g_profile.count - index) * sizeof(*pair));
    g_profile.values[2U * g_profile.count] = 0U;
    g_profile.values[2U * g_profile.count + 1U] = 0U;
    profiles_set_edit_step(g_edit_step);
    return true;
}

void profiles_set_edit_step(uint8_t step_index)
{
    uint8_t count = g_selected->count;
    g_edit_step = 0U;
    if (count != 0U)
        g_edit_step = step_index < count ? step_index : count - 1U;
}

uint8_t profiles_get_edit_step(void)
{
    return g_edit_step;
}

static uint16_t clamp_edit(int32_t value, uint16_t min, uint16_t max)
{
    if (value < min) return min;
    if (value > max) return max;
    return (uint16_t)value;
}

void profiles_adjust_edit_target_c_x10(int16_t delta_c_x10)
{
    if (g_selected->kind == PROFILE_CURVE)
    {
        profiles_set_curve_point(g_edit_step,
                                 clamp_edit(g_selected->values[g_edit_step] + (int32_t)delta_c_x10 / 10,
                                            1U, PROFILE_TARGET_MAX_C_X10 / 10U));
        return;
    }
    profile_step_t step = profiles_segment(g_selected, g_edit_step);
    profiles_set_step(g_edit_step,
                      clamp_edit(step.target_c_x10 + (int32_t)delta_c_x10,
                                 PROFILE_TARGET_MIN_C_X10, PROFILE_TARGET_MAX_C_X10),
                      step.duration_ms / 1000U);
}

void profiles_adjust_edit_duration_s(int16_t delta_s)
{
    profile_step_t step = profiles_segment(g_selected, g_edit_step);
    profiles_set_step(g_edit_step, step.target_c_x10,
                      clamp_edit((int32_t)(step.duration_ms / 1000U) + delta_s,
                                 PROFILE_DURATION_MIN_S, PROFILE_MAX_STEP_SECONDS));
}

bool profiles_save_pending(void)
{
    return g_save_pending;
}

storage_save_result_t profiles_save(void)
{
    if (g_selected != &g_profile)
        return STORAGE_SAVE_FAILED;

    /* Retain the edit in the session even when the flash write is refused. */
    g_slots[g_slot] = g_profile;
    storage_save_result_t result =
        storage_save_record(PROFILE_SLOT_A_ADDR, PROFILE_FLASH_VERSION, g_slots, profile_table_valid);
    g_save_pending = result == STORAGE_SAVE_FAILED;
    return result;
}

storage_save_result_t profiles_restore_defaults(void)
{
    if (g_status.active)
        return STORAGE_SAVE_FAILED;
    reset_slots();
    g_edit_step = 0U;
    profiles_select_slot(0U);
    return profiles_save();
}

static void select_profile(const profile_t *profile)
{
    g_selected = profile;
    g_status.completed = 0U;
    g_status.current_step = 0U;
    g_status.current_target_c_x10 = 0;
    g_status.step_elapsed_ms = 0U;
    g_status.step_remaining_ms = 0U;
    g_status.step_count = profiles_segment_count(profile);
}

void profiles_select_default(void)
{
    profiles_select_builtin(PROFILE_BUILTIN_SAC305);
}

void profiles_select_builtin(profile_builtin_id_t builtin_id)
{
    if (g_status.active)
        return;
    g_edit_step = 0U;
    select_profile(profiles_get_builtin_profile(builtin_id));
}

void profiles_select_slot(uint8_t slot)
{
    if (g_status.active || slot >= PROFILE_CUSTOM_SLOTS)
        return;
    g_slot = slot;
    g_profile = g_slots[slot];
    select_profile(&g_profile);
    profiles_set_edit_step(g_edit_step);
}

bool profiles_select_id(uint8_t id)
{
    if (id < PROFILE_BUILTIN_COUNT)
    {
        profiles_select_builtin((profile_builtin_id_t)id);
        return false;
    }
    profiles_select_slot(id - PROFILE_BUILTIN_COUNT);
    return true;
}

storage_save_result_t profiles_replace_slot(uint8_t slot, const profile_t *replacement)
{
    static profile_t previous;
    if (g_status.active || slot >= PROFILE_CUSTOM_SLOTS)
        return STORAGE_SAVE_FAILED;

    previous = g_slots[slot];
    g_slots[slot] = *replacement;
    storage_save_result_t result =
        storage_save_record(PROFILE_SLOT_A_ADDR, PROFILE_FLASH_VERSION, g_slots, profile_table_valid);
    if (result == STORAGE_SAVE_FAILED)
        g_slots[slot] = previous;
    else
    {
        g_save_pending = false;
        if (g_selected == &g_profile && g_slot == slot)
        {
            g_profile = g_slots[slot];
            select_profile(&g_profile);
            profiles_set_edit_step(g_edit_step);
        }
    }
    return result;
}

const char *profiles_get_slot_name(uint8_t slot)
{
    return slot < PROFILE_CUSTOM_SLOTS ? g_slots[slot].name : NULL;
}

const profile_t *profiles_get_by_id(unsigned id)
{
    if (id < PROFILE_BUILTIN_COUNT)
        return profiles_get_builtin_profile(id);
    if (id < PROFILE_ID_COUNT)
        return &g_slots[id - PROFILE_BUILTIN_COUNT];
    return NULL;
}
