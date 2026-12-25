#include "supervisor.h"
#include "board_heat_private.h"
#include "profiles.h"
#include "serial_log.h"
#ifdef FREEZE_CHECK
#include "freeze_check.h"
#endif
#include <stdlib.h>
#include <string.h>

#define CRASH_MAGIC 0x962afe00U

#define FACTORY_RECORD 0x962fac70U
#define MAX_PROFILE_MS 4800000U
#define MAX_TARGET_C_X10 2600
#define MAX_PROFILE_PAUSE_MS 600000U
#define HOLD_WARMUP_MS 3600000U
#define MAX_BAKE_MS 43200000U
/* The fan blows on the left probe, so a fast cool-down can take the sides past 60 C apart with both probes right.
 * While the fan cools and both sides fall, that is an alert with the heat off, not a stop. The figures are
 * from the logged fall of a LOWTEMP SNBI run at PROFILE FAN 100; the times are requirement times. A slower fall, as
 * some simulated ovens have at a lower PROFILE FAN, can miss them and then stops. */
#define FALL_STEP_C_X10 10       /* A new low is 1 C under the last one, well above the readings' flicker. */
#define FALL_RISE_C_X10 60       /* A side this far above its lowest rises: the right climbed 2.7 C at first. */
#define FALL_SIDE_MS 20000U      /* For each side: the right went 8 s without a new low. */
#define FALL_AVERAGE_MS 8000U    /* The average: 3 s in the fall, 4.9 s when the fan came back after 8 s off. */
#define GAP_CLOSE_MS 30000U      /* Without the fan the gap must go on closing. No log shows how fast it does. */
/* A side whose raw code stays put is not falling. The longest a printed reading over 60 C stood in the logs: 7 s
 * with the fan on in cooldowns, and 18 s, longer than this limit, with fan and heat off in a 75 C hold. */
#define FALL_STILL_MS SUPERVISOR_STILL_HEAT_MS
/* The probes lag the fan: a gap may first pass 60 C this long after a fan that was cooling has stopped. The logged
 * fall's gap widened by 10 C in the 8 s after it. A requirement time. */
#define FAN_LAG_MS 10000U
/* One probe stopped in a profile's climb: the setpoint has risen this far, and the other side's reading this far,
 * with not one change of its code. In degrees climbed, so no oven's speed counts. */
#define CLIMB_SETPOINT_C_X10 100
#define CLIMB_OTHER_C_X10 50
/* A setpoint that rises further than this from one cycle to the next has jumped, as the aim does when a rise
 * starts. The other side's rise then counts from the jump: what it gained before says nothing of this climb. The
 * jump itself counts as climbed, for a short step out of a soak is nothing else. */
#define CLIMB_JUMP_C_X10 50

_Static_assert(MAX_PROFILE_MS >= PROFILE_MAX_STEPS * PROFILE_MAX_STEP_SECONDS * 1000U,
               "supervisor duration must cover all steps");
_Static_assert(MAX_PROFILE_MS >= PROFILE_MAX_SEGMENTS * PROFILE_CURVE_INTERVAL_MS,
               "supervisor duration must cover all curve segments");

static volatile uint32_t crash_record __attribute__((section(".noinit")));
static supervisor_stop_t stop;
static supervisor_cycle_t last;
static uint32_t last_cycle, run_start, last_rise, off_start, low_start[2];
static uint32_t last_feed, flash_budget_used;
static uint32_t run_limit_ms, pause_start, paused_ms;
static bool run_active, profile_run, run_paused;
static uint32_t reset_flags;
static int16_t profile_peak_target;
static int16_t ceiling[2], low[2], heat_average;
static unsigned bad[2], bad_cj, disagreement, closed;
static bool low_valid[2], watchdog_started, heat_on;
static uint16_t still_code[2];
static uint32_t still_ms, still_heat_ms;
static bool still_restart, code_moved;
static supervisor_still_t still;
/* A value on its way down: its last new low, and when that was. */
typedef struct {
    int16_t mark;
    uint32_t at;
} fall_t;
static fall_t side_fall[2], average_fall, gap_fall;
static int16_t side_lowest[2], side_from[2]; /* The sides' lowest since the fan came on, and where they were then. */
static bool fan_fall, fan_saw_close, gap_closing, excused;
static bool fan_lag; /* The fan's last cycle had both sides down and falling, within the limit; no heat since. */
static uint32_t fan_stopped;
static uint16_t side_code[2];
static uint32_t side_code_since[2];
/* For each side, its code, and the setpoint and the other side's uncalibrated reading where its climb is counted
 * from: at the last change of that code, or the setpoint's last fall; the reading also at its last jump.
 * INT16_MAX: at the next readable cycle. */
