/* The FINISH BEEP setting: what a run's and a bake's end sound like, its tunes, and that no other sound is changed by
 * it. */
#include "app.h"
#include "control.h"
#include "profiles.h"
#include "settings.h"
#include "storage.h"
#include "supervisor.h"
#include "tunes.h"
#include "ui.h"
#include "test.h"
#include "screen.h"
#include "buzzer.h"
#include "plant.h"

/* A short beep that takes over from a finish beep on the pass the press registers: two passes of debounce first. */
#define OVER_PASSES (SHORT_PASSES + 2U)
/* The silence before what takes over from a tune: 50 ms. A stop's alarm may not wait longer than about 60 ms, which is
 * itself the requirement. */
#define HANDOVER_PASSES 5U

/* The tunes as ruled, in the menu's order: each beep's length and the gap after it, in passes of 10 ms. */
typedef struct { uint8_t number; const char *name; unsigned count; uint8_t beeps[19][2]; } ruled_t;
static const ruled_t RULED[] = {
    {207, "BEETHOVEN", 8, {{15,7},{15,7},{15,7},{100,40},{15,7},{15,7},{15,7},{160,0}}},
    {202, "COIN", 2, {{8,7},{70,0}}},
    {208, "HAIRCUT", 7, {{24,6},{10,6},{10,6},{24,6},{24,36},{24,6},{24,0}}},
    {204, "IMPERIAL", 9, {{42,8},{42,8},{42,8},{31,6},{7,6},{42,8},{31,6},{7,6},{90,0}}},
    {209, "JINGLE", 11, {{16,7},{16,7},{36,10},{16,7},{16,7},{36,10},{16,7},{16,7},{36,7},{16,7},{80,0}}},
    {201, "MARIO", 14, {{9,6},{9,21},{9,21},{9,6},{24,6},{24,36},{24,36},{24,21},{24,21},{24,21},{24,6},{24,6},{9,6},
                        {24,0}}},
    {210, "ROCK YOU", 12, {{20,17},{20,17},{40,35},{20,17},{20,17},{40,35},{20,17},{20,17},{40,35},{20,17},{20,17},
                           {40,0}}},
    {205, "TETRIS", 19, {{34,6},{14,6},{14,6},{34,6},{14,6},{14,6},{34,6},{14,6},{14,6},{34,6},{14,6},{14,6},{54,6},
                         {14,6},{34,6},{34,6},{34,6},{34,6},{70,0}}},
    {206, "WM TELL", 18, {{7,6},{7,6},{17,7},{7,6},{7,6},{17,7},{7,6},{7,6},{17,7},{17,7},{17,7},{7,6},{7,6},{17,7},
                          {7,6},{7,6},{17,7},{60,0}}},
    {203, "ZELDA", 11, {{90,6},{42,30},{8,6},{8,6},{8,6},{8,6},{90,30},{14,6},{14,6},{14,6},{96,0}}},
};
#define RULED_COUNT (sizeof RULED / sizeof RULED[0])
enum { R_BEETHOVEN, R_COIN, R_HAIRCUT, R_IMPERIAL, R_JINGLE, R_MARIO, R_ROCK_YOU, R_TETRIS, R_WM_TELL, R_ZELDA };

/* Exactly this tune, whole and once, from the skip-th pulse heard. */
static bool heard_tune(const ruled_t *tune, unsigned skip)
{
    bool same = heard.count == skip + tune->count;
    for (unsigned i = 0; same && i < tune->count; ++i)
        same = heard.on[skip + i] == tune->beeps[i][0] &&
               (i + 1U == tune->count || heard.gap[skip + i] == tune->beeps[i][1]);
    if (!same) {
        fprintf(stderr, "expected %s after %u pulses, heard %u:", tune->name, skip, heard.count);
        for (unsigned i = 0; i < heard.count; ++i)
            fprintf(stderr, " %u,%u", heard.on[i], heard.gap[i]);
        fprintf(stderr, "\n");
    }
    return same;
}

/* A tune's name at the right end of FINISH BEEP's row, in the small font. */
static bool row_names(const char *name, bool inverted)
{
    return small_text(106U - (4U * (unsigned)strlen(name) - 1U), 8U * setup_page(SET_FINISH_BEEP) + 1U, name, inverted);
}

static void pass(void)
{
    host_tick += 10U;
    app_task(host_tick);
    while (host_usart_step() >= 0) {
    }
    hear();
}

static void passes(unsigned count)
{
    while (count--)
        pass();
}

