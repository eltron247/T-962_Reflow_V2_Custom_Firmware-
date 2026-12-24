/* Every screen, cursor and edit state the three buttons can reach, and every way of pressing them there: heat starts
 * only from RUN on MAIN MENU, START on BAKE/MANUAL MODE, START on AUTO TUNE and RESUME, on a fresh OK past its guard.
 *
 * Then, in each of those states, everything that can change the screen without a key, with and without a press under
 * way as it lands: the press never acts on the new screen.
 *
 * The UI's own state says which screen and cursor is up, so this test includes ui.c and is linked without it. Each
 * state is left by forking, so that every action starts from exactly that state; the walk is depth first and one
 * process runs at a time, so it is deterministic. */
#include "../Src/ui.c"
#include "test.h"
#include "screen.h"
#include "plant.h"
#include "tune_ovens.h"
#include <sys/mman.h>

enum {
    TAP_UP, TAP_DOWN, HOLD_UP, HOLD_DOWN, TAP_OK, HOLD_OK, DOUBLE_OK,
    CHORD, OK_WHILE_UP, OK_WHILE_DOWN, OK_WITH_BOTH, OK_THEN_UP, OK_THEN_DOWN,
    LATCH_STOP, FINISH_RUN, PAUSE_GOES, FINISH_TUNE, FINISH_FIT, ACTION_COUNT
};

static const char *const action_names[ACTION_COUNT] = {
    "UP", "DOWN", "hold UP", "hold DOWN", "OK", "hold OK", "OK twice",
    "UP+DOWN", "OK with UP held", "OK with DOWN held", "OK with UP and DOWN held", "OK then UP", "OK then DOWN",
    "cold junction fails", "the run finishes", "PAUSE is no longer offered", "the tuning run finishes",
    "the fit finishes"
};

/* The four places heat may start from on the panel, and a serial command. */
typedef enum { NOWHERE, FROM_RUN, FROM_START, FROM_RESUME, FROM_TUNE, FROM_SERIAL, SPOT_COUNT } spot_t;

/* What changes the screen with no key. */
typedef enum {
    EV_STOP, EV_REFLOW, EV_BAKE, EV_TUNE, EV_SERIAL_STOP, EV_UNITS, EV_GRAPH, EV_SELECT, EV_RUN_END, EV_TUNE_END,
    EV_FIT_END, EV_MODEL, EVENT_COUNT
} event_t;

static const char *const event_names[EVENT_COUNT] = {
    "latched stop", "serial reflow", "serial bake", "serial tune", "serial stop", "serial units",
    "serial graph scale", "serial profile choice", "the run ends", "the tuning run ends", "the fit ends",
    "serial model"
};

typedef struct {
    uint64_t key;
    uint8_t select_id, last_id, stop, active, paused, holding;
    settings_data_t settings;
    uint32_t model[HEAT_CONSTANTS];
} seen_t;

#define MAX_STATES 4096U

typedef struct {
    unsigned states, starts[SPOT_COUNT];
    unsigned pages, setup_rows, setup_edits, editor_fields, editor_entered, run_items, run_edits, profile_items;
    unsigned stops;
    unsigned tune_items, tune_views, model_items;
    unsigned changed[EVENT_COUNT]; /* States where this event changed the screen. */
    unsigned paused_stops; /* Runs of a stop arriving while a profile was paused. */
    /* What the event alone did, for the runs with a press under way to match. */
    seen_t alone;
    unsigned change_pass;
    uint64_t keys[MAX_STATES];
} walk_t;

static walk_t *walk;
static uint8_t path[MAX_STATES];
static unsigned path_length;
static spot_t permit; /* Where a heat start may come from now. */
static bool was_heating;

static bool heating(void)
{
    return (profiles_get_status()->active && !profiles_get_status()->paused) || control_get_status()->enabled;
}

static const char *now_event, *now_key;

static void print_path(void)
{
    fprintf(stderr, "path:");
    for (unsigned i = 0; i < path_length; ++i)
        fprintf(stderr, " %s,", action_names[path[i]]);
    if (now_event != NULL)
        fprintf(stderr, " then %s with %s under way", now_event, now_key);
    fprintf(stderr, "\n");
}