static int16_t climb_setpoint[2], climb_other[2], climb_last_setpoint;
static uint16_t climb_code[2];

void safety_early_heat_off(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_IOPCEN;
    (void)RCC->APB2ENR;
    GPIOC->BSRR = (uint32_t)HEAT_CTRL_Pin << 16;
    GPIOC->CRH = (GPIOC->CRH & ~(0xfU << 28)) | (0x2U << 28);
}

void safety_crash(stop_cause_t reason)
{
    safety_early_heat_off();
    crash_record = CRASH_MAGIC | (uint32_t)reason;
    NVIC_SystemReset();
}

static void latch(stop_cause_t cause, stop_side_t side)
{
    if (stop.cause == STOP_NONE || (cause == STOP_STUCK && stop.cause != STOP_STUCK)) {
        stop = (supervisor_stop_t){cause, side, false};
        serial_log_stop(cause, side, false);
    }
}

void safety_factory_reset(void)
{
    if (stop.cause == STOP_NONE) {
        safety_early_heat_off();
        crash_record = FACTORY_RECORD;
        NVIC_SystemReset();
    }
}

bool supervisor_init(uint32_t now)
{
    uint32_t reset = RCC->CSR;
    reset_flags = reset;
    uint32_t record = crash_record;
    crash_record = 0;
    RCC->CSR |= RCC_CSR_RMVF;

    stop = (supervisor_stop_t){0};
    memset(&last, 0, sizeof last);
    memset(bad, 0, sizeof bad);
    bad_cj = 0;
    memset(low_valid, 0, sizeof low_valid);
    disagreement = 0;
    heat_on = false;
    run_active = profile_run = run_paused = false;
    still = (supervisor_still_t){0};
    still_restart = true;
    fan_fall = excused = fan_lag = false;
    side_code_since[0] = side_code_since[1] = now;
    last_cycle = off_start = run_start = now;

    if ((reset & RCC_CSR_SFTRSTF) && (record & ~0xffU) == CRASH_MAGIC &&
        (record & 0xffU) >= STOP_NMI && (record & 0xffU) <= STOP_ERROR)
        latch((stop_cause_t)(record & 0xffU), SIDE_BOTH);
    else if (reset & (RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF))
        latch(STOP_WATCHDOG, SIDE_BOTH);

    /* About two seconds at nominal 40 kHz LSI. This bound is a safety requirement. */
    DBGMCU->CR &= ~DBGMCU_CR_DBG_IWDG_STOP;
    IWDG->KR = 0xcccc;
    IWDG->KR = 0x5555;
    IWDG->PR = 4; /* /64 */
    IWDG->RLR = 1249;
    while (IWDG->SR != 0U) {
        /* The running watchdog bounds this wait. */
    }
    IWDG->KR = 0xaaaa;
    watchdog_started = true;
    last_feed = now;
    flash_budget_used = 0U;
    return stop.cause == STOP_NONE && (reset & RCC_CSR_SFTRSTF) &&
           record == FACTORY_RECORD;
}

static void begin_run(uint32_t now, int16_t target, bool profile, uint32_t limit_ms,
                      int16_t peak_target)
{
    if (run_active || stop.cause != STOP_NONE)
        return;
    run_active = true;
    profile_run = profile;
    if (target > MAX_TARGET_C_X10)
        target = MAX_TARGET_C_X10;
    profile_peak_target = peak_target > MAX_TARGET_C_X10 ? MAX_TARGET_C_X10 : peak_target;
    run_paused = false;
    paused_ms = 0U;
    run_start = now;
    run_limit_ms = limit_ms;
    disagreement = 0;
    still = (supervisor_still_t){0};
    still_restart = true;
    fan_fall = excused = fan_lag = false;
    for (unsigned i = 0; i < 2; ++i) {
        ceiling[i] = last.calibrated[i] > target ? last.calibrated[i] : target;
        climb_setpoint[i] = INT16_MAX;
    }
}