static void key(uint16_t pin, bool down)
{
    if (down)
        GPIOB->IDR &= ~pin;
    else
        GPIOB->IDR |= pin;
    passes(4U);
}

static void tap(uint16_t pin)
{
    key(pin, true);
    key(pin, false);
}

static void send(const char *line)
{
    for (; *line; ++line) {
        host_usart_receive((uint8_t)*line, USART_SR_RXNE);
        if (*line == '\n')
            passes(20U);
    }
}

/* Both probes at 30 C, the cold junction at 25 C, MAIN MENU up and quiet. */
static void boot(void)
{
    host_adc_flicker = 1;
    host_model_lost_off = 1; /* These readings do not follow the heat. */
    host_preheat_off = 1;
    host_adc[0] = host_adc[2] = (uint16_t)((50 * 1000 / 1814 * 4095 + 3299) / 3300);
    host_adc[6] = 1992;
    app_init();
    passes(300U);
    CHECK(main_menu(MENU_SELECT));
    send("\n");
}

/* A one-second bake, or a five-second profile in the last custom slot. */
static void start_run(bool bake)
{
    static const profile_t brief = {.name = "BRIEF", .kind = PROFILE_STEPS, .count = 1, .values = {300, 5}};
    if (bake) {
        app_start_hold(host_tick, 300, 1000U);
        CHECK(control_get_status()->enabled);
        return;
    }
    CHECK(profiles_replace_slot(PROFILE_CUSTOM_SLOTS - 1U, &brief) != STORAGE_SAVE_FAILED);
    settings_set_last_profile_id(PROFILE_ID_COUNT - 1U);
    profiles_select_id(PROFILE_ID_COUNT - 1U);
    app_start_profile(host_tick);
    CHECK(profiles_get_status()->active);
}

static bool running(bool bake)
{
    return bake ? control_get_status()->enabled : profiles_get_status()->active;
}

/* To the pass it ends on, and how many passes that took. What is heard then starts with that pass. */
static unsigned run_to_end(bool bake)
{
    unsigned count = 0;
    while (running(bake)) {
        CHECK(count < 10000U); /* Only stops a hung test. */
        forget();
        pass();
        ++count;
    }
    CHECK(supervisor_stop()->cause == STOP_NONE && (bake || profiles_get_status()->completed));
    return count;
}

static void bake_to_end(void)
{
    start_run(true);
    run_to_end(true);
}

static void profile_to_end(void)
{
    start_run(false);
    run_to_end(false);
}

static void run_and_bake_end_sound_as_set(void)
{
    /* The stored byte, and the pulses it gives. */
    static const struct { uint8_t byte; unsigned count, passes; } cases[] = {
        {0U, THREE_BEEPS}, {251U, 0U, 0U}, {1U, 1U, 10U}, {25U, 1U, 250U}, {200U, 1U, 2000U},
        {211U, THREE_BEEPS}, {240U, THREE_BEEPS}, {250U, THREE_BEEPS}, {252U, THREE_BEEPS}, {255U, THREE_BEEPS},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        for (unsigned bake = 0; bake < 2U; ++bake) {
            boot();
            settings_data_t data = *settings_get();
            data.finish_beep = cases[i].byte; /* Past the setter, as a record read by other code might hold it. */
            settings_restore(&data);
            if (bake)
                bake_to_end();
            else
                profile_to_end();
            passes(2700U);
            CHECK(sounded(cases[i].count, cases[i].passes));
        }
    }
}

static void a_tune_ends_as_it_always_has(void)
{
    static const uint8_t bytes[] = {251U, 201U, 200U, 1U};
    for (unsigned i = 0; i < sizeof bytes; ++i) {
        plant_t p;
        host_preheat_off = 0;
        plant_reset(&p, &OVENS[23], 1.0f, 1.0f);
        app_init();
        for (unsigned k = 0; k < 16U; ++k)
            plant_cycle(&p);
        settings_set_finish_beep(bytes[i]);
        CHECK(app_start_tune(host_tick) == APP_START_OK);
        for (unsigned k = 0; app_get_status()->tuning; ++k) {
            CHECK(k < 4000U);
            forget();
            plant_cycle(&p);
        }
        hear(); /* The pass it ended on. */
        tap(UP_Pin);
        tap(DOWN_Pin);
        tap(OK_START_Pin);
        passes(300U);
        CHECK(sounded(THREE_BEEPS));
    }
}