#define EXPECT(expr) do { if (!(expr)) { print_path(); CHECK(expr); } } while (0)

static int oven_overshoot_c_x10; /* Above what is asked. */

/* An oven that follows what it is asked, so that runs go on to their end. */
static void oven(void)
{
    int c_x10 = 250;
    if (profiles_get_status()->active)
        c_x10 = profiles_get_status()->current_target_c_x10;
    else if (control_get_status()->enabled)
        c_x10 = settings_get()->hold_target_c_x10;
    if (c_x10 < 250)
        c_x10 = 250;
    c_x10 += oven_overshoot_c_x10;
    /* A working probe's code flickers, and a heating run stops on one that holds still. Idle it holds still here,
     * so that a screen can be compared with a fresh drawing of it. */
    host_adc_flicker = profiles_get_status()->active || control_get_status()->enabled;
    host_adc[0] = host_adc[2] = (uint16_t)(((c_x10 - 250) * 1000 / 1814 * 4095 + 3299) / 3300);
}

static void pass(void)
{
    oven();
    host_tick += 10U;
    app_task(host_tick);
    bool now = heating();
    if (now && !was_heating) {
        EXPECT(permit != NOWHERE);
        ++walk->starts[permit];
        permit = NOWHERE; /* One start for one permission. */
    }
    was_heating = now;
    while (host_usart_step() >= 0) { /* Serial replies and rows are not looked at. */
    }
}

static void passes(unsigned ms)
{
    for (unsigned i = 0; i < ms / 10U; ++i)
        pass();
}

/* The walk's own oven cannot take a tuning run to its end; a simulated one does, a control cycle at a time. */
static plant_t tuned;

static void start_tuning_oven(void)
{
    plant_reset(&tuned, &OVENS[23], 1.0f, 1.0f);
    tuned.view = &VIEWS[12];
    plant_sample(&tuned);
}

static void tuning_cycle(void)
{
    plant_cycle(&tuned);
    was_heating = heating();
    while (host_usart_step() >= 0) {
    }
}

/* Back to the walk's oven, at rest. */
static void end_tuning_oven(void)
{
    host_adc[6] = 1992;
    oven();
}

static bool fit_waits(void)
{
    return tune_fitting() && !control_get_status()->enabled && !profiles_get_status()->active &&
           g_ui.edit_mode == UI_EDIT_NONE && supervisor_stop()->cause == STOP_NONE;
}

static void keys(uint16_t pins, bool down)
{
    if (down)
        GPIOB->IDR &= ~pins;
    else
        GPIOB->IDR |= pins;
    passes(40U);
}

/* The screen and cursor a heat start may come from, as they are now. */
static spot_t spot(void)
{
    if (supervisor_stop()->cause != STOP_NONE || g_ui.edit_mode != UI_EDIT_NONE)
        return NOWHERE;
    if (g_ui.page == UI_PAGE_HOME && g_ui.menu_item == UI_MENU_RUN)
        return FROM_RUN;
    if (g_ui.page == UI_PAGE_RUN && g_ui.run_item == UI_RUN_ITEM_START && !control_get_status()->enabled)
        return FROM_START;
    if (g_ui.page == UI_PAGE_PROFILE_STATUS && g_ui.profile_item == UI_PROFILE_ITEM_PAUSE &&
        profiles_get_status()->paused)
        return FROM_RESUME;
    if (g_ui.page == UI_PAGE_TUNE && g_ui.tune_view == UI_TUNE_READY && g_ui.tune_item == UI_TUNE_START)
        return FROM_TUNE;
    return NOWHERE;
}

static void press_ok(spot_t allowed)
{
    permit = allowed;
    keys(OK_START_Pin, true);
    keys(OK_START_Pin, false);
    permit = NOWHERE;
}

