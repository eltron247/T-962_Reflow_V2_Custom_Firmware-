#include "app.h"
#include "supervisor.h"
#include "test.h"
#include "screen.h"
#include <setjmp.h>

static jmp_buf frozen;
static unsigned waits, off_writes_before_freeze;
static uint32_t expected_freeze_tick;

static bool heat(void)
{
    return (HEAT_CTRL_GPIO_Port->ODR & HEAT_CTRL_Pin) != 0;
}

/* Host HAL stand-in for the Cortex-M wait instruction. */
void __WFI(void)
{
    CHECK(host_tick == expected_freeze_tick + waits * 250U);
    CHECK(heat());
    CHECK(host_heat_off_writes == off_writes_before_freeze);
    CHECK(IWDG->KR == 0U);
    host_tick += 250U;
    (void)host_usart_step();
    if (++waits == 12U) {
        CHECK(heat() && IWDG->KR == 0U);
        longjmp(frozen, 1);
    }
}

static void expect_freeze_at(uint32_t tick)
{
    expected_freeze_tick = tick;
    off_writes_before_freeze = host_heat_off_writes;
    IWDG->KR = 0U;
}

static void boot(void)
{
    host_adc[6] = 1992;
    app_init();
}

static void step(uint32_t ms)
{
    host_tick += ms;
    app_task(host_tick);
}

static void heated_cycles(unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        step(250U);
        CHECK(heat() && IWDG->KR == 0xaaaa);
        CHECK(waits == 0U);
    }
}

static void button(uint16_t pin, bool pressed)
{
    if (pressed)
        GPIOB->IDR &= ~pin;
    else
        GPIOB->IDR |= pin;
    step(10U);
    step(20U);
}

static void tap(uint16_t pin)
{
    button(pin, true);
    button(pin, false);
}

/* The banner sits in row 7, except on MAIN MENU, which uses all of row 7, and on a graph screen, whose side
 * column it keeps clear of. */
static void check_banner_at(unsigned x, unsigned page)
{
    static const uint8_t banner[] = {
        0x7f,0x09,0x09,0x09,0x01,0, 0x7f,0x09,0x19,0x29,0x46,0,
        0x7f,0x49,0x49,0x49,0x41,0, 0x7f,0x49,0x49,0x49,0x41,0,
        0x61,0x51,0x49,0x45,0x43,0, 0x7f,0x49,0x49,0x49,0x41,0,
        0,0,0,0,0,0, 0x3e,0x41,0x41,0x41,0x22,0,
        0x7f,0x08,0x08,0x08,0x7f,0, 0x7f,0x49,0x49,0x49,0x41,0,
        0x3e,0x41,0x41,0x41,0x22,0, 0x7f,0x08,0x14,0x22,0x41,0
    };
    CHECK_BYTES(&host_lcd[page][x], banner, sizeof banner);
}

static void check_banner(void)
{
    check_banner_at(56U, 7U);
}

static void check_menu_banner(void)
{
    check_banner_at(56U, 1U);
}

static void manual_hold(void)
{
    boot();
    check_menu_banner();
    step(500U);
    tap(UP_Pin);       /* MANUAL TARGET */
    tap(OK_START_Pin);
    tap(DOWN_Pin); /* TIME */
    tap(DOWN_Pin);     /* START HOLD */
    check_banner();
    static const uint8_t selected_start[] = {0xb9, 0xb6, 0xb6, 0xb6, 0xce};
    CHECK_BYTES(&host_lcd[4][12], selected_start, sizeof selected_start);
    step(500U);
    tap(OK_START_Pin);
    heated_cycles(1);
    expected_freeze_tick = host_tick + 5000U;
    heated_cycles(19);
    expect_freeze_at(expected_freeze_tick);
    if (setjmp(frozen) == 0) {
        step(250U);
        CHECK(false);
    }
    CHECK(waits == 12U && host_tick == expected_freeze_tick + 3000U);
}

static void exact_boundary_across_wrap(void)
{
    supervisor_cycle_t cycle = {.valid = {true, true}, .cj_valid = true,
        .heating = true, .heat_request = true, .control_complete = true};
    host_tick = UINT32_MAX - 1000U;
    supervisor_init(host_tick);
    supervisor_begin_run(host_tick, 0, 0);
    CHECK(supervisor_step(host_tick, &cycle));
    for (unsigned i = 0; i < 19U; ++i) {
        host_tick += 250U;
        CHECK(supervisor_step(host_tick, &cycle));
    }
    host_tick += 249U;
    CHECK(supervisor_step(host_tick, &cycle));
    CHECK(waits == 0U);
    expect_freeze_at(++host_tick);
    if (setjmp(frozen) == 0) {
        supervisor_step(host_tick, &cycle);
        CHECK(false);
    }
    CHECK(waits == 12U);
}