static void a_stop_alarm_ends_a_long_finish_beep(void)
{
    boot();
    settings_set_finish_beep(200U);
    bake_to_end();
    passes(100U);
    CHECK(TIM4->CCR4 != 0U);
    host_adc_fail[6] = 1;
    for (unsigned i = 0; supervisor_stop()->cause == STOP_NONE; ++i) {
        CHECK(i < 1000U);
        forget();
        pass();
    }
    tap(OK_START_Pin); /* Too soon to acknowledge, and the others do nothing here. */
    tap(DOWN_Pin);
    tap(UP_Pin);
    CHECK(supervisor_stop()->cause != STOP_NONE);
    passes(2700U);
    CHECK(sounded(3U, SHORT_PASSES));
}

/* Every way a run can start while the finish beep is still sounding. */
enum { PANEL_RUN, PANEL_START, SERIAL_REFLOW, SERIAL_BAKE, SERIAL_TUNE, START_WAYS };

static void a_new_run_ends_a_long_finish_beep(void)
{
    static const uint8_t long_ones[] = {200U, 205U /* TETRIS, sounding 100 passes in */};
    for (unsigned each = 0; each < 2U * START_WAYS; ++each) {
        unsigned way = each % START_WAYS;
        boot();
        settings_set_finish_beep(long_ones[each / START_WAYS]);
        if (way == PANEL_START)
            bake_to_end(); /* BAKE/MANUAL MODE, with BACK selected. */
        else
            profile_to_end(); /* The result screen. */
        passes(100U);
        CHECK(TIM4->CCR4 != 0U);
        if (way == PANEL_RUN) {
            tap(UP_Pin); /* To MAIN MENU. This key ends the beep. */
            tap(DOWN_Pin);
            CHECK(main_menu(MENU_RUN));
            passes(100U); /* Past the start guard. */
            CHECK(TIM4->CCR4 == 0U);
            forget();
            tap(OK_START_Pin);
        } else if (way == PANEL_START) {
            tap(UP_Pin); /* This key ends the beep. */
            CHECK(bake_selection(BAKE_START));
            passes(100U);
            CHECK(TIM4->CCR4 == 0U);
            forget();
            tap(OK_START_Pin);
        } else {
            forget();
            send(way == SERIAL_REFLOW ? "reflow\n" : way == SERIAL_BAKE ? "bake 100\n" : "tune\n");
        }
        CHECK(profiles_get_status()->active || control_get_status()->enabled);
        passes(400U);
        /* A start from the panel has its own two short beeps; a serial start is silent. */
        if (way <= PANEL_START)
            CHECK(sounded(2U, SHORT_PASSES));
        else
            CHECK(sounded(0U, 0U));
    }
}

/* The key the next case presses; each case's process takes it as it is when the case starts. */
static uint16_t pressed;

/* On the result screen or the bake page: what OK, DOWN or UP does there, with the beep or without it. */
static bool key_acted(bool bake)
{
    if (!bake || pressed == OK_START_Pin)
        return main_menu(MENU_SELECT); /* Any key leaves the result; OK on BACK leaves the bake page. */
    return bake_selection(pressed == UP_Pin ? BAKE_START : BAKE_SETPOINT);
}

static void a_new_press_ends_a_long_finish_beep(void)
{
    for (unsigned each = 0; each < 4U; ++each) {
        unsigned bake = each % 2U;
        bool tune = each >= 2U;
        boot();
        settings_set_finish_beep(tune ? RULED[R_ZELDA].number : 200U);
        if (bake)
            bake_to_end();
        else
            profile_to_end();
        passes(100U);
        CHECK(TIM4->CCR4 != 0U);
        tap(pressed);
        CHECK(key_acted(bake));
        passes(2700U);
        /* The end pass, the 100 and the two of debounce; then, running on, the key's own beep where it has one:
         * moving the cursor on the bake page has none. */
        unsigned own = !bake || pressed == OK_START_Pin ? SHORT_PASSES : 0U;
        if (!tune)
            CHECK(sounded(1U, 103U + own));
        else { /* ZELDA's first beep and gap, 7 passes of its second, and the key's beep after the silence. */
            CHECK(heard.count == (own ? 3U : 2U) && heard.on[0] == 90U && heard.gap[0] == 6U && heard.on[1] == 103U - 96U);
            CHECK(!own || (heard.gap[1] == HANDOVER_PASSES && heard.on[2] == own));
        }
    }
}

