#include "commands.h"
#include "app.h"
#include "control.h"
#include "faults.h"
#include "heat_model.h"
#include "serial_log.h"
#include "temps.h"
#include "tune.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>

#ifndef FW_COMMIT
#define FW_COMMIT "unknown"
#endif
#define FW_VERSION "v1.0 RC"

const char commands_version[] = FW_VERSION;
const char commands_commit[] = FW_COMMIT;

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
    "# tune\n",
    "# bake <C> [seconds]\n",
    "# stop\n",
    "# quiet\n",
    "# setting <id> <value>\n",
    "# dump profile <id>\n",
    "# export profile <id>\n",
    "# import profile <slot> t,t,...\n",
    "# import steps <slot> t/s,t/s,...\n",
    "# name profile <slot> <text>\n",
    "# model [default | <element s> <probe s> <rate C/s> <loss /s> <convected>]\n",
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
    X(12, "right gain", 3, 800, 1200, right_gain_x1000, settings_set_right_calibration(value, settings_get()->right_offset_c_x10)) \
    X(13, "finish beep 0.1 s, 0 default, 201-250 tune, 251 off", 0, 0, SETTINGS_BEEP_OFF, finish_beep, settings_set_finish_beep(value)) \
    X(14, "unified offset C", 1, -SETTINGS_UNIFIED_OFFSET_MAX_C_X10, SETTINGS_UNIFIED_OFFSET_MAX_C_X10, unified_offset_c_x10, settings_set_unified_offset_c_x10(value))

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
static enum { NO_DATA, ONE_LINE, PROFILES, SETTINGS, DUMP, EXPORT, BACKUP, EEPROM, TUNE } reply;
static unsigned next_line, export_slot;
typedef enum { WRITE_NONE, WRITE_SELECT, WRITE_SETTING, WRITE_SLOT, WRITE_MODEL } write_kind_t;
static write_kind_t write_kind;
static bool write_name;
static unsigned write_id, write_attempts;
static int16_t write_value;
static uint32_t write_model[HEAT_CONSTANTS];

#define WRITE_ATTEMPTS 32U
static bool prepared;
typedef struct {
    unsigned length;
    enum { LINE_OK, LINE_LONG, LINE_DAMAGED } state;
} line_reader_t;
static line_reader_t reader;
static bool seen_end, prior_end;
static const char *const *reply_data;
static const char *reply_end;