static void interrupted_heat(void)
{
    boot();
    app_toggle_heat_force(host_tick);
    heated_cycles(20); /* 4750 ms since heat came on. */
    app_toggle_heat_force(host_tick);
    CHECK(!heat());
    /* Restart without an intervening supervisor cycle observing the low pin. */
    app_toggle_heat_force(host_tick);
    heated_cycles(20);
    expect_freeze_at(host_tick + 250U);
    if (setjmp(frozen) == 0) {
        step(250U);
        CHECK(false);
    }
    CHECK(waits == 12U);
}

static void profile_heat(void)
{
    boot();
    app_toggle_profile(host_tick);
    heated_cycles(26);
    CHECK(profiles_get_status()->active && supervisor_stop()->cause == STOP_NONE);
    check_banner_at(36U, 7U);
    CHECK(run_pause("PAUSE", true));
    CHECK(run_abort(false));
    CHECK(small_text(109, 1, "SET C", false) && small_text(109, 17, "ACT C", false));
    CHECK(host_lcd[6][13] != 0U); /* Start of the measured trace. */
}

static void watchdog_reset_stop(void)
{
    boot();
    for (unsigned i = 0; i < 24U; ++i)
        step(250U);
    CHECK(!heat() && waits == 0U);

    RCC->CSR = RCC_CSR_IWDGRSTF;
    HEAT_CTRL_GPIO_Port->ODR |= HEAT_CTRL_Pin;
    GPIOB->IDR &= ~OK_START_Pin;
    boot();
    CHECK(!heat() && supervisor_stop()->cause == STOP_WATCHDOG);
    for (unsigned i = 0; i < 24U; ++i)
        step(250U);
    CHECK(!heat() && waits == 0U);
    CHECK(supervisor_stop()->cause == STOP_WATCHDOG && supervisor_stop()->ready);
    check_banner();
    static const uint8_t watchdog_prefix[] = {0x3f,0x40,0x38,0x40,0x3f};
    static const uint8_t press_prefix[] = {0x7f,0x09,0x09,0x09,0x06};
    CHECK_BYTES(host_lcd[2], watchdog_prefix, sizeof watchdog_prefix);
    CHECK_BYTES(host_lcd[6], press_prefix, sizeof press_prefix);
    button(OK_START_Pin, false);
    CHECK(supervisor_stop()->cause == STOP_WATCHDOG);
    tap(OK_START_Pin);
    CHECK(supervisor_stop()->cause == STOP_NONE && !heat());
    CHECK(main_menu(MENU_SELECT));
    check_menu_banner();
}

static void custom_save_feedback(void)
{
    static const uint8_t not_saved[] = {
        0x7f,0x02,0x0c,0x10,0x7f,0, 0x3e,0x41,0x41,0x41,0x3e,0,
        0x01,0x01,0x7f,0x01,0x01,0, 0,0,0,0,0,0, 0x46,0x49,0x49,0x49,0x31,0,
        0x7e,0x11,0x11,0x11,0x7e,0, 0x1f,0x20,0x40,0x20,0x1f,0,
        0x7f,0x49,0x49,0x49,0x41,0, 0x7f,0x41,0x41,0x22,0x1c,0
    };
    static const uint8_t saved[] = {
        0x46,0x49,0x49,0x49,0x31,0, 0x7e,0x11,0x11,0x11,0x7e,0,
        0x1f,0x20,0x40,0x20,0x1f,0
    };
    boot();
    tap(OK_START_Pin); /* SELECT PROFILE, at SAC305. */
    for (unsigned i = 0; i < 3U; ++i)
        tap(DOWN_Pin); /* CUSTOM 1. */
    tap(OK_START_Pin); /* USE, EDIT, BACK. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* EDIT. */
    tap(DOWN_Pin);
    tap(OK_START_Pin); /* Enter TEMP. */
    tap(UP_Pin);
    host_flash_fail_erase = 1;
    tap(OK_START_Pin);
    CHECK_BYTES(host_lcd[7], not_saved, sizeof not_saved);
    check_banner();

    host_flash_fail_erase = 0;
    tap(OK_START_Pin); /* Enter TEMP again. */
    tap(UP_Pin);
    tap(OK_START_Pin); /* Save the next change. */
    CHECK_BYTES(host_lcd[7], saved, sizeof saved);
    check_banner();
}

int main(void)
{
    int failed = test_case("freeze check through the manual hold UI", manual_hold);
    failed |= test_case("freeze check at 5000 ms across HAL tick wrap", exact_boundary_across_wrap);
    failed |= test_case("freeze check restarts after heat drops between cycles", interrupted_heat);
    failed |= test_case("freeze check ignores sustained profile heat", profile_heat);
    failed |= test_case("freeze check stays idle and shows the latched watchdog stop", watchdog_reset_stop);
    failed |= test_case("freeze banner leaves both custom save results visible", custom_save_feedback);
    return failed;
}