/* A serial selection takes the result screen to MAIN MENU without a key, so the beep is still sounding there. */
static void a_new_press_ends_it_on_the_main_menu(void)
{
    boot();
    settings_set_finish_beep(200U);
    profile_to_end();
    send("select profile 0\n");
    CHECK(main_menu(MENU_SELECT));
    CHECK(TIM4->CCR4 != 0U);
    tap(pressed);
    if (pressed == OK_START_Pin)
        CHECK(browsing());
    else
        CHECK(main_menu(pressed == UP_Pin ? MENU_BAKE : MENU_RUN));
    CHECK(heard.count == 1U);
    passes(100U);
    CHECK(TIM4->CCR4 == 0U);
}

/* The key is first read down on the lead-th pass from the run's end and stays down into the beep. With 1 and 2 it
 * is still debouncing after the beep starts; with 3 its debounce ends on the very pass the beep starts; with 10 it
 * was taken as a press during the run (UP and DOWN only: OK would stop the run). Its own beep, where it has one, does
 * not take over from a length or a tune that began after the key went down. */
static void a_held_key_does_not_end_a_finish_beep(void)
{
    static const unsigned leads[] = {1U, 2U, 3U, 10U};
    for (unsigned each = 0; each < 4U; ++each) {
        unsigned bake = each % 2U;
        uint8_t setting = each >= 2U ? RULED[R_ZELDA].number : 200U;
        for (unsigned i = 0; i < (pressed == OK_START_Pin ? 3U : 4U); ++i) {
            boot();
            settings_set_finish_beep(setting);
            start_run(bake);
            unsigned length = run_to_end(bake);
            boot(); /* The same run again, now that its length is known. */
            settings_set_finish_beep(setting);
            start_run(bake);
            for (unsigned k = 0; k < length - leads[i]; ++k)
                pass();
            GPIOB->IDR &= ~pressed;
            for (unsigned k = 0; k < leads[i]; ++k) {
                CHECK(running(bake));
                forget();
                pass();
            }
            CHECK(!running(bake) && TIM4->CCR4 != 0U);
            passes(100U);
            key(pressed, false);
            passes(2700U);
            if (setting == 200U)
                CHECK(sounded(1U, 2000U));
            else
                CHECK(heard_tune(&RULED[R_ZELDA], 0U));
        }
    }
}

/* DEFAULT's three beeps are not a chosen length: a key neither ends them nor adds its own beep to them. */
static void a_key_does_not_change_the_default_beeps(void)
{
    static const uint16_t keys[] = {OK_START_Pin, DOWN_Pin, UP_Pin};
    for (unsigned bake = 0; bake < 2U; ++bake) {
        for (unsigned i = 0; i < 3U; ++i) {
            boot();
            settings_set_finish_beep(SETTINGS_BEEP_DEFAULT);
            if (bake)
                bake_to_end();
            else
                profile_to_end();
            pressed = keys[i];
            tap(pressed);
            CHECK(key_acted(bake));
            passes(400U);
            CHECK(sounded(THREE_BEEPS));
        }
    }
}

/* A save's beeps are never shortened or silenced: with no finish beep at all, and after a key has ended a long one. */
static void a_save_beeps_as_before(void)
{
    for (unsigned after = 0; after < 2U; ++after) {
        boot();
        settings_set_finish_beep(after ? 200U : SETTINGS_BEEP_OFF);
        if (after) {
            bake_to_end();
            tap(OK_START_Pin); /* BACK to MAIN MENU. */
        }
        open_setup(tap, SET_UNITS);
        tap(OK_START_Pin);
        passes(100U);
        forget();
        tap(OK_START_Pin); /* Saved. */
        passes(400U);
        CHECK(sounded(2U, SHORT_PASSES));
    }
}

static void the_row_shows_the_setting_and_a_reset_restores_default(void)
{
    boot();
    open_setup(tap, SET_FINISH_BEEP);
    CHECK(setup_value(2U, "DEFAULT", true));
    tap(OK_START_Pin);
    tap(UP_Pin);
    CHECK(setup_value(2U, "OFF", true) && settings_get()->finish_beep == SETTINGS_BEEP_OFF);
    tap(UP_Pin);
    CHECK(row_names("BEETHOVEN", true) && settings_get()->finish_beep == 207U);
    tap(UP_Pin);
    CHECK(row_names("COIN", true));
    tap(OK_START_Pin); /* Saved. */
    settings_init();
    CHECK(settings_get()->finish_beep == 202U); /* BEETHOVEN is next after OFF, then COIN. */
    CHECK(app_factory_reset() != SETTINGS_SAVE_FAILED);
    CHECK(settings_get()->finish_beep == SETTINGS_BEEP_DEFAULT);
    settings_init();
    CHECK(settings_get()->finish_beep == SETTINGS_BEEP_DEFAULT);
}

