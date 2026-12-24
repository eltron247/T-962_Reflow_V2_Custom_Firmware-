/* The FINISH BEEP setting: what a run's and a bake's end sound like, and that no other sound is changed by it. */
#include "app.h"
#include "control.h"
#include "profiles.h"
#include "settings.h"
#include "storage.h"
#include "supervisor.h"
#include "ui.h"
#include "test.h"
#include "screen.h"
#include "buzzer.h"
#include "plant.h"

/* A short beep that takes over from a finish beep on the pass the press registers: two passes of debounce first. */
#define OVER_PASSES (SHORT_PASSES + 2U)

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
        {0U, THREE_BEEPS}, {251U, 0U, 0U}, {1U, 1U, 10U}, {25U, 1U, 250U}, {250U, 1U, 2500U},
        {252U, THREE_BEEPS}, {255U, THREE_BEEPS},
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
    static const uint8_t bytes[] = {251U, 250U, 1U};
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
    settings_set_finish_beep(250U);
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
    for (unsigned way = 0; way < START_WAYS; ++way) {
        boot();
        settings_set_finish_beep(250U);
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
    for (unsigned bake = 0; bake < 2U; ++bake) {
        boot();
        settings_set_finish_beep(250U);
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
        CHECK(sounded(1U, 103U + (!bake || pressed == OK_START_Pin ? SHORT_PASSES : 0U)));
    }
}

/* A serial selection takes the result screen to MAIN MENU without a key, so the beep is still sounding there. */
static void a_new_press_ends_it_on_the_main_menu(void)
{
    boot();
    settings_set_finish_beep(250U);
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
 * was taken as a press during the run (UP and DOWN only: OK would stop the run). */
static void a_held_key_does_not_end_a_finish_beep(void)
{
    static const unsigned leads[] = {1U, 2U, 3U, 10U};
    for (unsigned bake = 0; bake < 2U; ++bake) {
        for (unsigned i = 0; i < (pressed == OK_START_Pin ? 3U : 4U); ++i) {
            boot();
            settings_set_finish_beep(250U);
            start_run(bake);
            unsigned length = run_to_end(bake);
            boot(); /* The same run again, now that its length is known. */
            settings_set_finish_beep(250U);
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
            CHECK(sounded(1U, 2500U));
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
        settings_set_finish_beep(after ? 250U : SETTINGS_BEEP_OFF);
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
    CHECK(setup_value(2U, "0.1S", true));
    tap(OK_START_Pin); /* Saved. */
    settings_init();
    CHECK(settings_get()->finish_beep == 1U);
    CHECK(app_factory_reset() != SETTINGS_SAVE_FAILED);
    CHECK(settings_get()->finish_beep == SETTINGS_BEEP_DEFAULT);
    settings_init();
    CHECK(settings_get()->finish_beep == SETTINGS_BEEP_DEFAULT);
}

int main(void)
{
    int failed = test_case("a profile's and a bake's end sound as FINISH BEEP says", run_and_bake_end_sound_as_set);
    failed |= test_case("a tune ends with three beeps whatever the setting", a_tune_ends_as_it_always_has);
    failed |= test_case("a stop alarm ends a long finish beep and sounds in full",
                        a_stop_alarm_ends_a_long_finish_beep);
    failed |= test_case("a new run ends a long finish beep", a_new_run_ends_a_long_finish_beep);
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