void supervisor_begin_run(uint32_t now, int16_t target, uint32_t bake_ms)
{
    if (bake_ms > MAX_BAKE_MS)
        bake_ms = MAX_BAKE_MS;
    begin_run(now, target, false, bake_ms + HOLD_WARMUP_MS, target);
}

void supervisor_begin_profile(uint32_t now, int16_t target, uint32_t length_ms,
                              int16_t peak_target)
{
    if (length_ms > MAX_PROFILE_MS)
        length_ms = MAX_PROFILE_MS;
    if (target > peak_target)
        target = peak_target;
    begin_run(now, target, true, length_ms + PROFILE_WAIT_MAX_MS + PROFILE_PREHEAT_MAX_MS, peak_target);
}

void supervisor_begin_tune(uint32_t now, int16_t target)
{
    begin_run(now, target, false, SUPERVISOR_TUNE_MS, target);
}

/* Only application button transitions reach this API. The cycle engine
 * supplies neither pause state nor a revised deadline.
 */
void supervisor_set_profile_paused(uint32_t now, bool paused)
{
    if (!run_active || !profile_run || run_paused == paused)
        return;
    if (paused)
        pause_start = now;
    else
    {
        paused_ms += now - pause_start;
        if (paused_ms > MAX_PROFILE_PAUSE_MS)
            latch(STOP_TIME, SIDE_BOTH);
    }
    run_paused = paused;
}

void supervisor_end_run(void)
{
    run_active = false;
    run_paused = false;
    excused = fan_lag = false;
}

/* Both probes stuck at once look exactly like a steady oven, and heating a steady oven that is not steady
 * overheats it. Independent of the model and of every stored constant. */
static void watch_codes(uint32_t interval, const uint16_t code[2])
{
    if (still_restart || code[0] != still_code[0] || code[1] != still_code[1]) {
        still_restart = false;
        still_code[0] = code[0];
        still_code[1] = code[1];
        still_ms = still_heat_ms = 0U;
        return;
    }
    if (heat_on) /* What the last step enabled, which is what the interval since then had. */
        still_heat_ms += interval;
    /* A pause stops this clock and nothing else: the heat given before it, its last cycle included, stays. */
    if (!run_paused)
        still_ms += interval;
    if (still_ms > still.longest_ms)
        still.longest_ms = still_ms;
    if (still_heat_ms > still.most_heat_ms)
        still.most_heat_ms = still_heat_ms;
    if (still_ms >= SUPERVISOR_STILL_MS || still_heat_ms >= SUPERVISOR_STILL_HEAT_MS)
    {
        code_moved = false;
        latch(STOP_PROBE, SIDE_BOTH);
    }
}

/* One probe stuck in a profile's climb holds the average down, and the run heats on to make it up: the rule above
 * needs both. A side at code 0 is left out: a healthy probe stays there until the chamber is above its amplifier's
 * floor while the other side rises, and one that is dead there parts from the other side by 60 C. A code that still
 * flickers is never seen as stuck. The codes are those of readable cycles only, so that a sample that failed is no
 * change. */
static void watch_climb(const supervisor_cycle_t *c)
{
    bool jumped = c->target - climb_last_setpoint > CLIMB_JUMP_C_X10;
    if (c->target < climb_last_setpoint)
        climb_setpoint[0] = climb_setpoint[1] = INT16_MAX;
    climb_last_setpoint = c->target;
    for (unsigned i = 0; i < 2; ++i) {
        if (climb_setpoint[i] == INT16_MAX || c->code[i] != climb_code[i]) {
            climb_code[i] = c->code[i];
            climb_setpoint[i] = c->target;
            climb_other[i] = c->uncalibrated[!i]; /* A calibration setting is no rise. */
        } else if (jumped) {
            climb_other[i] = c->uncalibrated[!i];
        } else if (c->code[i] != 0U && c->target - climb_setpoint[i] >= CLIMB_SETPOINT_C_X10 &&
                   c->uncalibrated[!i] - climb_other[i] >= CLIMB_OTHER_C_X10) {
            latch(STOP_PROBE, i == 0 ? SIDE_LEFT : SIDE_RIGHT);
        }
    }
}