static void a_number_with_no_tune_shows_default(void)
{
    static const uint8_t missing[] = {211U, 250U};
    for (unsigned i = 0; i < sizeof missing; ++i) {
        boot();
        settings_set_finish_beep(missing[i]);
        open_setup(tap, SET_FINISH_BEEP);
        CHECK(setup_value(2U, "DEFAULT", true));
        tap(OK_START_Pin);
        passes(100U); /* Past the key's own beep. */
        forget();
        tap(DOWN_Pin); /* Already at DEFAULT: nothing changes and nothing sounds. */
        passes(100U);
        CHECK(settings_get()->finish_beep == missing[i] && sounded(0U, 0U));
        tap(UP_Pin);
        CHECK(settings_get()->finish_beep == SETTINGS_BEEP_OFF);
    }
}

static void the_tune_table_is_sound(void)
{
    CHECK(tunes_count() == RULED_COUNT && tunes_get(RULED_COUNT) == NULL);
    for (unsigned i = 0; i < RULED_COUNT; ++i) {
        const tune_t *tune = tunes_get(i);
        CHECK(tune->number == RULED[i].number && !strcmp(tune->name, RULED[i].name));
        CHECK(tune->number >= 201U && tune->number <= 250U && tunes_by_number(tune->number) == tune);
        CHECK(strlen(tune->name) <= 10U && (i == 0U || strcmp(tunes_get(i - 1U)->name, tune->name) < 0));
        CHECK(tune->count != 3U); /* The stop alarm and DEFAULT are three beeps. */
        CHECK(tune->beeps[tune->count - 1U].off == 0U);
    }
    for (unsigned number = 0; number < 256U; ++number)
        CHECK(tunes_by_number(number) == NULL || tunes_by_number(number)->number == number);
}

static void each_tune_sounds_as_ruled(void)
{
    for (unsigned i = 0; i < RULED_COUNT; ++i) {
        boot();
        settings_set_finish_beep(RULED[i].number);
        if (i % 2U)
            profile_to_end();
        else
            bake_to_end();
        passes(2000U); /* Past any tune: it plays once. */
        CHECK(heard_tune(&RULED[i], 0U) && TIM4->CCR4 == 0U);
    }
}

/* A pass of any length, for the screen and the buzzer alone. */
static void late_pass(uint32_t ms)
{
    host_tick += ms;
    ui_task(host_tick);
    hear();
}

/* One run of a tune in which the pass that was due to end part stall_in (even a beep, odd a gap) comes 74 ms late, as
 * after a flash write. Every beep and gap is then timed on the simulated tick: none may be shorter than ruled. */
static void a_late_pass_in(const ruled_t *tune, unsigned stall_in)
{
    late_pass(2000U); /* Past whatever the run before left. */
    forget();
    ui_run_finished(false);
    uint32_t changed = host_tick;
    bool on = true, stalled = false;
    CHECK(TIM4->CCR4 != 0U);
    for (unsigned part = 0, k = 0; part < 2U * tune->count - 1U; ++k) {
        uint32_t length = 10U * tune->beeps[part / 2U][part % 2U];
        bool stall = part == stall_in && !stalled && host_tick - changed + 10U >= length;
        CHECK(k < 2000U); /* Only stops a hung test. */
        late_pass(stall ? 84U : 10U);
        stalled = stalled || stall;
        if ((TIM4->CCR4 != 0U) == on)
            continue;
        if (host_tick - changed < length) {
            fprintf(stderr, "%s, late in part %u: part %u lasted %u ms of %u\n", tune->name, stall_in, part,
                    (unsigned)(host_tick - changed), (unsigned)length);
            _exit(1);
        }
        on = !on;
        changed = host_tick;
        ++part;
    }
    CHECK(stalled);
}

static void late_passes_cost_no_beep(void)
{
    boot();
    for (unsigned i = 0; i < RULED_COUNT; ++i) {
        settings_set_finish_beep(RULED[i].number);

        /* Every pass longer than any beep or gap: each still has its own pass. */
        late_pass(2000U);
        forget();
        ui_run_finished(false);
        hear();
        for (unsigned k = 0; k < 100U; ++k)
            late_pass(2000U);
        CHECK(heard.count == RULED[i].count && TIM4->CCR4 == 0U);
        for (unsigned k = 0; k < heard.count; ++k)
            CHECK(heard.on[k] == 1U && (k + 1U == heard.count || heard.gap[k] == 1U));

        for (unsigned part = 0; part < 2U * RULED[i].count - 1U; ++part)
            a_late_pass_in(&RULED[i], part);
    }
}

