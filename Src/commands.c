#include "commands.h"
#include "app.h"
#include "control.h"
#include "faults.h"
#include "serial_log.h"
#include <stdio.h>
#include <string.h>

#ifndef FW_COMMIT
#define FW_COMMIT "unknown"
#endif

#define LINE_LIMIT 250U
_Static_assert(sizeof "import profile 8 " - 1U + 4U * PROFILE_MAX_VALUES - 1U <= LINE_LIMIT,
               "curve export exceeds the serial line limit");

static const char *const help[] = {
    "# help ?\n",
    "# about\n",
    "# values\n",
    "# list profiles\n",
    "# list settings\n",
    "# select profile <id>\n",
    "# reflow\n",
    "# bake <C> [seconds]\n",
    "# stop\n",
    "# quiet\n",
    "# setting <id> <value>\n",
    "# dump profile <id>\n",
    "# export profile <id>\n",
    "# import profile <slot> t,t,...\n",
    "# import steps <slot> t/s,t/s,...\n",
    "# name profile <slot> <text>\n",
    "# backup\n",
    "# eeprom dump\n",
    NULL,
};

/* Getter and setter arguments use the integer units of their settings fields. */
#define SERIAL_SETTINGS(X) \
    X(0, "hold target C", 1, 300, 2600, hold_target_c_x10, settings_set_hold_target_c_x10(value)) \
    X(1, "bake minutes", 0, 0, SETTINGS_BAKE_MAX_MINUTES, bake_minutes, settings_set_bake_minutes(value)) \
    X(2, "deadband C", 1, 5, 300, control_deadband_c_x10, settings_set_control_deadband_c_x10(value)) \
    X(3, "cool margin C", 1, 10, 500, control_cool_margin_c_x10, settings_set_control_cool_margin_c_x10(value)) \
    X(4, "fahrenheit display", 0, 0, 1, display_units_f, settings_set_display_units_f(value)) \
    X(5, "profile fan duty %", 0, 0, 100, profile_fan_duty_percent, settings_set_profile_fan_duty_percent(value)) \
    X(6, "case fan setpoint C", 1, 200, 700, case_fan_cj_setpoint_c_x10, settings_set_case_fan_cj_setpoint_c_x10(value)) \
    X(7, "graph temp scale extra %", 0, 0, 100, graph_temp_scale_extra_percent, settings_set_graph_temp_scale_extra_percent(value)) \
    X(8, "graph time scale extra %", 0, 0, 100, graph_time_scale_extra_percent, settings_set_graph_time_scale_extra_percent(value)) \
    X(9, "left offset C", 1, -200, 200, left_offset_c_x10, settings_set_left_calibration(settings_get()->left_gain_x1000, value)) \
    X(10, "left gain", 3, 800, 1200, left_gain_x1000, settings_set_left_calibration(value, settings_get()->left_offset_c_x10)) \
    X(11, "right offset C", 1, -200, 200, right_offset_c_x10, settings_set_right_calibration(settings_get()->right_gain_x1000, value)) \
    X(12, "right gain", 3, 800, 1200, right_gain_x1000, settings_set_right_calibration(value, settings_get()->right_offset_c_x10))

#define SETTING_ACCESSORS(id, name, decimals, min, max, field, set) \
    static int16_t get_##field(const settings_data_t *data) { return data->field; } \
    static void set_##field(int16_t value) { set; }
SERIAL_SETTINGS(SETTING_ACCESSORS)
#undef SETTING_ACCESSORS

