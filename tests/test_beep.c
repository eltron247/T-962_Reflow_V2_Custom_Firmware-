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

/* A one-second bake, to the pass it ends on. What is heard then starts with that pass. */
static void bake_to_end(void)
{
    app_start_hold(host_tick, 300, 1000U);
    CHECK(control_get_status()->enabled);
    for (unsigned i = 0; control_get_status()->enabled; ++i) {
        CHECK(i < 10000U); /* Only stops a hung test. */
        forget();
        pass();
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
}

/* A five-second profile in the last custom slot, the same way. */
static void profile_to_end(void)
{
    static const profile_t brief = {.name = "BRIEF", .kind = PROFILE_STEPS, .count = 1, .values = {300, 5}};
    CHECK(profiles_replace_slot(PROFILE_CUSTOM_SLOTS - 1U, &brief) != STORAGE_SAVE_FAILED);
    settings_set_last_profile_id(PROFILE_ID_COUNT - 1U);
    profiles_select_id(PROFILE_ID_COUNT - 1U);
    app_start_profile(host_tick);
    CHECK(profiles_get_status()->active);
    for (unsigned i = 0; profiles_get_status()->active; ++i) {
        CHECK(i < 10000U);
        forget();
        pass();
    }
    CHECK(supervisor_stop()->cause == STOP_NONE && profiles_get_status()->completed);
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
            tap(UP_Pin); /* To MAIN MENU. */
            tap(DOWN_Pin);
            CHECK(main_menu(MENU_RUN));
            passes(100U); /* Past the start guard. */
            CHECK(TIM4->CCR4 != 0U);
            forget();
            tap(OK_START_Pin);
        } else if (way == PANEL_START) {
            tap(UP_Pin);
            CHECK(bake_selection(BAKE_START));
            passes(100U);
            CHECK(TIM4->CCR4 != 0U);
            forget();
            tap(OK_START_Pin);
        } else {
            forget();
            send(way == SERIAL_REFLOW ? "reflow\n" : way == SERIAL_BAKE ? "bake 100\n" : "tune\n");
        }
        CHECK(profiles_get_status()->active || control_get_status()->enabled);
        passes(400U);
        /* A start from the panel has its own two short beeps, the first running on from the finish beep that was
         * still sounding while the press debounced; a serial start is silent. */
        if (way <= PANEL_START)
            CHECK(heard.count == 2U && heard.on[0] == OVER_PASSES && heard.on[1] == SHORT_PASSES);
        else
            CHECK(sounded(0U, 0U));
    }
}

static void a_key_does_not_change_a_finish_beep(void)
{
    boot();
    settings_set_finish_beep(100U);
    bake_to_end();
    tap(OK_START_Pin); /* BACK. */
    CHECK(main_menu(MENU_SELECT));
    tap(OK_START_Pin);
    tap(DOWN_Pin);
    tap(UP_Pin);
    passes(1100U);
    CHECK(sounded(1U, 1000U));
}

/* A save's beeps are never shortened or silenced: with no finish beep at all, and over a long one. */
static void a_save_beeps_as_before(void)
{
    for (unsigned over = 0; over < 2U; ++over) {
        boot();
        settings_set_finish_beep(over ? 250U : SETTINGS_BEEP_OFF);
        if (over)
            bake_to_end();
        if (over)
            tap(OK_START_Pin); /* BACK to MAIN MENU. */
        open_setup(tap, SET_UNITS);
        tap(OK_START_Pin);
        passes(100U);
        forget();
        tap(OK_START_Pin); /* Saved. */
        passes(400U);
        if (over)
            CHECK(heard.count == 2U && heard.on[0] == OVER_PASSES && heard.on[1] == SHORT_PASSES);
        else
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
    failed |= test_case("keys do not change a finish beep", a_key_does_not_change_a_finish_beep);
    failed |= test_case("a save beeps as before", a_save_beeps_as_before);
    failed |= test_case("the SETUP row shows the setting and a factory reset gives DEFAULT",
                        the_row_shows_the_setting_and_a_reset_restores_default);
    return failed;
}