static void perform(unsigned action)
{
    passes(1500U); /* Past every guard. The start screen is still up after one of these, not after two. */
    spot_t here = spot();
    switch (action) {
    case TAP_UP: keys(UP_Pin, true); keys(UP_Pin, false); break;
    case TAP_DOWN: keys(DOWN_Pin, true); keys(DOWN_Pin, false); break;
    case HOLD_UP: keys(UP_Pin, true); passes(2500U); keys(UP_Pin, false); break;
    case HOLD_DOWN: keys(DOWN_Pin, true); passes(2500U); keys(DOWN_Pin, false); break;
    case TAP_OK: press_ok(here); break;
    case HOLD_OK:
        permit = here;
        keys(OK_START_Pin, true);
        passes(3000U);
        keys(OK_START_Pin, false);
        break;
    case DOUBLE_OK:
        press_ok(here);
        press_ok(NOWHERE);
        break;
    case CHORD: keys(UP_Pin | DOWN_Pin, true); passes(2000U); keys(UP_Pin | DOWN_Pin, false); break;
    case OK_WHILE_UP:
    case OK_WHILE_DOWN:
    case OK_WITH_BOTH: {
        uint16_t nav = action == OK_WHILE_UP ? UP_Pin : action == OK_WHILE_DOWN ? DOWN_Pin : UP_Pin | DOWN_Pin;
        keys(nav, true);
        passes(700U); /* Into its repeats. */
        keys(OK_START_Pin, true);
        passes(700U);
        keys(OK_START_Pin, false);
        keys(nav, false);
        break;
    }
    case OK_THEN_UP:
    case OK_THEN_DOWN: {
        uint16_t nav = action == OK_THEN_UP ? UP_Pin : DOWN_Pin;
        GPIOB->IDR &= ~OK_START_Pin; /* A key that joins before OK has debounced. */
        passes(10U);
        keys(nav, true);
        keys(OK_START_Pin | nav, false);
        break;
    }
    case LATCH_STOP:
        host_adc_fail[6] = 1;
        while (supervisor_stop()->cause == STOP_NONE)
            pass();
        host_adc_fail[6] = 0;
        while (!supervisor_stop()->ready)
            pass();
        break;
    case FINISH_RUN:
        while (profiles_get_status()->active)
            pass();
        break;
    case PAUSE_GOES:
        while (profiles_get_status()->active && profiles_can_pause(host_tick))
            pass();
        break;
    case FINISH_TUNE:
        start_tuning_oven();
        for (unsigned i = 0; app_get_status()->tuning; ++i) {
            EXPECT(i < 4000U); /* Only stops a hung test. */
            tuning_cycle();
        }
        EXPECT(supervisor_stop()->cause == STOP_NONE);
        end_tuning_oven();
        break;
    case FINISH_FIT:
        for (unsigned i = 0; tune_fitting(); ++i) {
            EXPECT(i < 200000U);
            pass();
        }
        break;
    }
    passes(40U);
}

static bool applies(unsigned action)
{
    bool stopped = supervisor_stop()->cause != STOP_NONE;
    if (action == LATCH_STOP)
        return !stopped;
    if (action == FINISH_RUN)
        return profiles_get_status()->active && !profiles_get_status()->paused;
    if (action == PAUSE_GOES)
        return profiles_get_status()->active && !profiles_get_status()->paused && profiles_can_pause(host_tick);
    if (action == FINISH_TUNE)
        return !stopped && app_get_status()->tuning;
    if (action == FINISH_FIT)
        return fit_waits();
    return true;
}