/* A profile to its end and the cooling after it, pass by pass: the heater, both fans and the watchdog feed. */
enum { TRACE_PASSES = 2000 };

static void trace_a_run(uint8_t setting, uint8_t trace[TRACE_PASSES])
{
    static const profile_t warm = {.name = "WARM", .kind = PROFILE_STEPS, .count = 1, .values = {600, 5}};
    boot();
    CHECK(profiles_replace_slot(PROFILE_CUSTOM_SLOTS - 1U, &warm) != STORAGE_SAVE_FAILED);
    settings_set_last_profile_id(PROFILE_ID_COUNT - 1U);
    profiles_select_id(PROFILE_ID_COUNT - 1U);
    settings_set_finish_beep(setting);
    app_start_profile(host_tick);
    for (unsigned k = 0; k < TRACE_PASSES; ++k) {
        IWDG->KR = 0U;
        uint32_t before = host_tick;
        pass();
        CHECK(host_tick == before + 10U); /* Nothing in the pass waited. */
        trace[k] = (uint8_t)(((GPIOC->ODR & HEAT_CTRL_Pin) ? 1U : 0U) | ((GPIOC->ODR & FAN_CTRL_Pin) ? 2U : 0U) |
                             ((GPIOB->ODR & OPT_CH3_OUT_Pin) ? 4U : 0U) | (IWDG->KR == 0xaaaaU ? 8U : 0U));
        if (!profiles_get_status()->active) /* Hot now, so that the fan is asked for while the tune plays. */
            host_adc[0] = host_adc[2] = 376U;
    }
    CHECK(profiles_get_status()->completed && supervisor_stop()->cause == STOP_NONE);
}

static void a_tune_changes_no_output_and_holds_up_nothing(void)
{
    static uint8_t quiet[TRACE_PASSES], with[TRACE_PASSES];
    trace_a_run(SETTINGS_BEEP_OFF, quiet);
    unsigned seen = 0U;
    for (unsigned k = 0; k < TRACE_PASSES; ++k)
        seen |= quiet[k];
    CHECK((seen & 11U) == 11U); /* The run heated, cooled and fed the watchdog. */
    for (unsigned i = 0; i < RULED_COUNT; ++i) {
        forget();
        trace_a_run(RULED[i].number, with);
        CHECK(heard.count >= RULED[i].count); /* The tune did play. */
        CHECK_BYTES(with, quiet, sizeof quiet);
    }
}

/* The last count pulses are short beeps, whole and apart: the first starts after the silence a handover has. */
static bool ends_with_short_beeps(unsigned count)
{
    bool same = heard.count > count && heard.gap[heard.count - count - 1U] >= HANDOVER_PASSES;
    for (unsigned i = heard.count - count; same && i < heard.count; ++i)
        same = heard.on[i] == SHORT_PASSES;
    if (!same) {
        fprintf(stderr, "expected %u short beeps apart from what came before, heard %u:", count, heard.count);
        for (unsigned i = 0; i < heard.count; ++i)
            fprintf(stderr, " %u,%u", heard.on[i], heard.gap[i]);
        fprintf(stderr, "\n");
    }
    return same;
}

/* The alarm sounds in full and apart from the tune it takes over from, and after it has been acknowledged a save and a
 * finish tune sound as ever. */
static void stop_and_recover(bool cuts_first_beep)
{
    forget(); /* One trace from here, across the handover. */
    host_adc_fail[6] = 1;
    for (unsigned i = 0; supervisor_stop()->cause == STOP_NONE; ++i) {
        CHECK(i < 1000U);
        pass();
    }
    CHECK(TIM4->CCR4 == 0U); /* The tune is off at once. */
    passes(2000U);
    CHECK(ends_with_short_beeps(3U));
    if (cuts_first_beep) /* The alarm landed in ZELDA's first beep, of 90 passes, and waited only for the silence. */
        CHECK(heard.count == 4U && heard.on[0] < 90U && heard.gap[0] == HANDOVER_PASSES);

    host_adc_fail[6] = 0;
    for (unsigned i = 0; !supervisor_stop()->ready; ++i) {
        CHECK(i < 1000U);
        pass();
    }
    forget();
    tap(OK_START_Pin);
    passes(100U);
    CHECK(supervisor_stop()->cause == STOP_NONE && sounded(0U, 0U));
    open_setup(tap, SET_UNITS);
    tap(OK_START_Pin);
    passes(100U);
    forget();
    tap(OK_START_Pin); /* Saved. */
    passes(100U);
    CHECK(sounded(2U, SHORT_PASSES));
    settings_set_finish_beep(RULED[R_COIN].number);
    forget();
    ui_run_finished(false);
    hear();
    passes(200U);
    CHECK(heard_tune(&RULED[R_COIN], 0U));
}