void commands_init(void)
{
    write_kind = WRITE_NONE;
    reader = (line_reader_t){0};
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

static bool line_byte(uint8_t byte)
{
    if (byte == '\r' || byte == '\n')
        return true;
    if (byte < 0x20U || byte > 0x7EU)
        reader.state = LINE_DAMAGED;
    else if (reader.state == LINE_OK) {
        if (reader.length == LINE_LIMIT)
            reader.state = LINE_LONG;
        else
            ++reader.length;
    }
    return false;
}

void commands_apply_stop(void)
{
    if (serial_rx_take_stop() && supervisor_stop()->cause == STOP_NONE && running()) {
        bool reflow = profiles_get_status()->active;
        if (reflow)
            app_abort_profile();
        else
            app_stop_hold(HAL_GetTick());
        ui_serial_run_changed(reflow, false);
    }
}

/* A millionth count as a decimal. */
static void millionths(char out[16], uint32_t value)
{
    snprintf(out, 16, "%lu.%06lu", (unsigned long)(value / 1000000U), (unsigned long)(value % 1000000U));
}

void commands_format_model(char *out, size_t size, const char *prefix, const uint32_t *model, const char *suffix)
{
    char value[HEAT_CONSTANTS][16];

    for (unsigned i = 0U; i < HEAT_CONSTANTS; ++i)
        millionths(value[i], model[i]);
    snprintf(out, size, "%s model element %s probe %s rate %s loss %s convected %s%s",
             prefix, value[0], value[1], value[2], value[3], value[4], suffix);
}

static void format_model(void)
{
    const uint32_t *model = settings_get_heat_model();
    bool stored = memcmp(model, settings_default_heat_model(), HEAT_CONSTANTS * sizeof *model) != 0;

    commands_format_model(line, sizeof line, "#", model, stored ? " stored\n" : " default\n");
}

/* Five decimals with up to six places each, one space apart. */
static bool parse_model(const char *p, uint32_t out[HEAT_CONSTANTS])
{
    for (unsigned i = 0U; i < HEAT_CONSTANTS; ++i) {
        if (i && *p++ != ' ')
            return false;
        if (*p < '0' || *p > '9')
            return false;
        uint32_t whole = 0U, part = 0U, place = 1000000U;
        do {
            whole = whole * 10U + (uint32_t)(*p++ - '0');
            if (whole > 1000U)
                return false;
        } while (*p >= '0' && *p <= '9');
        if (*p == '.') {
            ++p;
            if (*p < '0' || *p > '9')
                return false;
            do {
                if (place == 1U)
                    return false;
                place /= 10U;
                part += (uint32_t)(*p++ - '0') * place;
            } while (*p >= '0' && *p <= '9');
        }
        out[i] = whole * 1000000U + part;
    }
    return *p == '\0' && settings_heat_model_valid(out);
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

    int16_t mean = (int16_t)((temps->left_c_x10 + temps->right_c_x10) / 2);
    reading(left, left_ok, app_shown_side_c_x10(temps->left_c_x10, mean));
    reading(right, right_ok, app_shown_side_c_x10(temps->right_c_x10, mean));
    reading(actual, left_ok && right_ok, temps_board_c_x10(temps->oven_avg_c_x10));
    reading(cj, temps->cj_valid, temps->cj_c_x10);
    fixed(set, profile->active ? temps_board_setpoint_c_x10(profile->current_target_c_x10) :
               bake ? control_hold_shown_c_x10() : 0, 1U);
    const supervisor_still_t *still = supervisor_still();
    int drift = (int)(heat_model_state()->drift * 100.0f); /* Hundredths of a degree per second. */
    unsigned drift_size = (unsigned)(drift < 0 ? -drift : drift);
    snprintf(line, sizeof line,
             "# left %s right %s actual %s cold junction %s set %s heat %u fan %u power %u drift %s%u.%02u "
             "unchanged %lu.%lu heated %lu.%lu mode %s stop %s%s%s\n",
             left, right, actual, cj, set,
             HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin ? 255U : 0U,
             FAN_CTRL_GPIO_Port->ODR & FAN_CTRL_Pin ? 255U : 0U,
             control_get_status()->heat_duty_percent,
             drift < 0 ? "-" : "", drift_size / 100U, drift_size % 100U,
             (unsigned long)(still->longest_ms / 1000U), (unsigned long)(still->longest_ms / 100U % 10U),
             (unsigned long)(still->most_heat_ms / 1000U), (unsigned long)(still->most_heat_ms / 100U % 10U),
             profile->active ? "REFLOW" : app->tuning ? "TUNE" : bake ? "BAKE" : "STANDBY",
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
            /* Leave one point for each remaining step. */
            unsigned last = PROFILE_MAX_VALUES - profile->count + i;
            if (rounded > last)
                rounded = last;
            end = rounded > end ? rounded : end + 1U;
            ends[i] = end;
        }
        if (seconds > 470U)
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

static void format_setting(unsigned index, const settings_data_t *settings, bool range)
{
    char value[8], min[8], max[8];
    unsigned decimals = serial_settings[index].decimals;
    fixed(value, serial_settings[index].get(settings), decimals);
    if (!range) {
        snprintf(line, sizeof line, "# %u %s %s\n", serial_settings[index].id,
                 serial_settings[index].name, value);
        return;
    }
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
        format_setting(next_line, &snapshot.settings, true);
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
    case TUNE:
        return tune_report(line, sizeof line);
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

/* Parse in the row's integer units. Leave delimiters to the caller. */
static bool parse_number(const char **cursor, unsigned decimals, int min, int max, int16_t *out)
{
    const char *p = *cursor;
    bool negative = min < 0 && *p == '-';
    p += negative;
    if (*p < '0' || *p > '9')
        return false;

    int value = 0;
    do {
        value = value * 10 + (*p++ - '0');
        if (value > INT16_MAX)
            return false;
    } while (*p >= '0' && *p <= '9');

    if (decimals && *p == '.') {
        ++p;
        if (*p < '0' || *p > '9')
            return false;
        do {
            value = value * 10 + (*p++ - '0');
            --decimals;
            if (value > INT16_MAX)
                return false;
        } while (decimals && *p >= '0' && *p <= '9');
    }
    while (decimals--) {
        value *= 10;
        if (value > INT16_MAX)
            return false;
    }

    if (negative)
        value = -value;
    if (value < min || value > max)
        return false;
    *out = value;
    *cursor = p;
    return true;
}

static bool parse_profile_data(const char *p, profile_t *profile, bool steps)
{
    unsigned count = 0, used = 0;
    memset(profile->values, 0, sizeof profile->values);
    do {
        int16_t temp, seconds;
        if (count == (steps ? PROFILE_MAX_STEPS : PROFILE_MAX_VALUES) ||
            !parse_number(&p, steps, steps ? 300 : 0, steps ? 2600 : 260, &temp))
            return false;
        if (steps) {
            if (*p++ != '/' || !parse_number(&p, 0, 5, PROFILE_MAX_STEP_SECONDS, &seconds))
                return false;
            profile->values[count * 2U] = temp;
            profile->values[count * 2U + 1U] = seconds;
            ++used;
        } else if (temp) {
            if (count != used)
                return false;
            profile->values[used++] = temp;
        }
        ++count;
        if (*p != ',')
            break;
        ++p;
    } while (true);

    if (*p || used < (steps ? 1U : 2U))
        return false;
    profile->kind = steps ? PROFILE_STEPS : PROFILE_CURVE;
    profile->count = used;
    return true;
}

static void prepare_write(write_kind_t kind, unsigned id)
{
    write_kind = kind;
    write_id = id;
    write_attempts = 0;
}

static bool slot_command(const char *p, bool steps, bool name)
{
    int16_t slot;
    if (!parse_number(&p, 0, 1, PROFILE_CUSTOM_SLOTS, &slot) || *p++ != ' ')
        return false;
    unsigned id = PROFILE_BUILTIN_COUNT + slot - 1U;
    profile_t *profile = &snapshot.slots[0];
    if (name) {
        size_t bytes = strlen(p);
        if (!bytes || bytes > PROFILE_NAME_LENGTH)
            return false;
        memset(profile->name, 0, sizeof profile->name);
        memcpy(profile->name, p, bytes);
    } else if (!parse_profile_data(p, profile, steps)) {
        return false;
    }
    prepare_write(WRITE_SLOT, id);
    /* Copy the untouched fields at each attempt, after any oven interaction. */
    write_name = name;
    return true;
}

static const char *write_refusal(void)
{
    if (running() || profiles_get_status()->paused || (HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin))
        return "# error: running\n";
    if (ui_editing())
        return "# error: editing\n";
    if (supervisor_stop()->cause != STOP_NONE)
        return "# error: not saved\n";
    return NULL;
}

/* What a reply adds when a target asked for is over what a setpoint can reach; otherwise nothing. */
static const char *limit_note(int16_t asked_c_x10)
{
    static char note[24];
    if (!temps_setpoint_limited(asked_c_x10))
        return "";
    char max[8];
    fixed(max, temps_board_max_c_x10(), 1U);
    snprintf(note, sizeof note, ", limited to %s C", max);
    return note;
}

static const char *profile_limit_note(void)
{
    return limit_note(profiles_get_highest_target_c_x10(profiles_get_profile()));
}

static storage_save_result_t save_change(void)
{
    unsigned selected = settings_get_last_profile_id();
    if (write_kind == WRITE_SLOT) {
        profile_t *profile = &snapshot.slots[0];
        const profile_t *old = profiles_get_by_id(write_id);
        if (write_name) {
            profile->kind = old->kind;
            profile->count = old->count;
            memcpy(profile->values, old->values, sizeof profile->values);
        } else {
            memcpy(profile->name, old->name, sizeof profile->name);
        }
        bool changed = memcmp(old, profile, sizeof *profile) != 0;
        storage_save_result_t result = profiles_replace_slot(write_id - PROFILE_BUILTIN_COUNT, profile);
        if (result != STORAGE_SAVE_FAILED && changed) {
            if (write_id == selected)
                app_refresh_settings_display();
            ui_serial_profile_changed(write_id, false, write_id == selected);
        }
        return result;
    }

    if (write_kind == WRITE_MODEL) {
        storage_save_result_t result = app_save_heat_model(write_model);
        if (result != STORAGE_SAVE_FAILED) {
            format_model();
            reply = ONE_LINE;
            prepared = true;
        }
        return result;
    }

    settings_data_t old = *settings_get();
    if (write_kind == WRITE_SELECT)
        settings_set_last_profile_id(write_id);
    else
        serial_settings[write_id].set(write_value);
    storage_save_result_t result = settings_save();
    if (result == STORAGE_SAVE_FAILED) {
        settings_restore(&old);
    } else if (write_kind == WRITE_SELECT) {
        if (write_id != selected) {
            profiles_select_id(write_id);
            app_refresh_settings_display();
        }
        ui_serial_profile_changed(write_id, true, write_id != selected);
        snprintf(line, sizeof line, "Selected profile %u: %s%s\n",
                 write_id, profiles_get_profile()->name, profile_limit_note());
        reply = ONE_LINE;
        prepared = true;
    } else {
        /* A probe's offset or gain (ids 9 to 12) set by hand: a fit still running must not replace it, and was not
         * begun with it. No write is taken during a run, so only a fit is dropped. */
        if (write_id >= 9U && write_id <= 12U)
            tune_cancel();
        if (memcmp(settings_get(), &old, sizeof old) != 0) {
            app_refresh_settings_display();
            ui_serial_settings_changed();
        }
        format_setting(write_id, settings_get(), false);
        reply = ONE_LINE;
        prepared = true;
    }
    return result;
}

static void attempt_write(uint32_t flash_deadline)
{
    const char *refusal = write_refusal();
    if (refusal) {
        reply_end = refusal;
    } else {
        bool ready = storage_serial_save_begin(flash_deadline, write_kind == WRITE_SLOT);
        bool saved = ready && save_change() != STORAGE_SAVE_FAILED;
        bool late = storage_serial_save_end();
        if (!saved) {
            if (late && ++write_attempts < WRITE_ATTEMPTS)
                return;
            reply_end = "# error: not saved\n";
        }
    }
    write_kind = WRITE_NONE;
}

static unsigned parse_whole(const char **cursor, unsigned max)
{
    const char *p = *cursor;
    unsigned value = 0;
    while (*p >= '0' && *p <= '9') {
        value = value * 10U + (unsigned)(*p++ - '0');
        if (value > max)
            return 0;
    }
    *cursor = p;
    return value;
}

typedef enum { START_BAKE, START_REFLOW, START_TUNE } start_t;

static const char *const start_errors[] = {
    [APP_START_STOPPED] = "# error: stopped\n",
    [APP_START_RUNNING] = "# error: running\n",
    [APP_START_CJ_INVALID] = "# error: invalid cold junction\n",
    [APP_START_CJ_HOT] = "# error: cold junction too hot\n",
    [APP_START_LEFT_PROBE] = "# error: invalid left probe\n",
    [APP_START_RIGHT_PROBE] = "# error: invalid right probe\n",
    [APP_START_TOO_HOT] = "# error: too hot\n",
};

static void start_command(start_t start)
{
    bool reflow = start == START_REFLOW;
    unsigned target = 0, seconds = 0;
    if (start == START_BAKE) {
        const char *p = line + 5U;
        target = parse_whole(&p, 260U);
        bool timed = *p == ' ';
        if (timed) {
            ++p;
            seconds = parse_whole(&p, 43200U);
        }
        if (target < 30U || *p || (timed && !seconds)) {
            reply_end = "# error: invalid bake\n";
            return;
        }
    }

    const supervisor_stop_t *stop = supervisor_stop();
    if (serial_rx_start_blocked())
        reply_end = "# error: stopped\n";
    else if (stop->cause != STOP_NONE) {
        snprintf(line, sizeof line, "# error: stop %s %s\n",
                 stop_cause_name(stop->cause), stop_side_name(stop->side));
        reply_end = line;
    } else if (running() || (HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin))
        reply_end = "# error: running\n";
    else if (ui_editing())
        reply_end = "# error: editing\n";
    else if (!commands_heat_start_allowed())
        reply_end = "# error: first line\n";
    else {
        uint32_t now = HAL_GetTick();
        /* Auto-tune starts by the rule the panel uses, which refuses a bad probe itself. */
        app_refusal_t why = start == START_TUNE ? app_start_tune(now) : app_sensor_refusal();
        if (why != APP_START_OK) {
            reply_end = start_errors[why];
            return;
        }
        if (start == START_TUNE) {
            strcpy(line, "# tune\n");
        } else if (reflow) {
            app_start_profile(now);
            snprintf(line, sizeof line, "# reflow %s%s\n", profiles_get_profile()->name, profile_limit_note());
        } else {
            app_start_hold(now, target * 10U, seconds * 1000U);
            if (seconds)
                snprintf(line, sizeof line, "# bake %u C %u s%s\n", target, seconds, limit_note(target * 10U));
            else
                snprintf(line, sizeof line, "# bake %u C no timer%s\n", target, limit_note(target * 10U));
        }
        reply = ONE_LINE;
        prepared = true;
        ui_serial_run_changed(reflow, true);
    }
}

static void dispatch(void)
{
    next_line = 0;
    prepared = false;
    reply_end = "# ok\n";
    if (reader.state == LINE_DAMAGED) {
        reply_end = "# error: damaged line\n";
        return;
    }
    if (reader.state == LINE_LONG) {
        reply_end = "# error: line too long\n";
        return;
    }

    line[reader.length] = '\0';
    if (!strcmp(line, "help") || !strcmp(line, "?")) {
        reply_data = help;
    } else if (!strcmp(line, "about")) {
        strcpy(line, "# T-962 V2 firmware " FW_VERSION " commit " FW_COMMIT "\n");
        reply = ONE_LINE;
        prepared = true;
    } else if (!strcmp(line, "values")) {
        format_values();
        reply = ONE_LINE;
        prepared = true;
    } else if (!strcmp(line, "model")) {
        format_model();
        reply = ONE_LINE;
        prepared = true;
    } else if (!strcmp(line, "model default")) {
        memcpy(write_model, settings_default_heat_model(), sizeof write_model);
        prepare_write(WRITE_MODEL, 0U);
    } else if (!strncmp(line, "model ", 6U)) {
        if (parse_model(line + 6U, write_model))
            prepare_write(WRITE_MODEL, 0U);
        else
            reply_end = "# error: invalid model\n";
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
    } else if (!strncmp(line, "select profile ", 15U)) {
        const char *p = line + 15U;
        int16_t id;
        if (parse_number(&p, 0, 0, PROFILE_ID_COUNT - 1U, &id) && !*p)
            prepare_write(WRITE_SELECT, id);
        else
            reply_end = "# error: invalid profile id\n";
    } else if (!strncmp(line, "setting ", 8U)) {
        const char *p = line + 8U;
        int16_t id;
        if (parse_number(&p, 0, 0, sizeof serial_settings / sizeof serial_settings[0] - 1U, &id) &&
            *p++ == ' ' && parse_number(&p, serial_settings[id].decimals,
                                        serial_settings[id].min, serial_settings[id].max, &write_value) && !*p)
            prepare_write(WRITE_SETTING, id);
        else
            reply_end = "# error: invalid setting\n";
    } else if (!strncmp(line, "import profile ", 15U) ||
               !strncmp(line, "import steps ", 13U) ||
               !strncmp(line, "name profile ", 13U)) {
        bool steps = line[7] == 's';
        bool name = line[0] == 'n';
        if (!slot_command(line + (steps || name ? 13U : 15U), steps, name))
            reply_end = "# error: invalid slot data\n";
    } else if (!strcmp(line, "reflow")) {
        start_command(START_REFLOW);
    } else if (!strcmp(line, "tune")) {
        start_command(START_TUNE);
    } else if (!strncmp(line, "bake ", 5U)) {
        start_command(START_BAKE);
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

void commands_task(bool eeprom_time, uint32_t flash_deadline)
{
    serial_rx_retire_stop_fence();
    if (write_kind != WRITE_NONE) {
        attempt_write(flash_deadline);
        return;
    }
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

    /* The report of a finished fit goes out when no command is being read or answered. */
    if (tune_report_pending() && !serial_rx_pending() && !reader.length && reader.state == LINE_OK) {
        reply = TUNE;
        next_line = 0;
        prepared = false;
        reply_end = "# ok\n";
        return;
    }

    for (unsigned pending = serial_rx_pending(); pending; --pending) {
        uint8_t byte = serial_rx_read();
        unsigned at = reader.length;
        if (byte == SERIAL_RX_STOP_END || byte == SERIAL_RX_CANCEL_END) {
            reader = (line_reader_t){0};
            seen_end = true;
            if (byte == SERIAL_RX_CANCEL_END)
                continue;
            prepared = false;
            reply_end = "# ok\n";
            return;
        }
        if (line_byte(byte)) {
            prior_end = seen_end;
            seen_end = true;
            if (!reader.length && reader.state == LINE_OK)
                continue;
            dispatch();
            if (write_kind != WRITE_NONE) {
                const char *refusal = write_refusal();
                if (refusal) {
                    reply_end = refusal;
                    write_kind = WRITE_NONE;
                }
            }
            reader = (line_reader_t){0};
            return;
        }
        if (reader.length != at)
            line[at] = (char)byte;
    }
}