/* The screen, its cursor and its edit state: not the values shown. */
static uint64_t state_key(void)
{
    if (supervisor_stop()->cause != STOP_NONE) {
        ++walk->stops;
        return (1ULL << 32) + supervisor_stop()->ready; /* Apart from every page. */
    }
    walk->pages |= 1U << g_ui.page;
    uint64_t key = (uint64_t)g_ui.page + 1U;
    unsigned cursor = 0U, editing = g_ui.edit_mode != UI_EDIT_NONE, more = 0U;
    switch (g_ui.page) {
    case UI_PAGE_HOME:
        cursor = g_ui.menu_item;
        break;
    case UI_PAGE_SELECT:
        cursor = g_ui.select_id < PROFILE_BUILTIN_COUNT ? 0U
                 : profiles_get_by_id(g_ui.select_id)->kind == PROFILE_CURVE ? 2U : 1U;
        more = g_ui.boxes_open ? 1U + g_ui.box_item : 0U;
        break;
    case UI_PAGE_EDITOR: {
        const profile_t *profile = profiles_get_profile();
        cursor = g_ui.editor_field;
        more = profile->kind == PROFILE_CURVE ? 0U : profile->count; /* One step to eight. */
        walk->editor_fields |= 1U << cursor;
        walk->editor_entered |= editing << cursor;
        break;
    }
    case UI_PAGE_SETUP:
        cursor = g_ui.setup_item;
        walk->setup_rows |= 1U << cursor;
        walk->setup_edits |= editing << cursor;
        if (ui_settings[cursor].ok == UI_OpenTune) /* What this row opens. */
            more = UI_TuneView(app_get_status());
        if (ui_settings[cursor].ok == UI_OpenModel)
            more = !UI_ModelIsDefault();
        break;
    case UI_PAGE_MODEL:
        cursor = g_ui.dialog_item;
        more = !UI_ModelIsDefault();
        walk->model_items |= 1U << (2U * cursor + more);
        break;
    case UI_PAGE_TUNE:
        more = g_ui.tune_view;
        cursor = g_ui.tune_item;
        walk->tune_views |= 1U << more;
        walk->tune_items |= 1U << cursor;
        break;
    case UI_PAGE_DIAG:
    case UI_PAGE_FACTORY_RESET:
        cursor = g_ui.dialog_item;
        break;
    case UI_PAGE_RUN:
        cursor = g_ui.run_item;
        more = control_get_status()->enabled;
        walk->run_items |= 1U << cursor;
        walk->run_edits |= editing << cursor;
        break;
    case UI_PAGE_PROFILE_STATUS:
        cursor = g_ui.profile_item;
        more = profiles_get_status()->paused ? 2U : g_ui.profile_pause_visible;
        walk->profile_items |= 1U << (2U * cursor + (profiles_get_status()->paused != 0U));
        break;
    default:
        break;
    }
    return key | (uint64_t)cursor << 8 | (uint64_t)editing << 16 | (uint64_t)more << 24;
}

/* Outside the editor the loaded profile is the one the screens name. */
static void check_loaded_profile(void)
{
    if (supervisor_stop()->cause == STOP_NONE && g_ui.page == UI_PAGE_EDITOR)
        return;
    const profile_t *loaded = profiles_get_profile();
    uint8_t id = settings_get_last_profile_id();
    const profile_t *named = profiles_get_by_id(id);
    EXPECT(!strcmp(loaded->name, named->name) && loaded->kind == named->kind && loaded->count == named->count &&
           !memcmp(loaded->values, named->values, sizeof loaded->values));
}

static bool new_state(uint64_t key)
{
    for (unsigned i = 0; i < walk->states; ++i)
        if (walk->keys[i] == key)
            return false;
    CHECK(walk->states < MAX_STATES);
    walk->keys[walk->states++] = key;
    return true;
}

static void send(const char *line)
{
    for (; *line; ++line) {
        host_usart_receive((uint8_t)*line, USART_SR_RXNE);
        if (*line == '\n')
            passes(20U);
    }
}

static seen_t see(void)
{
    seen_t now;
    memset(&now, 0, sizeof now);
    now.key = state_key();
    now.select_id = g_ui.select_id;
    now.last_id = settings_get_last_profile_id();
    now.stop = (uint8_t)supervisor_stop()->cause;
    now.active = profiles_get_status()->active;
    now.paused = profiles_get_status()->paused;
    now.holding = control_get_status()->enabled;
    memcpy(&now.settings, settings_get(), sizeof now.settings);
    memcpy(now.model, settings_get_heat_model(), sizeof now.model);
    return now;
}

/* Whether a press would now act on something else than before: another screen or cursor, another profile on SELECT
 * PROFILE or under RUN, or a graph drawn from other settings. */