static const struct {
    unsigned id;
    const char *name;
    unsigned decimals;
    int16_t min, max;
    int16_t (*get)(const settings_data_t *);
    void (*set)(int16_t);
} serial_settings[] = {
#define SETTING_ENTRY(id, name, decimals, min, max, field, set) \
    {id, name, decimals, min, max, get_##field, set_##field},
    SERIAL_SETTINGS(SETTING_ENTRY)
#undef SETTING_ENTRY
};
#undef SERIAL_SETTINGS

/* A reply owns the line buffer until its terminator is queued. */
static char line[LINE_LIMIT + 2U];
static union {
    profile_t slots[PROFILE_CUSTOM_SLOTS];
    settings_data_t settings;
} snapshot;
static enum { NO_DATA, ONE_LINE, PROFILES, SETTINGS, DUMP, EXPORT, BACKUP, EEPROM } reply;
static unsigned next_line, export_slot;
static bool prepared;
static unsigned length;
static enum { LINE_OK, LINE_LONG, LINE_DAMAGED } line_state;
static bool seen_end, prior_end;
static const char *const *reply_data;
static const char *reply_end;

void commands_init(void)
{
    length = 0;
    line_state = LINE_OK;
    seen_end = prior_end = false;
    reply = NO_DATA;
    reply_data = NULL;
    reply_end = NULL;
}

bool commands_heat_start_allowed(void)
{
    return prior_end;
}

static void fixed(char out[8], int value, unsigned decimals)
{
    unsigned magnitude = (unsigned)(value < 0 ? -value : value);
    unsigned scale = decimals == 3U ? 1000U : 10U;
    const char *sign = value < 0 ? "-" : "";
    if (decimals)
        snprintf(out, 8, "%s%u.%0*u", sign, magnitude / scale, (int)decimals, magnitude % scale);
    else
        snprintf(out, 8, "%s%u", sign, magnitude);
}

static void reading(char out[8], bool valid, int16_t value)
{
    if (valid)
        fixed(out, value, 1U);
    else
        strcpy(out, "invalid");
}

static bool running(void)
{
    return profiles_get_status()->active || control_get_status()->enabled;
}

static void format_values(void)
{
    const app_status_t *app = app_get_status();
    const app_temps_t *temps = &app->temps;
    const profile_status_t *profile = profiles_get_status();
    const supervisor_stop_t *stop = supervisor_stop();
    bool bake = control_get_status()->enabled;
    bool left_ok = temps->cj_valid && !(app->fault_bits & FAULT_LEFT_SENSOR);
    bool right_ok = temps->cj_valid && !(app->fault_bits & FAULT_RIGHT_SENSOR);
    char left[8], right[8], actual[8], cj[8], set[8];

    reading(left, left_ok, temps->left_c_x10);
    reading(right, right_ok, temps->right_c_x10);
    reading(actual, left_ok && right_ok, temps->oven_avg_c_x10);
    reading(cj, temps->cj_valid, temps->cj_c_x10);
    fixed(set, profile->active ? profile->current_target_c_x10 :
               bake ? settings_get()->hold_target_c_x10 : 0, 1U);
    snprintf(line, sizeof line,
             "# left %s right %s actual %s cold junction %s set %s heat %u fan %u mode %s stop %s%s%s\n",
             left, right, actual, cj, set,
             HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin ? 255U : 0U,
             FAN_CTRL_GPIO_Port->ODR & FAN_CTRL_Pin ? 255U : 0U,
             profile->active ? "REFLOW" : bake ? "BAKE" : "STANDBY",
             stop_cause_name(stop->cause), stop->cause ? " " : "",
             stop->cause ? stop_side_name(stop->side) : "");
}

/* Called only with whole-C values in 0..260. */
static char *append_degrees(char *out, unsigned value)
{
    if (value >= 100U)
        *out++ = '0' + value / 100U;
    if (value >= 10U)
        *out++ = '0' + (value / 10U) % 10U;
    *out++ = '0' + value % 10U;
    return out;
}

static bool format_curve(const profile_t *profile, unsigned slot)
{
    uint16_t ends[PROFILE_MAX_STEPS];
    unsigned end = 0, seconds = 0;
    if (profile->kind == PROFILE_STEPS) {
        for (unsigned i = 0; i < profile->count; ++i) {
            seconds += profile->values[2U * i + 1U];
            unsigned rounded = (seconds + 5U) / 10U;
            end = rounded > end ? rounded : end + 1U;
            ends[i] = end;
        }
        if (seconds > 470U || end >= PROFILE_MAX_VALUES)
            return false;
    }

    /* 48 three-digit points, 47 commas and the prefix fit in LINE_LIMIT. */
    char *out = line + snprintf(line, sizeof line, "import profile %u ", slot);
    unsigned step = 0, start = 0, from = PROFILE_AMBIENT_C_X10;
    for (unsigned k = 0; k < PROFILE_MAX_VALUES; ++k) {
        unsigned value = 0;
        if (profile->kind == PROFILE_CURVE) {
            if (k < profile->count)
                value = profile->values[k];
        } else if (k <= end) {
            unsigned to = profile->values[2U * step];
            unsigned width = ends[step] - start;
            unsigned elapsed = k - start;
            unsigned numerator = from * (width - elapsed) + to * elapsed;
            value = (numerator + 5U * width) / (10U * width);
            if (k == ends[step]) {
                ++step;
                start = k;
                from = to;
            }
        }
        out = append_degrees(out, value);
        *out++ = k + 1U == PROFILE_MAX_VALUES ? '\n' : ',';
    }
    *out = '\0';
    return true;
}

static void format_steps(const profile_t *profile, unsigned slot)
{
    unsigned used = snprintf(line, sizeof line, "import steps %u ", slot);
    for (unsigned i = 0; i < profile->count; ++i) {
        unsigned target = profile->values[2U * i];
        used += snprintf(line + used, sizeof line - used, "%u.%u/%u%c",
                         target / 10U, target % 10U, (unsigned)profile->values[2U * i + 1U],
                         i + 1U == profile->count ? '\n' : ',');
    }
}

static void format_profile(const profile_t *profile, unsigned index)
{
    if (!index) {
        snprintf(line, sizeof line, "# profile %s %s\n", profile->name,
                 profile->kind == PROFILE_CURVE ? "CURVE" : "STEPS");
    } else if (profile->kind == PROFILE_CURVE) {
        snprintf(line, sizeof line, "# point %u s %u C\n",
                 (index - 1U) * (PROFILE_CURVE_INTERVAL_MS / 1000U),
                 (unsigned)profile->values[index - 1U]);
    } else {
        profile_step_t step = profiles_segment(profile, index - 1U);
        char target[8];
        fixed(target, step.target_c_x10, 1U);
        snprintf(line, sizeof line, "# step %u %s C %lu s\n",
                 index, target, (unsigned long)(step.duration_ms / 1000U));
    }
}

static void format_setting(unsigned index)
{
    char value[8], min[8], max[8];
    unsigned decimals = serial_settings[index].decimals;
    fixed(value, serial_settings[index].get(&snapshot.settings), decimals);
    fixed(min, serial_settings[index].min, decimals);
    fixed(max, serial_settings[index].max, decimals);
    snprintf(line, sizeof line, "# %u %s %s (%s..%s)\n", serial_settings[index].id,
             serial_settings[index].name, value, min, max);
}

static bool prepare_line(void)
{
    switch (reply) {
    case PROFILES:
        if (next_line == PROFILE_ID_COUNT)
            return false;
        snprintf(line, sizeof line, "# %u %s\n", next_line, profiles_get_by_id(next_line)->name);
        return true;
    case SETTINGS:
        if (next_line == sizeof serial_settings / sizeof serial_settings[0])
            return false;
        format_setting(next_line);
        return true;
    case DUMP:
        if (next_line > snapshot.slots[0].count)
            return false;
        format_profile(&snapshot.slots[0], next_line);
        return true;
    case EXPORT:
        if (next_line)
            return false;
        if (format_curve(&snapshot.slots[0], export_slot))
            return true;
        reply_end = "# error: longer than 470 s, use backup\n";
        return false;
    case BACKUP: {
        unsigned slot = next_line / 2U + 1U;
        if (slot > PROFILE_CUSTOM_SLOTS)
            return false;
        const profile_t *profile = &snapshot.slots[slot - 1U];
        if (next_line % 2U)
            snprintf(line, sizeof line, "name profile %u %s\n", slot, profile->name);
        else if (profile->kind == PROFILE_CURVE)
            format_curve(profile, slot);
        else
            format_steps(profile, slot);
        return true;
    }
    case ONE_LINE:
    case EEPROM:
    case NO_DATA:
        return false;
    }
    return false;
}

static void profile_command(const char *id_text, bool exporting)
{
    unsigned id = 0;
    if (*id_text) {
        for (; *id_text >= '0' && *id_text <= '9'; ++id_text) {
            id = id * 10U + (unsigned)(*id_text - '0');
            if (id >= PROFILE_ID_COUNT) {
                reply_end = "# error: invalid profile id\n";
                return;
            }
        }
        if (*id_text == '\0') {
            snapshot.slots[0] = *profiles_get_by_id(id);
            export_slot = id < PROFILE_BUILTIN_COUNT ? 1U : id - PROFILE_BUILTIN_COUNT + 1U;
            reply = exporting ? EXPORT : DUMP;
            return;
        }
    }
    reply_end = "# error: invalid profile id\n";
}

static void dispatch(void)
{
    next_line = 0;
    prepared = false;
    reply_end = "# ok\n";
    if (line_state == LINE_DAMAGED) {
        reply_end = "# error: damaged line\n";
        return;
    }
    if (line_state == LINE_LONG) {
        reply_end = "# error: line too long\n";
        return;
    }

    line[length] = '\0';
    if (!strcmp(line, "help") || !strcmp(line, "?")) {
        reply_data = help;
    } else if (!strcmp(line, "about")) {
        strcpy(line, "# T-962 V2 firmware 0.4 commit " FW_COMMIT "\n");
        reply = ONE_LINE;
        prepared = true;
    } else if (!strcmp(line, "values")) {
        format_values();
        reply = ONE_LINE;
        prepared = true;
    } else if (!strcmp(line, "quiet")) {
        strcpy(line, serial_log_toggle_quiet() ? "# quiet on\n" : "# quiet off\n");
        reply = ONE_LINE;
        prepared = true;
    } else if (!strcmp(line, "list profiles")) {
        reply = PROFILES;
    } else if (!strcmp(line, "list settings")) {
        snapshot.settings = *settings_get();
        reply = SETTINGS;
    } else if (!strncmp(line, "dump profile ", sizeof "dump profile " - 1U)) {
        profile_command(line + sizeof "dump profile " - 1U, false);
    } else if (!strncmp(line, "export profile ", sizeof "export profile " - 1U)) {
        profile_command(line + sizeof "export profile " - 1U, true);
    } else if (!strcmp(line, "backup")) {
        for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
            snapshot.slots[i] = *profiles_get_by_id(PROFILE_BUILTIN_COUNT + i);
        reply = BACKUP;
    } else if (!strcmp(line, "eeprom dump")) {
        if (running())
            reply_end = "# error: running\n";
        else
            reply = EEPROM;
    } else {
        reply_end = "# error: unknown command\n";
    }
}

bool commands_eeprom_active(void)
{
    return reply == EEPROM;
}

void commands_task(bool eeprom_time)
{
    if (reply_end) {
        if (reply == EEPROM && next_line < STORAGE_EEPROM_TOTAL_SIZE_BYTES) {
            if (running()) {
                reply_end = "# error: running\n";
                next_line = STORAGE_EEPROM_TOTAL_SIZE_BYTES;
            } else if (eeprom_time) {
                serial_dump_result_t result = serial_log_dump_chunk(next_line, true);
                if (result == SERIAL_DUMP_SENT)
                    next_line += STORAGE_DUMP_CHUNK_BYTES;
                else if (result == SERIAL_DUMP_FAILED) {
                    reply = NO_DATA;
                    reply_end = NULL;
                }
            }
            return;
        }
        if (reply_data && *reply_data) {
            if (serial_log_reply_line(*reply_data))
                ++reply_data;
            return;
        }
        if (!prepared)
            prepared = prepare_line();
        if (prepared) {
            if (serial_log_reply_line(line)) {
                ++next_line;
                prepared = false;
            }
        } else if (serial_log_reply_line(reply_end)) {
            reply_data = NULL;
            reply_end = NULL;
            reply = NO_DATA;
        }
        return;
    }

    for (unsigned pending = serial_rx_pending(); pending; --pending) {
        uint8_t byte = serial_rx_read();
        if (byte == '\r' || byte == '\n') {
            prior_end = seen_end;
            seen_end = true;
            if (!length && line_state == LINE_OK)
                continue;
            dispatch();
            length = 0;
            line_state = LINE_OK;
            return;
        }
        if (byte < 0x20U || byte > 0x7EU)
            line_state = LINE_DAMAGED;
        else if (line_state == LINE_OK) {
            if (length == LINE_LIMIT)
                line_state = LINE_LONG;
            else
                line[length++] = (char)byte;
        }
    }
}