static bool sides_disagree(const supervisor_cycle_t *c)
{
    return abs(c->calibrated[0] - c->calibrated[1]) > 600 ||
           abs(c->uncalibrated[0] - c->uncalibrated[1]) > 600;
}

/* True while value has made a new low within the past limit_ms. */
static bool still_falls(fall_t *fall, uint32_t now, int value, uint32_t limit_ms)
{
    if (value <= fall->mark - FALL_STEP_C_X10)
        *fall = (fall_t){(int16_t)value, now};
    return now - fall->at <= limit_ms;
}

static void excuse(void)
{
    if (!excused)
        serial_log_sides_apart();
    excused = true;
}

/* For a cycle of a run: whether sides more than 60 C apart are the fan's cooling, and so no stop. Excused from
 * the first such cycle, the gap stays excused, fan on or off, until it has been within the limit for three
 * cycles, so that a flicker at the limit neither lets the heat on nor stops a gap that is closing. It can only
 * begin under a cooling fan, a profile's pulses not breaking it (see fan_cooling), that has seen the sides within
 * the limit, or within FAN_LAG_MS after such a fan stops that had both sides falling within the limit, no heat
 * asked for since: a gap that was there before is a fault. */
static bool fan_excuses(uint32_t now, const supervisor_cycle_t *c, int16_t average)
{
    bool fan = c->fan_cooling && !c->heat_request;
    if (!fan) {
        if (fan_fall)
            fan_stopped = now; /* The first cycle without it. */
        fan_fall = false;
    }
    fan_lag &= !heat_on && !c->heat_request;
    if (!c->cj_valid || !c->valid[0] || !c->valid[1]) {
        fan_lag &= !fan; /* A fan that cannot be watched leaves no window. */
        return false;
    }
    bool apart = sides_disagree(c);
    bool falling = fan;
    if (fan) {
        if (!fan_fall) {
            fan_fall = true;
            fan_saw_close = false;
            average_fall = (fall_t){average, now};
            for (unsigned i = 0; i < 2; ++i) {
                side_fall[i] = (fall_t){c->calibrated[i], now};
                side_lowest[i] = side_from[i] = c->calibrated[i];
            }
        }
        if (!still_falls(&average_fall, now, average, FALL_AVERAGE_MS))
            falling = false;
        for (unsigned i = 0; i < 2; ++i) {
            if (c->calibrated[i] < side_lowest[i])
                side_lowest[i] = c->calibrated[i];
            if (!still_falls(&side_fall[i], now, c->calibrated[i], FALL_SIDE_MS) ||
                c->calibrated[i] - side_lowest[i] >= FALL_RISE_C_X10)
                falling = false;
        }
        fan_saw_close |= !apart;
        /* The window needs a fall that was seen: a fan's first cycle only counts as falling. */
        fan_lag = falling && !apart && side_from[0] - side_lowest[0] >= FALL_STEP_C_X10 &&
                  side_from[1] - side_lowest[1] >= FALL_STEP_C_X10;
    }
    if (!apart) {
        if (excused && ++closed >= 3U)
            excused = false;
        return false;
    }
    closed = 0U;

    int gap = abs(c->calibrated[0] - c->calibrated[1]);
    int uncalibrated = abs(c->uncalibrated[0] - c->uncalibrated[1]);
    if (uncalibrated > gap)
        gap = uncalibrated;
    if (!fan) {
        if (!excused && fan_lag && now - fan_stopped <= FAN_LAG_MS) {
            excuse();
            gap_fall = (fall_t){(int16_t)gap, now};
            gap_closing = false;
        }
        /* The probes lag the fan, so the gap may still widen after it stops. Closing counts from its widest, and
         * from the first new low on only lower ones count, so the excuse cannot go on for ever. */
        if (!gap_closing && gap > gap_fall.mark)
            gap_fall.mark = (int16_t)gap;
        gap_closing |= gap <= gap_fall.mark - FALL_STEP_C_X10;
        return excused && still_falls(&gap_fall, now, gap, GAP_CLOSE_MS);
    }
    if (!falling || !(excused || fan_saw_close))
        return false;
    excuse();
    gap_fall = (fall_t){(int16_t)gap, now}; /* The fan widens it: closing counts from when the fan stops. */
    gap_closing = false;
    return true;
}