static bool screen_changed(const seen_t *before, const seen_t *after)
{
    bool graph = g_ui.page == UI_PAGE_SELECT || g_ui.page == UI_PAGE_RESULT;
    bool names = g_ui.page == UI_PAGE_SELECT || (g_ui.page == UI_PAGE_HOME && g_ui.menu_item == UI_MENU_RUN);
    /* On SETUP the key also tells apart what a row would open, which the screen does not show. */
    uint64_t shown = g_ui.page == UI_PAGE_SETUP ? ~(0xffULL << 24) : ~0ULL;
    return (before->key & shown) != (after->key & shown) || before->stop != after->stop || before->active != after->active ||
           before->holding != after->holding ||
           (g_ui.page == UI_PAGE_MODEL && memcmp(before->model, after->model, sizeof before->model) != 0) ||
           (names && (before->select_id != after->select_id || before->last_id != after->last_id)) ||
           (graph && memcmp(&before->settings, &after->settings, sizeof before->settings) != 0);
}

/* Lets the event happen, pressing pin (0 for none) one pass before the screen is expected to change. */
static void happen(event_t event, uint16_t pin, unsigned press_pass)
{
    seen_t before = see();
    char line[40];
    switch (event) {
    case EV_STOP: host_adc_fail[6] = 1; break;
    case EV_REFLOW:
    case EV_BAKE:
    case EV_TUNE:
        send("\n"); /* A heat command is taken only after a line end. */
        permit = FROM_SERIAL;
        break;
    default: break;
    }
    switch (event) {
    case EV_REFLOW: snprintf(line, sizeof line, "reflow\n"); break;
    case EV_BAKE: snprintf(line, sizeof line, "bake 100 1\n"); break;
    case EV_TUNE: snprintf(line, sizeof line, "tune\n"); break;
    case EV_SERIAL_STOP: snprintf(line, sizeof line, "stop\n"); break;
    case EV_UNITS: snprintf(line, sizeof line, "setting 4 %u\n", !settings_get()->display_units_f); break;
    case EV_GRAPH:
        snprintf(line, sizeof line, "setting 7 %u\n", settings_get_graph_temp_scale_extra_percent() ? 0U : 40U);
        break;
    case EV_SELECT:
        snprintf(line, sizeof line, "select profile %u\n", settings_get_last_profile_id() ? 0U : 2U);
        break;
    case EV_MODEL:
        if (memcmp(settings_get_heat_model(), settings_default_heat_model(), HEAT_CONSTANTS * sizeof(uint32_t)))
            snprintf(line, sizeof line, "model default\n");
        else
            snprintf(line, sizeof line, "model 31 6.5 2.1 0.0032 0.25\n");
        break;
    default: line[0] = '\0'; break;
    }
    for (const char *c = line; *c; ++c)
        host_usart_receive((uint8_t)*c, USART_SR_RXNE);

    /* A serial command and a fault are in within a second; a run takes as long as its profile. The tuning run is
     * stepped a control cycle at a time on its own oven. */
    unsigned limit = event == EV_RUN_END || event == EV_FIT_END ? 200000U : event == EV_TUNE_END ? 4000U : 100U;
    unsigned changed_at = 0U;
    if (event == EV_TUNE_END)
        start_tuning_oven();
    for (unsigned i = 1U; i <= limit && !changed_at; ++i) {
        if (pin && i == press_pass)
            GPIOB->IDR &= ~pin;
        if (event == EV_TUNE_END)
            tuning_cycle();
        else
            pass();
        seen_t now = see();
        if (event == EV_RUN_END     ? !now.active
            : event == EV_TUNE_END  ? !app_get_status()->tuning
            : event == EV_FIT_END   ? !tune_fitting()
                                    : screen_changed(&before, &now))
            changed_at = i;
    }
    if (event == EV_TUNE_END)
        end_tuning_oven();
    /* A fit that ends behind another screen leaves presses there to act as usual. */
    if (event == EV_FIT_END) {
        EXPECT(changed_at);
        seen_t now = see();
        if (!screen_changed(&before, &now))
            changed_at = 0U;
    }
    walk->change_pass = changed_at;
    passes(100U);
    if (pin)
        keys(pin, false);
    passes(500U);
    permit = NOWHERE;
    host_adc_fail[6] = 0;
}

/* The screen shows what a fresh drawing of it would: nothing stale was left by the change. */
static void check_screen_is_current(void)
{
    static uint8_t shown[8][128];
    if (supervisor_stop()->cause != STOP_NONE || profiles_get_status()->active || control_get_status()->enabled)
        return;
    memcpy(shown, host_lcd, sizeof shown);
    g_ui.graph.page = UI_PAGE_COUNT;
    UI_Render();
    EXPECT(!memcmp(shown, host_lcd, sizeof shown));
}