static void a_stop_during_a_finish_tune(void)
{
    boot();
    settings_set_finish_beep(RULED[R_ZELDA].number);
    bake_to_end();
    passes(20U);
    CHECK(TIM4->CCR4 != 0U);
    stop_and_recover(true);
}

static void a_stop_during_a_preview(void)
{
    boot();
    open_setup(tap, SET_FINISH_BEEP);
    tap(OK_START_Pin);
    tap(UP_Pin);
    tap(UP_Pin); /* BEETHOVEN */
    passes(4U);
    CHECK(TIM4->CCR4 != 0U && settings_get()->finish_beep == 207U);
    stop_and_recover(false);
}

/* Passes until the buzzer sounds: a preview starts after a short silence. */
static void until_sounding(void)
{
    for (unsigned i = 0; TIM4->CCR4 == 0U; ++i) {
        CHECK(i < 100U);
        pass();
    }
}

static void the_menu_steps_through_the_tunes_and_plays_them(void)
{
    boot();
    open_setup(tap, SET_FINISH_BEEP);
    tap(OK_START_Pin);
    passes(100U); /* Past the key's own beep. */
    forget();
    tap(DOWN_Pin); /* Clamped at DEFAULT. */
    tap(UP_Pin);
    passes(100U);
    CHECK(setup_value(2U, "OFF", true) && sounded(0U, 0U));

    for (unsigned i = 0; i < RULED_COUNT; ++i) { /* Up through the tunes, each heard whole. */
        forget();
        tap(UP_Pin);
        CHECK(settings_get()->finish_beep == RULED[i].number && row_names(RULED[i].name, true));
        passes(2000U);
        CHECK(heard_tune(&RULED[i], 0U));
    }
    forget();
    tap(UP_Pin);
    passes(100U);
    CHECK(setup_value(2U, "0.1S", true) && settings_get()->finish_beep == 1U && sounded(0U, 0U));
    tap(DOWN_Pin); /* Down onto ZELDA plays it too. */
    passes(2000U);
    CHECK(row_names("ZELDA", true) && heard_tune(&RULED[R_ZELDA], 0U));

    tap(DOWN_Pin); /* WM TELL */
    tap(DOWN_Pin); /* TETRIS. A step while it sounds plays ROCK YOU instead, after the silence. */
    until_sounding();
    forget();
    tap(DOWN_Pin);
    passes(2000U);
    CHECK(row_names("ROCK YOU", true) && heard.on[0] == 2U && heard.gap[0] == HANDOVER_PASSES);
    CHECK(heard_tune(&RULED[R_ROCK_YOU], 1U));

    tap(UP_Pin); /* TETRIS, WM TELL, ZELDA, then a length, which ends it. */
    tap(UP_Pin);
    tap(UP_Pin);
    until_sounding();
    forget();
    tap(UP_Pin);
    passes(2000U);
    CHECK(settings_get()->finish_beep == 1U && sounded(1U, 2U));

    for (unsigned i = 0; i < RULED_COUNT; ++i) /* Down to BEETHOVEN, then OFF ends it. */
        tap(DOWN_Pin);
    CHECK(row_names("BEETHOVEN", true));
    until_sounding();
    forget();
    tap(DOWN_Pin);
    passes(2000U);
    CHECK(settings_get()->finish_beep == SETTINGS_BEEP_OFF && sounded(1U, 2U));

    /* A held key: no press is new after the first, and the steps run through the tunes into the lengths. */
    forget();
    GPIOB->IDR &= ~UP_Pin;
    for (unsigned i = 0; settings_get()->finish_beep > 200U; ++i) {
        CHECK(i < 1000U);
        pass();
    }
    CHECK(heard.count > 1U);
    forget();
    key(UP_Pin, false);
    passes(2000U);
    CHECK(sounded(0U, 0U));

    settings_set_finish_beep(200U);
    tap(UP_Pin); /* Clamped at the longest length. */
    passes(100U);
    CHECK(settings_get()->finish_beep == 200U && setup_value(2U, "20.0S", true) && sounded(0U, 0U));
}

/* A key already down when the tune starts is not a new press: it does what it does, and its own beep does not take the
 * tune's place. The run's end is called here directly, between the key going down and the press registering; a run
 * that ends by itself changes the screen, which holds such a key over. */