static bool stuck(const supervisor_cycle_t *c, unsigned side)
{
    return low_valid[side] && c->uncalibrated[side] - low[side] >= 200;
}

static bool cause_clear(const supervisor_cycle_t *c)
{
    /* Seen at any step since a frozen-code stop, a code off its frozen value shows that the probe works. */
    if (c->code[0] != still_code[0] || c->code[1] != still_code[1])
        code_moved = true;
    if (!c->cj_valid || c->cj_hot || !c->valid[0] || !c->valid[1] ||
        c->peak[0] > 2800 || c->peak[1] > 2800)
        return false;

    unsigned hotter = c->calibrated[1] > c->calibrated[0];
    switch (stop.cause) {
    case STOP_ABOVE_TARGET:
        return c->calibrated[hotter] <= ceiling[hotter] + 300;
    case STOP_STUCK:
        return !stuck(c, 0) && !stuck(c, 1);
    case STOP_DISAGREE:
        return !sides_disagree(c);
    case STOP_PROBE:
        return stop.side != SIDE_BOTH || code_moved; /* Only frozen codes stop both sides. */
    default:
        return true;
    }
}

bool supervisor_step(uint32_t now, const supervisor_cycle_t *c)
{
    uint32_t interval = now - last_cycle;
    bool timely = interval <= 1000U;
    last_cycle = now;
    last = *c;
    bool readable = c->cj_valid && c->valid[0] && c->valid[1];
    unsigned hotter = c->calibrated[1] > c->calibrated[0];
    int16_t average = (int16_t)((c->calibrated[0] + c->calibrated[1]) / 2);

    bool cj_bad = !c->cj_valid || c->cj_hot;
    bad_cj = cj_bad ? bad_cj + (bad_cj < 3) : 0;
    if (bad_cj >= 3)
        latch(STOP_CJ, SIDE_CJ);

    for (unsigned i = 0; i < 2; ++i) {
        stop_side_t side = i == 0 ? SIDE_LEFT : SIDE_RIGHT;
        if (c->code[i] != side_code[i]) { /* Kept in every cycle: its age counts from before an excuse. */
            side_code[i] = c->code[i];
            side_code_since[i] = now;
        }
        if (c->cj_valid && c->valid[i] && c->peak[i] > 2800)
            latch(STOP_OVERTEMP, side);
        bad[i] = c->valid[i] ? 0 : bad[i] + (bad[i] < 3);
        if (bad[i] >= 3)
            latch(STOP_PROBE, side);
        if (!heat_on && now - off_start >= 45000U && c->cj_valid && c->valid[i]) {
            if (!low_valid[i] || c->uncalibrated[i] < low[i]) {
                low[i] = c->uncalibrated[i];
                if (!low_valid[i])
                    low_start[i] = now;
                low_valid[i] = true;
            }
            if (stuck(c, i))
                latch(STOP_STUCK, side);
        }
    }

    if (c->heating) {
        int16_t target = c->target;
        int16_t limit = profile_run ? profile_peak_target : MAX_TARGET_C_X10;
        if (target > limit)
            target = limit;
        for (unsigned i = 0; i < 2; ++i) {
            if (target > ceiling[i])
                ceiling[i] = target;
        }
        if (readable && c->calibrated[hotter] > ceiling[hotter] + 300)
            latch(STOP_ABOVE_TARGET, hotter ? SIDE_RIGHT : SIDE_LEFT);
        if (readable && heat_on) {
            if (average < heat_average)
                heat_average = average;
            if (average - heat_average >= 50) {
                last_rise = now;
                heat_average = average;
            } else if (now - last_rise >= 60000U) {
                latch(STOP_NO_RISE, SIDE_BOTH);
            }
        }
        bool cooling = fan_excuses(now, c, average);
        if (excused && (now - side_code_since[0] >= FALL_STILL_MS || now - side_code_since[1] >= FALL_STILL_MS))
            latch(STOP_DISAGREE, SIDE_BOTH);
        disagreement = readable && sides_disagree(c) && !cooling
            ? disagreement + (disagreement < 3) : 0;
        if (disagreement >= 3)
            latch(STOP_DISAGREE, SIDE_BOTH);
    } else {
        disagreement = 0;
        fan_fall = excused = fan_lag = false;
    }

    if (run_active) {
        uint32_t total_pause_ms = paused_ms + (run_paused ? now - pause_start : 0U);
        if (profile_run && c->cannot_follow)
            latch(STOP_CANNOT_FOLLOW, SIDE_BOTH);
        /* Pulsed heat never runs long enough unbroken for the 60 s rule above to see readings that stopped
         * following the oven. */
        if (c->model_lost)
            latch(STOP_NO_RISE, SIDE_BOTH);
        if (stop.cause == STOP_NONE) /* The codes a frozen-code stop saw stay, to compare with. */
            watch_codes(interval, c->code);
        if (profile_run && readable)
            watch_climb(c);
        if (total_pause_ms > MAX_PROFILE_PAUSE_MS || now - run_start - total_pause_ms >= run_limit_ms)
            latch(STOP_TIME, SIDE_BOTH);
    }

    if (!heat_on && stop.cause == STOP_NONE && c->cj_valid) {
        for (unsigned i = 0; i < 2; ++i) {
            if (c->valid[i] && low_valid[i] && now - low_start[i] >= 600000U) {
                low[i] = c->uncalibrated[i];
                low_start[i] = now;
            }
        }
    }

    stop.ready = stop.cause != STOP_NONE && cause_clear(c);
    bool enable = run_active && stop.cause == STOP_NONE && readable && !c->cj_hot && c->heating &&
                  !run_paused && c->heat_request && !excused && watchdog_started && timely && c->control_complete;
    bool fan = stop.cause != STOP_NONE || c->fan_request ||
               (!c->heating && (!readable || c->cj_hot || c->peak[0] > 500 || c->peak[1] > 500));
    if (enable) {
        if (!heat_on) {
            last_rise = now;
            heat_average = average;
            low_valid[0] = low_valid[1] = false;
        }
        board_fan_set(false);
        board_heat_on();
    } else {
        if (heat_on)
            off_start = now;
        board_heat_off();
        board_fan_set(fan);
    }
    heat_on = enable;

#ifdef FREEZE_CHECK
    freeze_check_step(enable && !profile_run);
#endif

    if (watchdog_started && timely && c->control_complete) {
        DBGMCU->CR &= ~DBGMCU_CR_DBG_IWDG_STOP;
        IWDG->KR = 0xaaaa;
        last_feed = now;
        flash_budget_used = 0U;
    }
    return enable;
}

flash_reservation_t supervisor_flash_status(uint32_t now, uint32_t worst_case_ms)
{
    const uint32_t flash_deadline_ms = 500U;
    if (!watchdog_started || worst_case_ms > flash_deadline_ms - flash_budget_used)
        return FLASH_REFUSED;
    if (now - last_feed > flash_deadline_ms - flash_budget_used - worst_case_ms)
        return FLASH_LATE;

    return FLASH_RESERVED;
}

bool supervisor_reserve_flash_time(uint32_t now, uint32_t worst_case_ms)
{
    if (supervisor_flash_status(now, worst_case_ms) != FLASH_RESERVED)
        return false;
    flash_budget_used += worst_case_ms;
    return true;
}

const supervisor_stop_t *supervisor_stop(void) { return &stop; }
const supervisor_still_t *supervisor_still(void) { return &still; }
bool supervisor_sides_apart(void) { return excused; }
uint32_t supervisor_reset_flags(void) { return reset_flags; }

bool supervisor_acknowledge(void)
{
    if (!stop.ready)
        return false;
    serial_log_stop(stop.cause, stop.side, true);
    stop = (supervisor_stop_t){0};
    return true;
}