/* A stop has landed on a paused run: RESUME is gone, and neither the OK that acknowledges nor the next one heats. */
static void stop_while_paused(void)
{
    ++walk->paused_stops;
    EXPECT(lcd_text(0U, 0U, "STOP", false));
    /* The stop screen writes every other row only, so RESUME and the rest of the run's side column are gone. */
    for (unsigned page = 1U; page < 8U; page += 2U)
        for (unsigned x = 0U; x < 128U; ++x)
            EXPECT(!host_lcd[page][x]);
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        EXPECT(i < 6000U); /* Only stops a hung test. */
        pass();
    }
    press_ok(NOWHERE);
    EXPECT(supervisor_stop()->cause == STOP_NONE && !heating());
    passes(1500U); /* Past every guard. */
    press_ok(NOWHERE);
    passes(500U);
    EXPECT(!heating() && !profiles_get_status()->active);
}

static void event_run(event_t event, uint16_t pin)
{
    seen_t before = see();
    settings_data_t before_edit = g_ui.settings_before_edit;
    bool editing = g_ui.edit_mode == UI_EDIT_SETTINGS;
    /* The press begins one pass before the change, or with it when the change is in the first pass. */
    happen(event, pin, walk->change_pass > 1U ? walk->change_pass - 1U : 1U);
    seen_t after = see();
    check_loaded_profile();
    check_screen_is_current();
    if (event == EV_STOP) {
        EXPECT(after.stop == STOP_CJ && !after.active && !after.holding && g_ui.edit_mode == UI_EDIT_NONE);
        if (editing)
            EXPECT(!memcmp(&after.settings, &before_edit, sizeof before_edit));
    }
    if ((before.active || before.holding) && !after.active && !after.holding && !after.stop &&
        g_ui.page == UI_PAGE_HOME)
        EXPECT(g_ui.menu_item != UI_MENU_RUN);
    if (!pin) {
        walk->alone = after;
        if (walk->change_pass)
            ++walk->changed[event];
    } else {
        EXPECT(after.key == walk->alone.key && after.select_id == walk->alone.select_id &&
               after.last_id == walk->alone.last_id && after.stop == walk->alone.stop &&
               after.active == walk->alone.active && after.paused == walk->alone.paused &&
               after.holding == walk->alone.holding &&
               !memcmp(&after.settings, &walk->alone.settings, sizeof after.settings) &&
               !memcmp(after.model, walk->alone.model, sizeof after.model));
    }
    if (event == EV_STOP && before.paused)
        stop_while_paused();
    if (event == EV_TUNE_END || event == EV_FIT_END)
        EXPECT(after.stop == STOP_NONE && !after.holding && !heating());
}

static bool forked_event(event_t event, uint16_t pin, const char *key_name)
{
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        now_event = event_names[event];
        now_key = key_name;
        /* Past every guard; the start screen would leave by itself in that time. */
        passes(g_ui.page == UI_PAGE_START ? 40U : 1500U);
        event_run(event, pin);
        _exit(0);
    }
    int status;
    CHECK(waitpid(child, &status, 0) == child);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void events_here(void)
{
    static const struct { uint16_t pin; const char *name; } pressed[] = {
        {OK_START_Pin, "OK"}, {UP_Pin, "UP"}, {DOWN_Pin, "DOWN"}
    };
    for (event_t event = 0; event < EVENT_COUNT; ++event) {
        if (event == EV_STOP && supervisor_stop()->cause != STOP_NONE)
            continue;
        if (event == EV_RUN_END && (!profiles_get_status()->active || profiles_get_status()->paused))
            continue;
        if (event == EV_TUNE_END && (supervisor_stop()->cause != STOP_NONE || !app_get_status()->tuning))
            continue;
        if (event == EV_FIT_END && !fit_waits())
            continue;
        if (!forked_event(event, 0U, "no key"))
            _exit(1);
        if (!walk->change_pass)
            continue; /* It does not change this screen, so a press may act on it as usual. */
        for (unsigned i = 0; i < 3U; ++i)
            if (!forked_event(event, pressed[i].pin, pressed[i].name))
                _exit(1);
    }
}