static void a_key_beep_does_not_overwrite_a_tune(void)
{
    boot();
    settings_set_finish_beep(RULED[R_ZELDA].number);
    GPIOB->IDR &= ~OK_START_Pin;
    pass();
    pass();
    forget();
    ui_run_finished(false);
    hear();
    passes(10U);
    CHECK(browsing()); /* The press acted, and that action beeps when nothing longer is sounding. */
    GPIOB->IDR |= OK_START_Pin;
    passes(2000U);
    CHECK(heard_tune(&RULED[R_ZELDA], 0U));
}

static void saving_ends_a_preview_and_beeps(void)
{
    boot();
    open_setup(tap, SET_FINISH_BEEP);
    tap(OK_START_Pin);
    tap(UP_Pin);
    forget();
    tap(UP_Pin); /* BEETHOVEN */
    for (unsigned i = 0; heard.count != 1U || TIM4->CCR4 != 0U; ++i) { /* Into its first gap. */
        CHECK(i < 100U);
        pass();
    }
    forget();
    tap(OK_START_Pin);
    passes(2000U);
    CHECK(sounded(2U, SHORT_PASSES));
    settings_init();
    CHECK(settings_get()->finish_beep == 207U);

    /* Pressed while a beep sounds: one trace across the handover, and the save's first beep stands apart. */
    tap(OK_START_Pin);
    tap(UP_Pin); /* COIN */
    tap(UP_Pin); /* HAIRCUT, whose first beep is long. */
    until_sounding();
    forget();
    tap(OK_START_Pin);
    passes(2000U);
    CHECK(heard.count == 3U && heard.on[0] == 2U && heard.gap[0] == HANDOVER_PASSES);
    CHECK(ends_with_short_beeps(2U));
}

int main(void)
{
    int failed = test_case("a profile's and a bake's end sound as FINISH BEEP says", run_and_bake_end_sound_as_set);
    failed |= test_case("a tune ends with three beeps whatever the setting", a_tune_ends_as_it_always_has);
    failed |= test_case("a stop alarm ends a long finish beep and sounds in full",
                        a_stop_alarm_ends_a_long_finish_beep);
    failed |= test_case("a new run ends a long finish beep", a_new_run_ends_a_long_finish_beep);
    failed |= test_case("the tune table is the ruled one, in name order", the_tune_table_is_sound);
    failed |= test_case("each tune sounds as ruled, once", each_tune_sounds_as_ruled);
    failed |= test_case("late passes lose no beep and do not stretch a tune", late_passes_cost_no_beep);
    failed |= test_case("a tune changes no output and holds up nothing", a_tune_changes_no_output_and_holds_up_nothing);
    failed |= test_case("a stop during a finish tune sounds the alarm", a_stop_during_a_finish_tune);
    failed |= test_case("a stop during a preview sounds the alarm", a_stop_during_a_preview);
    failed |= test_case("the menu steps through the tunes and plays them", the_menu_steps_through_the_tunes_and_plays_them);
    failed |= test_case("saving ends a preview and beeps as a save", saving_ends_a_preview_and_beeps);
    failed |= test_case("a key's beep does not overwrite a tune", a_key_beep_does_not_overwrite_a_tune);
    failed |= test_case("a number with no tune shows DEFAULT", a_number_with_no_tune_shows_default);
    static const struct { uint16_t pin; const char *name; } keys[] = {
        {OK_START_Pin, "OK"}, {DOWN_Pin, "DOWN"}, {UP_Pin, "UP"},
    };
    for (unsigned i = 0; i < 3U; ++i) {
        static const struct { const char *what; void (*run)(void); } per_key[] = {
            {"a new press ends a long finish beep", a_new_press_ends_a_long_finish_beep},
            {"a new press ends it on the main menu", a_new_press_ends_it_on_the_main_menu},
            {"a held key does not end a finish beep", a_held_key_does_not_end_a_finish_beep},
        };
        for (unsigned k = 0; k < 3U; ++k) {
            char name[64];
            snprintf(name, sizeof name, "%s: %s", keys[i].name, per_key[k].what);
            pressed = keys[i].pin;
            failed |= test_case(name, per_key[k].run);
        }
    }
    failed |= test_case("a key does not change the default beeps", a_key_does_not_change_the_default_beeps);
    failed |= test_case("a save beeps as before", a_save_beeps_as_before);
    failed |= test_case("the SETUP row shows the setting and a factory reset gives DEFAULT",
                        the_row_shows_the_setting_and_a_reset_restores_default);
    return failed;
}