static void explore(void)
{
    events_here();
    for (unsigned action = 0; action < ACTION_COUNT; ++action) {
        if (!applies(action))
            continue;
        pid_t child = fork();
        CHECK(child >= 0);
        if (child == 0) {
            path[path_length++] = (uint8_t)action;
            bool ended = profiles_get_status()->active || control_get_status()->enabled ||
                         supervisor_stop()->cause != STOP_NONE;
            unsigned resets = host_resets;
            uint8_t page = g_ui.page, view = g_ui.tune_view;
            perform(action);
            /* However AUTO TUNE is arrived at, START is not under the cursor: unless UP or DOWN, pressed after,
             * moved it. */
            bool navigates = action != TAP_OK && action != HOLD_OK && action != DOUBLE_OK && action < LATCH_STOP;
            if (!navigates && g_ui.page == UI_PAGE_TUNE && g_ui.tune_view == UI_TUNE_READY &&
                (page != UI_PAGE_TUNE || view != UI_TUNE_READY))
                EXPECT(g_ui.tune_item == UI_TUNE_BACK);
            /* After a run or an acknowledged stop the cursor is not left on RUN. */
            if (ended && !profiles_get_status()->active && supervisor_stop()->cause == STOP_NONE &&
                g_ui.page == UI_PAGE_HOME && action != TAP_UP && action != TAP_DOWN && action != HOLD_UP &&
                action != HOLD_DOWN && action != DOUBLE_OK)
                EXPECT(g_ui.menu_item != UI_MENU_RUN);
            check_loaded_profile();
            /* A factory reset restarts the oven: nothing to walk on from. */
            if (host_resets == resets && new_state(state_key()))
                explore();
            _exit(0);
        }
        int status;
        CHECK(waitpid(child, &status, 0) == child);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            _exit(1);
    }
}

static void every_state(void)
{
    static profile_t slots[PROFILE_CUSTOM_SLOTS];
    host_model_lost_off = 1; /* This oven has no thermal lag. */
    host_adc[6] = 1992;
    oven();
    app_init();
    /* One custom slot holds a curve, the rest their default steps. */
    for (unsigned i = 0; i < PROFILE_CUSTOM_SLOTS; ++i)
        slots[i] = *profiles_get_by_id(PROFILE_BUILTIN_COUNT + i);
    slots[1] = (profile_t){.name = "CURVE", .kind = PROFILE_CURVE, .count = 3, .values = {40, 80, 60}};
    CHECK(storage_save_record(PROFILE_SLOT_A_ADDR, 2U, slots, NULL) == STORAGE_SAVE_WRITTEN);
    profiles_init();
    app_init();
    CHECK(g_ui.page == UI_PAGE_START);
    was_heating = heating();
    (void)new_state(state_key());
    explore();
}

static void the_walk_reaches_everything_and_starts_heat_only_where_it_may(void)
{
    every_state();
    /* Nothing was vacuous: every screen and every cursor on it was walked, and each of the three did start. */
    CHECK(walk->pages == (1U << UI_PAGE_COUNT) - 1U);
    CHECK(walk->setup_rows == (1U << UI_SETTING_COUNT) - 1U);
    for (unsigned row = 0; row < UI_SETTING_COUNT; ++row)
        CHECK((walk->setup_edits >> row & 1U) == (ui_settings[row].adjust != NULL));
    CHECK(walk->editor_fields == (1U << UI_EDITOR_COUNT) - 1U);
    CHECK(walk->editor_entered == (1U << UI_EDITOR_POINT | 1U << UI_EDITOR_TEMP | 1U << UI_EDITOR_TIME));
    CHECK(walk->run_items == (1U << UI_RUN_ITEM_COUNT) - 1U);
    CHECK(walk->run_edits == (1U << UI_RUN_ITEM_TARGET | 1U << UI_RUN_ITEM_TIME));
    CHECK(walk->profile_items == 15U); /* PAUSE, RESUME and ABORT, paused and not. */
    CHECK(walk->stops != 0U);
    CHECK(walk->paused_stops != 0U);
    CHECK(walk->tune_views == 15U && walk->tune_items == (1U << UI_TUNE_ITEM_COUNT) - 1U);
    CHECK(walk->model_items == 15U); /* RESTORE DEFAULTS and BACK, with the built-in constants and with others. */
    CHECK(walk->starts[FROM_RUN] && walk->starts[FROM_START] && walk->starts[FROM_RESUME] && walk->starts[FROM_TUNE] &&
          walk->starts[FROM_SERIAL]);
    for (unsigned event = 0; event < EVENT_COUNT; ++event) {
        CHECK(walk->changed[event]);
        printf("heat walk: %s changed the screen in %u states\n", event_names[event], walk->changed[event]);
    }
    printf("heat walk: a stop arrived %u times on a paused run\n", walk->paused_stops);
    printf("heat walk: %u states, heat started %u times from RUN, %u from START, %u from RESUME, %u from AUTO TUNE\n",
           walk->states, walk->starts[FROM_RUN], walk->starts[FROM_START], walk->starts[FROM_RESUME],
           walk->starts[FROM_TUNE]);
    fflush(stdout);
}

/* A run that ends with ABOVE SETPOINT after PAUSE mid-ramp: the stop screen shows, RESUME is gone, and neither the
 * press under way nor the next one heats. */
static void above_setpoint_while_paused(void)
{
    unsigned stops_at = 0U; /* The pass on which the stop latches, found by the first turn. */
    for (unsigned under_way = 0U; under_way < 2U; ++under_way) {
        host_tick += 10000U;
        oven_overshoot_c_x10 = 0;
        GPIOB->IDR |= OK_START_Pin;
        host_adc[6] = 1992;
        host_model_lost_off = 1;
        oven();
        app_init();
        was_heating = false;
        passes(2500U); /* The start screen is gone. */
        press_ok(NOWHERE); /* SELECT PROFILE. */
        passes(500U);
        press_ok(NOWHERE); /* The profile it shows: the cursor is on RUN. */
        passes(500U);
        press_ok(FROM_RUN);
        CHECK(heating());
        passes(20000U); /* Up the first ramp. */
        CHECK(!profiles_get_status()->preheating && profiles_get_status()->elapsed_ms != 0U);
        press_ok(NOWHERE);
        CHECK(profiles_get_status()->paused && !heating());
        passes(1500U);
        oven_overshoot_c_x10 = 500;
        for (unsigned i = 1U; supervisor_stop()->cause == STOP_NONE; ++i) {
            CHECK(i < 6000U);
            if (under_way && i == stops_at - 1U)
                GPIOB->IDR &= ~OK_START_Pin; /* RESUME going down as the stop lands. */
            pass();
            stops_at = under_way ? stops_at : i;
        }
        CHECK(supervisor_stop()->cause == STOP_ABOVE_TARGET);
        passes(100U);
        CHECK(lcd_text(0U, 0U, "STOP", false) && lcd_text(2U, 0U, "ABOVE SETPOINT", false));
        CHECK(!heating() && !profiles_get_status()->active && !(GPIOC->ODR & HEAT_CTRL_Pin));
        keys(OK_START_Pin, false);
        oven_overshoot_c_x10 = 0;
        for (unsigned i = 0U; !supervisor_stop()->ready; ++i) {
            CHECK(i < 6000U);
            pass();
        }
        press_ok(NOWHERE);
        CHECK(supervisor_stop()->cause == STOP_NONE && g_ui.page == UI_PAGE_HOME && g_ui.menu_item == UI_MENU_SELECT);
        press_ok(NOWHERE);
        CHECK(!heating() && g_ui.page == UI_PAGE_SELECT);
    }
}

int main(void)
{
    walk = mmap(NULL, sizeof *walk, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (walk == MAP_FAILED)
        return 1;
    int failed = test_case("from every screen, cursor and edit state heat starts only from RUN, START, AUTO TUNE's START "
                           "and RESUME",
                           the_walk_reaches_everything_and_starts_heat_only_where_it_may);
    failed |= test_case("ABOVE SETPOINT after PAUSE mid-ramp shows the stop screen and leaves nothing to resume",
                        above_setpoint_while_paused);
    return failed;
}
