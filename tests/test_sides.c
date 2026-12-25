/* The two sides may be more than 60 C apart while the fan cools and both sides fall, a profile's fan through the off
 * part of its pulses too. That is an alert with the heat off; everywhere else it is the stop it was. Cycles are
 * 250 ms of simulated time, so a count of cycles here is one of the firmware's requirement times. */
#include "plant.h"
#include "screen.h"
#include "sensors.h"
#include "settings.h"
#include "tune_ovens.h"

static bool heating_pin(void) { return (GPIOC->ODR & HEAT_CTRL_Pin) != 0U; }

/* ---- The supervisor alone. Temperatures are in tenths of a degree. ---- */

static supervisor_cycle_t c;
static uint32_t now;
static double left, right; /* What feed() reads. The right probe reads offset tenths high before calibration. */
static int offset;
static bool frozen[2]; /* A probe whose raw code stands still, whatever its reading does. */

static void cycle_reset(void)
{
    c = (supervisor_cycle_t){.valid = {true, true}, .cj_valid = true, .heating = true, .control_complete = true,
                             .target = 2500};
    now = 0;
    offset = 0;
    frozen[0] = frozen[1] = false;
}

/* One cycle with these requests. */
static bool step_with(bool fan_on, bool cooling, bool heat_wanted)
{
    c.calibrated[0] = (int16_t)lround(left);
    c.calibrated[1] = (int16_t)lround(right);
    c.uncalibrated[0] = c.calibrated[0];
    c.uncalibrated[1] = (int16_t)(c.calibrated[1] + offset);
    for (unsigned i = 0; i < 2; ++i) {
        c.peak[i] = c.calibrated[i] > c.uncalibrated[i] ? c.calibrated[i] : c.uncalibrated[i];
        c.code[i] ^= frozen[i] ? 0U : 1U;
    }
    c.fan_request = fan_on;
    c.fan_cooling = cooling;
    c.heat_request = heat_wanted;
    bool enabled = supervisor_step(now += 250U, &c);
    CHECK(enabled == heating_pin() && !(heating_pin() && fan_pin()));
    return enabled;
}

/* With the fan the heater is not asked for; without it, it is. */
static bool feed(bool fan_on) { return step_with(fan_on, fan_on, !fan_on); }

static bool apart(void)
{
    return abs(c.calibrated[0] - c.calibrated[1]) > 600 || abs(c.uncalibrated[0] - c.uncalibrated[1]) > 600;
}

/* A hold run with the sides 40 C apart, both hot enough to fall a long way. */
static void start_run(void)
{
    cycle_reset();
    left = 1600.0;
    right = 2000.0;
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    CHECK(feed(false));
}

/* The fan cools, the left by 4 C/s and the right by 0.4 C/s, for this many cycles. */
static void cool(unsigned cycles)
{
    for (unsigned i = 0; i < cycles; ++i) {
        left -= 10.0;
        right -= 1.0;
        CHECK(!feed(true));
    }
}

/* Into the exception: 68 C apart under the fan, each side and the average just at a new low. */
static void start_excused(void)
{
    start_run();
    cool(31);
    CHECK(apart() && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
}

/* Cycles until the stop latches, changing the readings by this much each cycle. */
static unsigned until_disagree(bool fan_on, double dleft, double dright)
{
    unsigned count = 0;
    while (supervisor_stop()->cause == STOP_NONE) {
        CHECK(++count < 2000U);
        left += dleft;
        right += dright;
        feed(fan_on);
        CHECK(!supervisor_sides_apart() || !heating_pin());
    }
    CHECK(supervisor_stop()->cause == STOP_DISAGREE);
    CHECK(!heating_pin() && fan_pin() && !supervisor_stop()->ready);
    return count;
}

/* The LOWTEMP SNBI run of 2026-12-24 at PROFILE FAN 100, one row a second: run times 266.5 to 281.5. */
static const double LOGGED[][2] = {
    {151.6, 165.6}, {151.2, 165.4}, {150.9, 164.9}, {150.2, 164.2}, {149.3, 164.4}, {147.7, 165.3},
    {145.1, 166.4}, {142.0, 166.9}, {138.3, 166.5}, {134.2, 165.6}, {130.2, 164.0}, {127.1, 162.0},
    {123.6, 160.3}, {121.6, 159.6}, {119.0, 159.0}, {116.6, 158.5},
};

/* The same run's fan coming back on after its pause: the readings climb for a while before they fall. */
static const double RESTART[][2] = {
    {115.0, 160.0}, {115.3, 160.5}, {115.3, 161.1}, {115.1, 161.1}, {114.4, 160.5}, {113.2, 159.5},
    {112.0, 158.1}, {110.3, 156.1}, {108.7, 153.9}, {106.9, 151.4}, {105.4, 149.4},
};

/* A logged temperature as a 215 C profile would have it: the rise above the cold junction, scaled. */
static double scaled(double temp) { return 10.0 * (22.5 + (temp - 22.5) * (215.0 - 22.5) / (165.0 - 22.5)); }

/* One second of the log's rows in four cycles, from row i to the next. */
static void replay_second(const double (*rows)[2], unsigned i, bool fan_on)
{
    for (unsigned k = 1; k <= 4; ++k) {
        left = scaled(rows[i][0] + (rows[i + 1][0] - rows[i][0]) * k / 4.0);
        right = scaled(rows[i][1] + (rows[i + 1][1] - rows[i][1]) * k / 4.0);
        CHECK(!feed(fan_on));
    }
}

static void logged_fall(void)
{
    cycle_reset();
    offset = 112;
    left = scaled(LOGGED[0][0]);
    right = scaled(LOGGED[0][1]);
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    CHECK(feed(false));
    for (unsigned i = 0; i + 1 < sizeof LOGGED / sizeof LOGGED[0]; ++i)
        replay_second(LOGGED, i, true);
    CHECK(apart() && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);

    /* The fan stops with the sides still apart and comes back, as logged. */
    for (unsigned i = 0; i < 4; ++i) {
        left = scaled(114.6);
        CHECK(!feed(false));
    }
    for (unsigned i = 0; i + 1 < sizeof RESTART / sizeof RESTART[0]; ++i)
        replay_second(RESTART, i, true);
    CHECK(apart() && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
}

/* The same day's SN63PB37 run, full fan at idle from its end: run times 0.7 to 49.7 of the cooling. */
static const double LOGGED_SN63[][2] = {
    {166.5, 180.1}, {165.0, 180.2}, {162.8, 181.0}, {160.2, 181.7}, {157.3, 182.0}, {154.0, 181.3},
    {152.2, 180.5}, {149.3, 179.1}, {146.6, 177.3}, {143.8, 175.7}, {141.4, 174.1}, {139.0, 172.3},
    {136.9, 170.3}, {134.3, 168.5}, {133.1, 167.2}, {131.7, 166.0}, {130.2, 164.6}, {128.8, 162.9},
    {127.9, 161.7}, {126.4, 160.6}, {125.4, 159.1}, {124.4, 157.8}, {123.5, 156.9}, {122.0, 155.8},
    {121.1, 154.9}, {120.2, 153.8}, {118.7, 153.1}, {117.4, 152.3}, {116.1, 151.5}, {115.0, 151.0},
    {113.6, 150.3}, {112.1, 149.2}, {111.4, 147.7}, {110.0, 146.6}, {108.9, 145.6}, {107.8, 144.6},
    {106.7, 143.7}, {105.8, 143.4}, {105.1, 142.8}, {104.5, 142.1}, {104.3, 141.4}, {103.8, 140.8},
    {103.2, 140.1}, {102.3, 139.4}, {101.6, 139.0}, {100.6, 138.6}, {99.7, 137.9}, {99.2, 137.1},
    {98.6, 136.6}, {98.4, 136.0},
};

/* That run peaked at 205 C: as a 215 C profile would have it, the gap stays within the limit. */
static void logged_sn63_fall(void)
{
    cycle_reset();
    offset = 112;
    double widest = 0.0;
    for (unsigned i = 0; i < sizeof LOGGED_SN63 / sizeof LOGGED_SN63[0]; ++i) {
        for (unsigned k = 0; k < 4; ++k) {
            unsigned next = i + 1U < sizeof LOGGED_SN63 / sizeof LOGGED_SN63[0] ? i + 1U : i;
            double at[2];
            for (unsigned side = 0; side < 2; ++side) {
                double temp = LOGGED_SN63[i][side] + (LOGGED_SN63[next][side] - LOGGED_SN63[i][side]) * k / 4.0;
                at[side] = 10.0 * (22.5 + (temp - 22.5) * (215.0 - 22.5) / (205.0 - 22.5));
            }
            left = at[0];
            right = at[1];
            if (!i && !k) {
                supervisor_init(0);
                supervisor_begin_run(0, c.target, 0);
                CHECK(feed(false));
            }
            CHECK(!feed(true) && !apart() && !supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
            double gap = (c.uncalibrated[1] - c.uncalibrated[0]) / 10.0;
            widest = gap > widest ? gap : widest;
        }
    }
    printf("  SN63PB37 rows at 215 C: at most %.1f C apart by the raw readings\n", widest);
}

static void falling_limits(void)
{
    /* The right stops falling: 20 s after its last new low, then three cycles. */
    start_excused();
    CHECK(until_disagree(true, -10.0, 0.0) == 80U + 3U);
    /* So does the left, while the right still takes the average down. */
    start_excused();
    cool(20); /* Further apart, so that the right's fall does not close the gap first. */
    CHECK(until_disagree(true, 0.0, -1.0) == 80U + 3U);
    /* Both stop: the average has had no new low for 8 s. */
    start_excused();
    CHECK(until_disagree(true, 0.0, 0.0) == 32U + 3U);

    /* A side 5.9 C above its lowest has not risen clear of it; 6 C has. */
    start_excused();
    right += 59.0;
    left -= 100.0;
    for (unsigned i = 0; i < 8; ++i)
        CHECK(!feed(true) && supervisor_stop()->cause == STOP_NONE);
    right += 1.0;
    CHECK(until_disagree(true, 0.0, 0.0) == 3U);
    /* The same for the left, further into the fall. */
    start_excused();
    cool(20);
    left += 59.0;
    for (unsigned i = 0; i < 8; ++i)
        CHECK(!feed(true) && supervisor_stop()->cause == STOP_NONE);
    left += 1.0;
    CHECK(until_disagree(true, 0.0, 0.0) == 3U);
}

static void begins_only_under_the_fan(void)
{
    /* A gap that is there when the fan comes on is a probe's, not the fan's. */
    start_run();
    left = right - 610.0;
    CHECK(until_disagree(true, -10.0, -1.0) == 3U);
    /* One cycle before the fan is enough. */
    start_run();
    left = right - 610.0;
    CHECK(!supervisor_sides_apart());
    feed(false);
    CHECK(until_disagree(true, -10.0, -1.0) == 2U);
    /* The fan has seen the sides close: the same gap a cycle later is excused. */
    start_run();
    cool(1);
    left = right - 610.0;
    CHECK(!feed(true) && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
    /* A gap opening with no fan, long after the fan stopped. */
    start_run();
    cool(15);
    CHECK(!apart());
    for (unsigned i = 0; i < 41; ++i)
        CHECK(!step_with(false, false, false) && !apart());
    CHECK(until_disagree(false, -10.0, -1.0) <= 12U && !supervisor_sides_apart());
    /* The pin is not what counts: on, but not as a cooling fan, it excuses nothing. */
    start_run();
    left = right - 590.0;
    CHECK(!step_with(true, false, false));
    left -= 20.0;
    for (unsigned i = 0; i < 2; ++i)
        CHECK(!step_with(true, false, false) && supervisor_stop()->cause == STOP_NONE);
    CHECK(!step_with(true, false, false) && supervisor_stop()->cause == STOP_DISAGREE && !supervisor_sides_apart());
    /* And off, between a profile's pulses, a cooling fan has seen the sides within the limit. */
    start_run();
    left = right - 590.0;
    CHECK(!step_with(false, true, false) && !apart());
    left -= 20.0;
    CHECK(!step_with(false, true, false) && apart() && supervisor_sides_apart());
    CHECK(supervisor_stop()->cause == STOP_NONE);
    /* Nor is a fan the heater overrides, which does not run. */
    start_run();
    cool(1);
    left = right - 610.0;
    for (unsigned i = 0; i < 3; ++i)
        step_with(true, true, true);
    CHECK(supervisor_stop()->cause == STOP_DISAGREE);
}

/* The fan cools to 57 C apart, both sides falling, and stops. Then this many cycles with no fan and no heat asked
 * for, and the gap passes 60 C on the next. */
static void gap_after_the_fan(unsigned quiet)
{
    start_run();
    cool(19);
    left = right - 570.0;
    CHECK(!feed(true) && !apart() && !supervisor_sides_apart());
    for (unsigned i = 0; i < quiet; ++i)
        CHECK(!step_with(false, false, false));
    left -= 40.0;
    CHECK(!step_with(false, false, false) && apart());
}

/* The gap passes 60 C in a cycle that asks for no heat, which would end the window on its own, and no window is
 * open: the stop, on the third such cycle. */
static void passes_with_no_window(double drop)
{
    left -= drop;
    CHECK(!step_with(false, false, false) && apart() && !supervisor_sides_apart());
    CHECK(until_disagree(false, 0.0, 0.0) == 2U && !supervisor_sides_apart());
}

/* The probes lag the fan: for 10 s, 40 cycles, after a fan that was cooling stops, a gap may still pass 60 C. */
static void begins_just_after_the_fan(void)
{
    for (unsigned quiet = 0; quiet <= 40U; quiet += 20U) {
        gap_after_the_fan(quiet);
        CHECK(supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
        /* The same closing rules: 30 s with no new low stops, and there is no heat meanwhile. */
        CHECK(until_disagree(false, 0.0, 0.0) == 120U + 3U);
    }
    gap_after_the_fan(41);
    CHECK(!supervisor_sides_apart());
    CHECK(until_disagree(false, 0.0, 0.0) == 2U);
    /* A code that stands still from 10 cycles into the window, the gap passing 60 C 10 cycles later: 60 cycles
     * after the code's last change, so 49 after that one, with no heat although it is asked for. */
    for (unsigned side = 0; side < 2; ++side) {
        start_run();
        cool(19);
        left = right - 570.0;
        CHECK(!feed(true) && !apart());
        for (unsigned i = 0; i < 10; ++i)
            CHECK(!step_with(false, false, false));
        frozen[side] = true;
        for (unsigned i = 0; i < 10; ++i)
            CHECK(!step_with(false, false, false) && !apart());
        left -= 40.0;
        CHECK(!step_with(false, false, false) && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
        CHECK(until_disagree(false, 0.0, 0.0) == 60U - 11U);
    }
    /* A fan that has run for one cycle, or has taken only one side down, has not seen the sides falling. */
    start_run();
    left = right - 570.0;
    CHECK(!feed(true) && !apart());
    passes_with_no_window(40.0);
    for (unsigned side = 0; side < 2; ++side) {
        start_run();
        left = right - 570.0;
        CHECK(!feed(true));
        for (unsigned i = 0; i < 2; ++i) {
            *(side ? &right : &left) -= 6.0;
            CHECK(!feed(true) && !apart() && !supervisor_sides_apart());
        }
        CHECK(!step_with(false, false, false));
        passes_with_no_window(60.0);
    }

    /* A fan that was not falling: the right had risen 6 C. */
    start_run();
    cool(19);
    right += 60.0;
    left = right - 570.0;
    CHECK(!feed(true) && !apart());
    passes_with_no_window(40.0);
    /* A pin that is on without a cooling fan leaves no window. */
    start_run();
    left = right - 570.0;
    for (unsigned i = 0; i < 4; ++i)
        CHECK(!step_with(true, false, false) && !apart());
    CHECK(!step_with(false, false, false));
    passes_with_no_window(40.0);
    /* A cooling fan between its pulses does, though its pin is never on here. */
    start_run();
    for (unsigned i = 0; i < 19; ++i) {
        left -= 10.0;
        right -= 1.0;
        CHECK(!step_with(false, true, false));
    }
    left = right - 570.0;
    CHECK(!step_with(false, true, false) && !apart() && !supervisor_sides_apart());
    CHECK(!step_with(false, false, false));
    left -= 40.0;
    CHECK(!step_with(false, false, false) && apart() && supervisor_sides_apart());
    CHECK(supervisor_stop()->cause == STOP_NONE);
    /* Heat given since the fan stopped: the gap is no longer the fan's. */
    start_run();
    cool(19);
    left = right - 570.0;
    CHECK(!feed(true) && !apart());
    CHECK(feed(false));
    left -= 40.0;
    while (supervisor_stop()->cause == STOP_NONE)
        step_with(false, false, true);
    CHECK(supervisor_stop()->cause == STOP_DISAGREE && !supervisor_sides_apart() && !heating_pin());
    /* So is heat given once and off again before the gap opens. */
    start_run();
    cool(19);
    left = right - 570.0;
    CHECK(!feed(true) && !apart());
    CHECK(feed(false));
    CHECK(!step_with(false, false, false) && !apart());
    passes_with_no_window(40.0);
    /* The fan comes back while a probe cannot be read: that fall is not seen, and the window from before is gone. */
    for (unsigned side = 0; side < 2; ++side) {
        start_run();
        cool(19);
        left = right - 570.0;
        CHECK(!feed(true) && !apart());
        CHECK(!step_with(false, false, false));
        c.valid[side] = false;
        CHECK(!step_with(true, true, false));
        c.valid[side] = true;
        CHECK(!step_with(false, false, false) && !apart());
        passes_with_no_window(40.0);
    }
    /* An earlier alert whose gap closed leaves nothing behind: in the next window the gap may still widen, and
     * closing counts from its widest. A new low 15 s in keeps the alert past the 30 s from where it began. */
    start_excused();
    left += 10.0;
    CHECK(!step_with(false, false, false) && supervisor_sides_apart());
    left = right - 590.0;
    for (unsigned i = 0; i < 3; ++i)
        CHECK(!step_with(false, false, false) && !apart());
    CHECK(!supervisor_sides_apart());
    for (unsigned i = 0; i < 10; ++i) {
        left -= 3.0;
        right -= 3.0;
        CHECK(!step_with(true, true, false) && !apart());
    }
    CHECK(!step_with(false, false, false));
    left -= 20.0;
    CHECK(!step_with(false, false, false) && supervisor_sides_apart());
    left -= 50.0; /* 66 C apart, from 61 C. */
    CHECK(!step_with(false, false, false) && supervisor_sides_apart());
    for (unsigned i = 0; i < 60; ++i)
        CHECK(!step_with(false, false, false));
    left += 10.0; /* 65 C. */
    for (unsigned i = 0; i < 100; ++i)
        CHECK(!step_with(false, false, false) && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
    /* A run's end and the next run do not remember it. */
    start_run();
    cool(19);
    left = right - 570.0;
    CHECK(!feed(true) && !apart());
    supervisor_end_run();
    supervisor_begin_run(now, c.target, 0);
    passes_with_no_window(40.0);
}

/* The logged fall at 215 C with the fan as the profile had it, off from run time 277.5 on: the gap passes 60 C a
 * second later. */
static void logged_fall_with_its_fan(void)
{
    cycle_reset();
    offset = 112;
    left = scaled(LOGGED[0][0]);
    right = scaled(LOGGED[0][1]);
    supervisor_init(0);
    supervisor_begin_run(0, c.target, 0);
    CHECK(feed(false));
    for (unsigned i = 0; i < 11; ++i)
        replay_second(LOGGED, i, true);
    CHECK(!apart() && !supervisor_sides_apart());
    for (unsigned i = 11; i + 1 < sizeof LOGGED / sizeof LOGGED[0]; ++i)
        for (unsigned k = 1; k <= 4; ++k) { /* A falling tail asks for no heat. */
            left = scaled(LOGGED[i][0] + (LOGGED[i + 1][0] - LOGGED[i][0]) * k / 4.0);
            right = scaled(LOGGED[i][1] + (LOGGED[i + 1][1] - LOGGED[i][1]) * k / 4.0);
            CHECK(!step_with(false, false, false));
        }
    CHECK(apart() && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
}

static void uncalibrated_pair(void)
{
    /* 49 C apart as shown, 60.2 C by the raw readings. */
    start_run();
    offset = 112;
    left = right - 470.0;
    CHECK(feed(false));
    cool(3);
    CHECK(abs(c.calibrated[0] - c.calibrated[1]) < 600 && apart() && supervisor_sides_apart());
    CHECK(supervisor_stop()->cause == STOP_NONE);
}

/* Without the fan the gap must close, and there is no heat before it has: three cycles within the limit. */
static void gap_closes_after_the_fan(void)
{
    start_excused();
    unsigned within = 0;
    for (unsigned i = 0; within < 3U; ++i) {
        CHECK(i < 200U);
        left += 0.5;
        right -= 0.5;
        bool enabled = feed(false);
        within += !apart();
        CHECK(enabled == (within == 3U) && supervisor_sides_apart() == (within < 3U));
        CHECK(supervisor_stop()->cause == STOP_NONE);
    }
    CHECK(abs(c.calibrated[0] - c.calibrated[1]) == 598);

    /* Within the limit the excuse is over: the same gap again, with no fan, stops. */
    left -= 20.0;
    CHECK(until_disagree(false, 0.0, 0.0) == 3U);
}

/* A gap closing to the limit flickers around it. That neither lets the heat on nor stops the run. */
static void flicker_at_the_limit(void)
{
    start_excused();
    while (right - left > 601.0) {
        left += 0.5;
        right -= 0.5;
        CHECK(!feed(false));
    }
    double at_limit = right - 600.0;
    for (unsigned n = 0; n < 60; ++n) {
        left = at_limit - (n % 5U ? 1.0 : 0.0); /* One reading at 60.0 C, then four at 60.1. */
        CHECK(!feed(false) && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
    }
}

static void closing_rules(void)
{
    /* It stops closing: 30 s after the last new low, then three cycles. */
    start_excused();
    CHECK(until_disagree(false, 0.0, 0.0) == 120U + 3U);
    /* It only widens: the same, from the fan's last cycle. */
    start_excused();
    CHECK(until_disagree(false, -1.0, 0.0) == 120U + 3U);

    /* The probes lag the fan: 8 s wider by 10 C, then closing by 1 C every 29 s. No stop. */
    start_excused();
    for (unsigned i = 0; i < 32; ++i) {
        left -= 100.0 / 32.0;
        CHECK(!feed(false));
    }
    left += 10.0; /* The first new low counts from the widest, not from where the fan left the gap. */
    CHECK(!feed(false));
    for (unsigned second = 0; second < 3; ++second) {
        for (unsigned i = 0; i < 115; ++i)
            CHECK(!feed(false) && supervisor_stop()->cause == STOP_NONE);
        left += 10.0;
        CHECK(!feed(false) && apart() && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
    }
    /* Wider again is not closing, and nor is coming back to where it was. */
    left -= 50.0;
    for (unsigned i = 0; i < 40; ++i)
        CHECK(!feed(false));
    left += 50.0;
    CHECK(until_disagree(false, 0.0, 0.0) == 80U + 3U);
}

static void fan_comes_back(void)
{
    /* The fan stops and starts within one fall: the gap is still that fan's. */
    start_excused();
    for (unsigned round = 0; round < 4; ++round) {
        for (unsigned i = 0; i < 20; ++i) {
            left -= 1.0;
            CHECK(!feed(false));
        }
        cool(10);
        CHECK(supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
    }
}

/* Every other stop ends the run during the exception as it would at any other time. */
static void other_stops(void)
{
    static const stop_cause_t causes[] = {STOP_OVERTEMP, STOP_ABOVE_TARGET, STOP_PROBE, STOP_CJ, STOP_NO_RISE,
                                          STOP_CANNOT_FOLLOW, STOP_TIME, STOP_STUCK};
    for (unsigned n = 0; n < sizeof causes / sizeof causes[0]; ++n) {
        stop_cause_t cause = causes[n];
        cycle_reset();
        left = 1600.0;
        right = 2000.0;
        c.target = 2000;
        supervisor_init(0);
        if (cause == STOP_CANNOT_FOLLOW)
            supervisor_begin_profile(0, c.target, 600000U, c.target);
        else
            supervisor_begin_run(0, c.target, 0);
        CHECK(feed(false));
        cool(60); /* 94 C apart. */
        CHECK(supervisor_sides_apart());
        unsigned count = 0;
        switch (cause) {
        case STOP_OVERTEMP: right = 2801.0; break;
        case STOP_ABOVE_TARGET: right = 2301.0; break; /* The run asked for 200 C. */
        case STOP_PROBE: c.valid[1] = false; break;
        case STOP_CJ: c.cj_hot = true; break;
        case STOP_NO_RISE: c.model_lost = true; break;
        case STOP_CANNOT_FOLLOW: c.cannot_follow = true; break;
        case STOP_TIME: now = 3600000U - 250U; break; /* The hold's own limit, one cycle away. */
        default: break;
        }
        while (supervisor_stop()->cause == STOP_NONE) {
            CHECK(++count < 2000U);
            if (cause == STOP_STUCK) {
                /* Heat off: the gap closes slowly for 60 s, then the left climbs 20 C above its low. */
                left += count < 240U ? 0.1 : 2.0;
                CHECK(!feed(false));
            } else
                CHECK(!feed(true));
        }
        CHECK(supervisor_stop()->cause == cause);
        CHECK(!heating_pin() && fan_pin());
        c.heating = false;
        feed(false);
        CHECK(!supervisor_sides_apart());
    }

    /* Both probes' codes frozen with the sides within the limit: 90 s of a run. */
    start_run();
    frozen[0] = frozen[1] = true;
    unsigned count = 0;
    while (supervisor_stop()->cause == STOP_NONE) {
        CHECK(++count < 2000U);
        left -= 1.0;
        right -= 1.0;
        CHECK(!feed(true));
    }
    CHECK(supervisor_stop()->cause == STOP_PROBE && supervisor_stop()->side == SIDE_BOTH);
}

/* During the alert a side whose raw code has stood for 15 s, 60 cycles, stops the run, however its filtered
 * reading moves. The age counts from the code's last change, so it may begin before the alert. */
static void frozen_probe_ends_the_alert(void)
{
    for (unsigned side = 0; side < 2; ++side) {
        start_excused();
        frozen[side] = true;
        CHECK(until_disagree(true, -10.0, -1.0) == 60U);
        /* With the fan off and the gap closing as it must, but too slowly to be within 60 C by then. */
        start_excused();
        frozen[side] = true;
        CHECK(until_disagree(false, 1.0, 0.0) == 60U);

        /* Already standing when the alert begins, 31 cycles into the fan: 29 more. */
        start_run();
        frozen[side] = true;
        cool(31);
        CHECK(supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
        CHECK(until_disagree(true, -10.0, -1.0) == 29U);
        /* Standing for longer than that already: the alert's first cycle stops. */
        start_run();
        frozen[side] = true;
        for (unsigned i = 0; i < 100; ++i)
            CHECK(feed(false) && supervisor_stop()->cause == STOP_NONE); /* Nor is it a rule without an alert. */
        unsigned count = 0;
        while (!supervisor_sides_apart()) {
            CHECK(++count < 100U && supervisor_stop()->cause == STOP_NONE);
            left -= 10.0;
            right -= 1.0;
            CHECK(!feed(true));
        }
        CHECK(supervisor_stop()->cause == STOP_DISAGREE && apart()); /* In the cycle that raised it. */
    }
}

static void run_end_forgets(void)
{
    start_excused();
    supervisor_end_run();
    CHECK(!supervisor_sides_apart());
    supervisor_begin_run(now, c.target, 0);
    CHECK(until_disagree(true, -10.0, -1.0) == 3U);

    start_excused();
    c.heating = false;
    for (unsigned i = 0; i < 200; ++i)
        CHECK(!feed(false) && supervisor_stop()->cause == STOP_NONE);
    CHECK(!supervisor_sides_apart());
    c.heating = true;
    CHECK(until_disagree(false, 0.0, 0.0) == 3U);
}

/* ---- One probe stuck in a profile's climb. ---- */

typedef enum { HOLD_RUN, TUNE_RUN, PROFILE_RUN } run_kind_t;

/* A run from 50 C with the right side 10 C above the left, both codes flickering well away from 0. */
static void start_climb(run_kind_t kind)
{
    cycle_reset();
    left = 500.0;
    right = 600.0;
    c.target = 500;
    c.code[0] = 500;
    c.code[1] = 600;
    supervisor_init(0);
    if (kind == PROFILE_RUN)
        supervisor_begin_profile(0, c.target, 600000U, 2500);
    else if (kind == TUNE_RUN)
        supervisor_begin_tune(0, c.target);
    else
        supervisor_begin_run(0, c.target, 0);
    CHECK(feed(false));
}

/* This many cycles, the setpoint and each side's reading changing by this many tenths a cycle: how many of them
 * passed when the run stopped, 0 if it did not. */
static unsigned climb(unsigned cycles, int dtarget, int dleft, int dright)
{
    for (unsigned k = 1; k <= cycles; ++k) {
        c.target = (int16_t)(c.target + dtarget);
        left += dleft;
        right += dright;
        bool heated = feed(false);
        if (supervisor_stop()->cause != STOP_NONE) {
            CHECK(!heated && !heating_pin());
            return k;
        }
        CHECK(heated);
    }
    return 0;
}

static void stopped_on(unsigned side)
{
    CHECK(supervisor_stop()->cause == STOP_PROBE);
    CHECK(supervisor_stop()->side == (side ? SIDE_RIGHT : SIDE_LEFT));
}

/* The setpoint 10 C up and the other side 5 C up since the code last changed, whichever is met later. */
static void a_side_stuck_in_a_climb(void)
{
    for (unsigned side = 0; side < 2; ++side) { /* The right is the hotter. */
        start_climb(PROFILE_RUN);
        frozen[side] = true;
        CHECK(climb(100, 5, side ? 4 : 0, side ? 0 : 4) == 20U); /* The setpoint is the later. */
        stopped_on(side);
        CHECK(!feed(false) && supervisor_stop()->ready && supervisor_acknowledge());

        start_climb(PROFILE_RUN);
        frozen[side] = true;
        CHECK(climb(100, 10, side ? 2 : 0, side ? 0 : 2) == 25U); /* The other side is. */
        stopped_on(side);
    }
    /* Code 1 is not the floor. */
    start_climb(PROFILE_RUN);
    c.code[0] = 1;
    CHECK(!climb(1, 0, 0, 0)); /* The flicker: code 0, then 1 again, which then stands. */
    CHECK(!climb(1, 0, 0, 0) && c.code[0] == 1);
    frozen[0] = true;
    CHECK(climb(100, 5, 0, 4) == 20U);
    stopped_on(0);
}

/* Each change of the code, and each fall of the setpoint, starts the count again from there. */
static void what_restarts_the_count(void)
{
    start_climb(PROFILE_RUN);
    frozen[0] = true;
    CHECK(!climb(19, 5, 0, 5));
    frozen[0] = false;
    CHECK(!climb(1, 0, 0, 0));
    frozen[0] = true;
    CHECK(!climb(19, 5, 0, 5));
    CHECK(climb(100, 5, 0, 5) == 1U);

    start_climb(PROFILE_RUN);
    frozen[0] = true;
    CHECK(!climb(19, 5, 0, 5));
    CHECK(!climb(1, -20, 0, 0));
    CHECK(!climb(19, 5, 0, 5));
    CHECK(climb(100, 5, 0, 5) == 1U);
    stopped_on(0);
}

/* The aim jumps ahead when a rise starts after a soak. The other side's rise counts from there, and the jump
 * itself counts as climbed: a short step out of a soak is nothing but the jump. */
static void after_a_jump_of_the_setpoint(void)
{
    for (unsigned side = 0; side < 2; ++side) {
        start_climb(PROFILE_RUN);
        frozen[side] = true;
        CHECK(!climb(40, 0, side ? 2 : 0, side ? 0 : 2)); /* The soak: the other side 8 C up. */
        CHECK(!climb(1, 120, 0, 0));
        CHECK(climb(100, 0, side ? 5 : 0, side ? 0 : 5) == 10U); /* The setpoint goes no further. */
        stopped_on(side);

        /* A soak at 100 C, then 160 C in 40 s: the other side goes from 95 to 100 C while the soak settles. */
        start_climb(PROFILE_RUN);
        c.target = 1000;
        left = right = 950.0;
        CHECK(!climb(1, 0, 0, 0)); /* Both codes flicker: the count starts here. */
        frozen[side] = true;
        CHECK(!climb(50, 0, side ? 1 : 0, side ? 0 : 1));
        CHECK(!climb(1, 120, 0, 0)); /* The aim 8 s ahead. */
        CHECK(!climb(49, 0, side ? 1 : 0, side ? 0 : 1));
        CHECK(climb(1, 0, side ? 1 : 0, side ? 0 : 1) == 1U); /* 5 C gained since the jump. */
        stopped_on(side);
    }
    /* 5 C in one cycle is no jump, 5.1 C is: the reading it starts from moves with every one. */
    start_climb(PROFILE_RUN);
    frozen[0] = true;
    CHECK(climb(4, 50, 0, 50) == 2U);
    start_climb(PROFILE_RUN);
    frozen[0] = true;
    CHECK(!climb(4, 51, 0, 50));
}

/* A conversion that times out gives UINT16_MAX for one cycle, and then the stuck code again. */
static void a_failed_sample_is_no_change_of_code(void)
{
    for (unsigned side = 0; side < 2; ++side) {
        start_climb(PROFILE_RUN);
        frozen[side] = true;
        CHECK(!climb(19, 5, side ? 5 : 0, side ? 0 : 5));
        uint16_t stuck_at = c.code[side];
        c.code[side] = UINT16_MAX;
        c.valid[side] = false;
        CHECK(!feed(false) && supervisor_stop()->cause == STOP_NONE);
        c.code[side] = stuck_at;
        c.valid[side] = true;
        CHECK(climb(100, 5, side ? 5 : 0, side ? 0 : 5) == 1U);
        stopped_on(side);
    }
}

static void a_stuck_side_the_climb_rule_leaves_alone(void)
{
    /* Not in a profile: a hold, a bake or a tune, whatever their setpoint does. */
    for (run_kind_t kind = HOLD_RUN; kind <= TUNE_RUN; ++kind)
        for (unsigned side = 0; side < 2; ++side) {
            start_climb(kind);
            frozen[side] = true;
            CHECK(!climb(50, 10, side ? 5 : 0, side ? 0 : 5));
        }
    for (unsigned side = 0; side < 2; ++side) {
        /* A setpoint that stands, then one that falls, while the other side still rises. */
        start_climb(PROFILE_RUN);
        c.target = 1000;
        CHECK(!climb(1, 0, 0, 0)); /* Both codes flicker: the count starts here. */
        frozen[side] = true;
        CHECK(!climb(80, 0, side ? 2 : 0, side ? 0 : 2));
        CHECK(!climb(80, -5, side ? 2 : 0, side ? 0 : 2));
        /* The other side 4.9 C up and no more. */
        start_climb(PROFILE_RUN);
        frozen[side] = true;
        CHECK(!climb(7, 10, side ? 7 : 0, side ? 0 : 7));
        CHECK(!climb(50, 10, 0, 0));
        /* A side that flickers, its reading going nowhere. */
        start_climb(PROFILE_RUN);
        CHECK(!climb(50, 10, side ? 5 : 0, side ? 0 : 5));
        /* A side at code 0: the amplifier's floor. */
        start_climb(PROFILE_RUN);
        c.code[side] = 0;
        frozen[side] = true;
        CHECK(!climb(50, 10, side ? 5 : 0, side ? 0 : 5));
    }
}

/* ---- The whole application on a simulated oven whose fan blows on the left probe. ---- */

/* The view that fits the logged fall best, its fan effect fitted per side to those 19 s (1.3 C rms): the fan
 * cuts two thirds of what the left probe sees and hardly any of the right's. */
static view_t fanned;
static plant_t oven;
/* A second fit, to the SN63PB37 fall (1.65 C rms over 49 s): the fan opens much less. */
static bool sn63_fit;
/* The right input reading 15 % more of its rise: on the second fit the gap then passes 60 C just after the fan. */
static bool hot_right;

#define RIGHT_HIGH 77U /* This oven's right probe reads 11.2 C high; its calibration offset takes that out. */

typedef enum { SOUND, UNPLUGGED, DEAD, READS_HIGH, READS_LOW } fault_t;
static fault_t fault;
static unsigned fault_side;
static uint16_t held;

static uint16_t misread(uint16_t code)
{
    int value = code;
    switch (fault) {
    case UNPLUGGED: value = 0; break; /* An open input reads the cold junction. */
    case DEAD: value = held; break;
    case READS_HIGH: value += 547; break; /* 80 C */
    case READS_LOW: value -= 547; break;
    default: break;
    }
    return value < 0 ? 0U : value > 4094 ? 4094U : (uint16_t)value;
}

static void oven_cycle(void)
{
    plant_sample(&oven);
    host_adc[2] += RIGHT_HIGH;
    if (fault != SOUND)
        host_adc[fault_side * 2U] = misread((uint16_t)host_adc[fault_side * 2U]);
    host_tick += 250U;
    app_task(host_tick);
    CHECK(!heating_pin() || !fan_pin());
    plant_advance(&oven, heating_pin(), fan_pin());
}

static bool readings_apart(void)
{
    const app_temps_t *t = &app_get_status()->temps;
    return abs(t->left_c_x10 - t->right_c_x10) > 600 ||
           abs(t->left_uncalibrated_c_x10 - t->right_uncalibrated_c_x10) > 600;
}

/* SAC305 with three minutes at 180 C after its fall, so that heat is asked for again. */
static bool long_tail;
/* A fall to 60 C in 10 s, which leaves the oven far above the aim and the fan asked for. */
static bool plunge;
/* SAC305 with its fall carried on down to 60 C, so that the run goes on well after its fan first stops. */
static bool deep_fall;

static void start_profile(unsigned duty)
{
    fanned = VIEWS[sn63_fit ? 4 : 3];
    fanned.fan_cut[0] = sn63_fit ? 0.365f : 0.663f;
    fanned.fan_cut[1] = sn63_fit ? 0.025f : 0.035f;
    fanned.fan_speed = sn63_fit ? 0.82f : 2.08f;
    fanned.fan_tau = sn63_fit ? 2.60f : 10.99f;
    fanned.fan_loss = sn63_fit ? 0.00582f : 0.01269f;
    plant_reset(&oven, &OVENS[23], 1.0f, 1.0f);
    oven.view = &fanned;
    oven.gain[1] = hot_right ? 1.15f : 1.0f;
    plant_sample(&oven);
    host_adc[2] += RIGHT_HIGH;
    app_init();
    app_adjust_right_cal_offset_c_x10(-112);
    settings_set_profile_fan_duty_percent((uint8_t)duty);
    CHECK(app_save_settings() == SETTINGS_SAVE_WRITTEN);
    app_init();
    if (long_tail) {
        static const profile_t profile = {.name = "LONG TAIL", .kind = PROFILE_STEPS, .count = 5U,
                                          .values = {1500, 100, 1700, 80, 2150, 45, 1800, 40, 1800, 180}};
        CHECK(profiles_replace_slot(0, &profile) != STORAGE_SAVE_FAILED);
        profiles_select_slot(0);
    } else if (deep_fall) {
        static const profile_t profile = {.name = "DEEP FALL", .kind = PROFILE_STEPS, .count = 5U,
                                          .values = {1500, 100, 1700, 80, 2150, 45, 1800, 40, 600, 150}};
        CHECK(profiles_replace_slot(0, &profile) != STORAGE_SAVE_FAILED);
        profiles_select_slot(0);
    } else if (plunge) {
        static const profile_t profile = {.name = "PLUNGE", .kind = PROFILE_STEPS, .count = 3U,
                                          .values = {1800, 90, 600, 10, 600, 180}};
        CHECK(profiles_replace_slot(0, &profile) != STORAGE_SAVE_FAILED);
        profiles_select_slot(0);
    } else
        profiles_select_builtin(PROFILE_BUILTIN_SAC305);
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
}

static unsigned sides_lines;
static char line[128];
static unsigned line_length;

static void read_serial(void)
{
    int byte;
    while ((byte = host_usart_step()) >= 0) {
        if (byte == '\n') {
            line[line_length] = '\0';
            sides_lines += strcmp(line, "# sides apart") == 0;
            line_length = 0;
        } else if (line_length + 1U < sizeof line)
            line[line_length++] = (char)byte;
    }
}

static void profile_fall(void)
{
    start_profile(100);
    unsigned wide = 0, shown = 0;
    int widest = 0;
    for (unsigned k = 0; profiles_get_status()->active; ++k) {
        CHECK(k < 4000U);
        oven_cycle();
        read_serial();
        CHECK(supervisor_stop()->cause == STOP_NONE);
        if (!profiles_get_status()->active)
            break;
        CHECK(supervisor_sides_apart() || !readings_apart());
        if (readings_apart()) {
            ++wide;
            CHECK(!heating_pin());
            shown += lcd_text(0, 0, "SIDES APART", false);
            const app_temps_t *t = &app_get_status()->temps;
            int gap = abs(t->left_uncalibrated_c_x10 - t->right_uncalibrated_c_x10);
            widest = gap > widest ? gap : widest;
        }
    }
    CHECK(profiles_get_status()->completed);
    printf("  SAC305 completed; sides apart for %u cycles, at most %.1f C by the raw readings\n", wide, widest / 10.0);
    CHECK(wide > 3U && shown + 2U >= wide); /* The screen redraws after the cycle that found it. */
    CHECK(sides_lines == 1U);
}

/* The same profile on the plant fitted to the SN63PB37 fall: no alert, no stop. */
static void profile_fall_sn63(void)
{
    sn63_fit = true;
    start_profile(100);
    int widest = 0;
    for (unsigned k = 0; profiles_get_status()->active; ++k) {
        CHECK(k < 4000U);
        oven_cycle();
        read_serial();
        CHECK(supervisor_stop()->cause == STOP_NONE && !supervisor_sides_apart() && !readings_apart());
        const app_temps_t *t = &app_get_status()->temps;
        int gap = abs(t->left_uncalibrated_c_x10 - t->right_uncalibrated_c_x10);
        widest = gap > widest ? gap : widest;
    }
    CHECK(profiles_get_status()->completed && !sides_lines);
    printf("  SAC305 on the SN63PB37 fit completed; at most %.1f C apart by the raw readings\n", widest / 10.0);
}

static void set_probes(double a, double b)
{
    host_adc[0] = (uint16_t)lround((a - 250.0) * 4095.0 / (1.814 * 3300.0));
    host_adc[2] = (uint16_t)lround((b - 250.0) * 4095.0 / (1.814 * 3300.0));
}

static void app_cycle(void)
{
    host_tick += 250U;
    app_task(host_tick);
    CHECK(!heating_pin() || !fan_pin());
}

static void tap(uint16_t pin)
{
    GPIOB->IDR &= ~pin;
    host_tick += 30U;
    app_task(host_tick);
    GPIOB->IDR |= pin;
    host_tick += 30U;
    app_task(host_tick);
}

static void profile_fall_long(void)
{
    long_tail = true;
    start_profile(100);
    unsigned wide = 0, heated_after = 0;
    for (unsigned k = 0; profiles_get_status()->active; ++k) {
        CHECK(k < 6000U);
        oven_cycle();
        CHECK(supervisor_stop()->cause == STOP_NONE);
        if (readings_apart()) {
            ++wide;
            CHECK(!heating_pin());
        } else if (wide)
            heated_after += heating_pin();
    }
    CHECK(profiles_get_status()->completed && wide > 3U && heated_after > 0U);
}

/* A control cycle with the raw codes moved down by these, and taken as they are by an empty filter. */
static void set_fall(unsigned left_codes, unsigned right_codes)
{
    host_adc[0] = (uint16_t)(host_adc[0] - left_codes);
    host_adc[2] = (uint16_t)(host_adc[2] - right_codes);
    sensors_filter_reset();
    app_cycle();
    read_serial();
}

static unsigned fall_duty;

static bool fan_asked(void) { return control_get_status()->fan_request != 0U; }

/* The shown readings are 57 C apart by the raw ones: host_adc[2] less host_adc[0] is this many codes. */
static int gap_codes(void) { return (int)host_adc[2] - (int)host_adc[0]; }

/* A fall of the PLUNGE profile with the fan asked for, far above the aim: from here on the readings are set, not
 * simulated. They start at least 9 C under the oven's, so that each side and the average are at a new low and have
 * risen none, at most 29 C apart, and then fall, the left faster, until they are this many codes apart. */
static void set_to_fan_fall(int codes)
{
    plunge = true;
    start_profile(fall_duty);
    for (unsigned k = 0; !(profiles_get_status()->current_step >= 1U && profiles_get_status()->aim_c_x10 < 1000 &&
                           fan_asked()); ++k) {
        CHECK(k < 4000U && profiles_get_status()->active);
        oven_cycle();
        read_serial();
    }
    host_model_lost_off = 1;
    unsigned right_to = (unsigned)host_adc[2] - 60U, left_to = (unsigned)host_adc[0] - 60U;
    if (right_to > left_to + 200U)
        right_to = left_to + 200U;
    else
        left_to = right_to - 200U;
    set_fall((unsigned)host_adc[0] - left_to, (unsigned)host_adc[2] - right_to);
    CHECK(gap_codes() == 200);
    for (unsigned k = 0; gap_codes() < codes; ++k) {
        CHECK(k < 200U);
        set_fall(7U, 1U);
        CHECK(!readings_apart() && supervisor_stop()->cause == STOP_NONE && fan_asked());
    }
}

/* Both sides fall, the left faster, and the gap passes 60 C: at 1 and 33 in a cycle between two pulses, at 99 and
 * 100 with the fan on. At every duty but 0 that is the alert, which stays through two whole pulse periods. At 1 the
 * pulse is 30 ms and the control cycle never lands in it, so the pin is never seen on: the alert cannot come from
 * it. At 0 no fan is asked of the oven, and the same readings are the stop. */
static void gap_under_a_profile_fan(void)
{
    host_tick = 100U; /* Cycles every 250 ms from here never fall in the first 30 ms of a 3000 ms period. */
    set_to_fan_fall(390); /* 390 codes are 57 C. */
    bool pulsed = fall_duty > 0U && fall_duty < 50U, seen_on = false;
    bool was = false;
    for (unsigned k = 0; k < 24U; ++k) { /* At 33, on into the off part that follows a pulse. */
        set_fall(2U, 2U);
        CHECK(!readings_apart() && supervisor_stop()->cause == STOP_NONE);
        seen_on |= fan_pin();
        if (fall_duty == 33U && was && !fan_pin())
            break;
        was = fan_pin();
    }
    set_fall(35U, 2U);
    CHECK(readings_apart() && fan_asked() && !heating_pin() && supervisor_stop()->cause == STOP_NONE);
    CHECK(fan_pin() == (fall_duty >= 99U));
    unsigned on = 0, off = 0;
    for (unsigned i = 0; i < 24; ++i) {
        set_fall(2U, 2U);
        CHECK(!heating_pin());
        ++*(fan_pin() ? &on : &off);
        if (fall_duty != 0U)
            CHECK(supervisor_stop()->cause == STOP_NONE && supervisor_sides_apart());
    }
    if (fall_duty == 0U) { /* The fan that runs after the gap passed is the stop's. */
        CHECK(supervisor_stop()->cause == STOP_DISAGREE && !supervisor_sides_apart() && !seen_on);
        CHECK(!sides_lines && !lcd_text(0, 0, "SIDES APART", false));
        return;
    }
    seen_on |= on != 0U;
    if (pulsed)
        CHECK(off > 0U && seen_on == (fall_duty != 1U));
    CHECK(sides_lines == 1U && lcd_text(0, 0, "SIDES APART", false));
}

/* At PROFILE FAN 33, in the same fall, one thing is wrong at a time, and the run stops as it would with no alert. */
static void stops_on_disagree(void)
{
    CHECK(supervisor_stop()->cause == STOP_DISAGREE && !supervisor_sides_apart() && !heating_pin());
    CHECK(!sides_lines);
}

/* The gap passes 60 C and three samples later the run has stopped, or else the alert stands. */
static void pass_the_limit(unsigned left_codes, unsigned right_codes, bool stops)
{
    set_fall(left_codes, right_codes);
    CHECK(readings_apart() && supervisor_stop()->cause == STOP_NONE);
    CHECK(supervisor_sides_apart() == !stops);
    set_fall(0U, 0U);
    set_fall(0U, 0U);
    if (stops)
        stops_on_disagree();
    else
        CHECK(supervisor_stop()->cause == STOP_NONE && supervisor_sides_apart() && !heating_pin());
}

static bool wrong; /* Each case also runs with nothing wrong, to show that its readings alone are excused. */

/* The right's readings stand for 27 s while the left's and so the average fall: not a side that falls. */
static void a_side_not_falling(void)
{
    set_to_fan_fall(300);
    for (unsigned k = 0; gap_codes() < 408; ++k) {
        set_fall(1U, !wrong && k % 60U == 59U ? 7U : 0U); /* Sound: the right loses 1 C every 15 s. */
        CHECK(!readings_apart() && supervisor_stop()->cause == STOP_NONE && fan_asked());
    }
    pass_the_limit(5U, 0U, wrong);
}

/* Both stand for 9 s, then the left loses 2 C as the right gains 2 C: each side has made a new low within 20 s and
 * neither has risen 6 C, but the average has had none for 8 s. */
static void the_average_not_falling(void)
{
    set_to_fan_fall(390);
    for (unsigned k = 0; k < (wrong ? 36U : 20U); ++k) {
        set_fall(0U, 0U);
        CHECK(!readings_apart() && supervisor_stop()->cause == STOP_NONE && fan_asked());
    }
    pass_the_limit(14U, (unsigned)-14, wrong);
}

/* One side still heated: the right climbs while the left falls. Under 6 C above its lowest it is excused. */
static void a_side_heating(void)
{
    set_to_fan_fall(270);
    unsigned climbed = 0;
    for (unsigned k = 0; gap_codes() < 405; ++k) { /* Three codes a cycle. */
        bool climbs = climbed < (wrong ? 100U : 35U); /* 35 codes are 5.1 C. */
        set_fall(2U, climbs ? (unsigned)-1 : 0U);
        climbed += climbs;
        CHECK(!readings_apart() && supervisor_stop()->cause == STOP_NONE && fan_asked());
    }
    CHECK(wrong ? climbed >= 42U : climbed == 35U); /* 42 codes are 6.1 C. */
    pass_the_limit(8U, wrong ? (unsigned)-1 : 0U, wrong);
}

/* Both sides drop under the aim in one cycle, so that the fan is no longer asked for, and the gap stays at 57 C. */
static void drop_under_the_aim(void)
{
    set_to_fan_fall(390);
    unsigned drop = (unsigned)host_adc[0] - (unsigned)((300.0f - AMBIENT_C * 10.0f) / (CODE_C * 10.0f));
    set_fall(drop, drop); /* The left to 30 C, the right to 87 C by the raw readings: the average is under 60 C. */
    CHECK(!readings_apart() && supervisor_stop()->cause == STOP_NONE && !fan_asked());
}

/* The controller asks for heat after the fan: the gap that opens then is not the fan's, within its 10 s too. */
static void heat_asked_for(void)
{
    drop_under_the_aim();
    bool heated = false;
    for (unsigned k = 0; k < 20U && !heated; ++k) {
        set_fall(0U, 0U);
        heated = heating_pin();
    }
    CHECK(heated && !fan_asked() && supervisor_stop()->cause == STOP_NONE);
    set_fall(35U, 0U);
    CHECK(readings_apart() && !supervisor_sides_apart());
    set_fall(0U, 0U);
    set_fall(0U, 0U);
    stops_on_disagree();
}

/* One paused cycle with the left this many codes lower: neither fan nor heat is asked for. */
static void idle_cycle(unsigned left_codes)
{
    set_fall(left_codes, 0U);
    CHECK(!fan_asked() && !control_get_status()->heat_request && !heating_pin());
}

/* No fan asked for in the last 11 s, and no heat since the fan, which would close its 10 s by itself: the run is
 * paused. The gap opens in what a running fan would have between two pulses, which with no request is no fan. */
static void no_fan_asked_for(void)
{
    set_to_fan_fall(390);
    app_toggle_profile_pause(host_tick);
    CHECK(profiles_get_status()->paused);
    for (unsigned k = 0; k < 44U || (host_tick + 250U) % 3000U < 1500U || (host_tick + 250U) % 3000U >= 2500U; ++k) {
        CHECK(k < 56U);
        idle_cycle(0U);
        CHECK(!readings_apart() && supervisor_stop()->cause == STOP_NONE);
    }
    idle_cycle(35U);
    CHECK(readings_apart() && !supervisor_sides_apart());
    idle_cycle(0U);
    idle_cycle(0U);
    stops_on_disagree();
}

/* The gap is past 60 C for one cycle before the fan is asked for again. */
static void a_gap_there_before_the_fan(void)
{
    drop_under_the_aim();
    for (unsigned k = 0; k < 44U; ++k) { /* Past the 10 s after the earlier fan. */
        set_fall(0U, 0U);
        CHECK(!readings_apart() && !fan_asked());
    }
    set_fall(35U, 0U);
    CHECK(readings_apart() && !fan_asked() && !supervisor_sides_apart());
    set_fall((unsigned)-300, (unsigned)-300); /* Both 44 C up: far above the aim. */
    CHECK(readings_apart() && fan_asked() && !supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
    set_fall(2U, 2U);
    stops_on_disagree();
}

/* One probe's code stands still once the alert is up: 15 s, 60 cycles, after its last change the run stops. */
static unsigned frozen_side;

static void a_probe_frozen_in_the_alert(void)
{
    set_to_fan_fall(390);
    for (unsigned k = 0; gap_codes() < 500; ++k) {
        CHECK(k < 60U);
        set_fall(4U, 1U);
    }
    CHECK(readings_apart() && supervisor_sides_apart() && supervisor_stop()->cause == STOP_NONE);
    for (unsigned k = 1; k < 60U; ++k) {
        set_fall(frozen_side ? 4U : 0U, frozen_side ? 0U : 1U);
        CHECK(supervisor_stop()->cause == STOP_NONE && supervisor_sides_apart() && !heating_pin() && fan_asked());
    }
    set_fall(frozen_side ? 4U : 0U, frozen_side ? 0U : 1U);
    CHECK(supervisor_stop()->cause == STOP_DISAGREE && readings_apart() && !heating_pin());
}

/* SAC305 RAMP on the oven at PROFILE FAN 33, 2026-12-25 (heat-run-profiles-2026-12-24T205916Z.csv): the shown
 * readings at these run times, in s; every second from the peak on. The fall began with the left at 201.7 C. */
static const struct { float at, left, right; } RUN33[] = {
    {16.2f, 30.3f, 33.2f}, {46.2f, 52.0f, 58.5f}, {100.2f, 101.4f, 113.9f}, {150.2f, 148.8f, 165.5f},
    {200.2f, 195.4f, 213.5f}, {210.2f, 201.7f, 219.7f}, {211.2f, 201.5f, 219.7f}, {212.2f, 201.4f, 219.6f},
    {213.2f, 201.0f, 219.0f}, {214.2f, 200.6f, 218.6f}, {215.2f, 200.2f, 218.2f}, {216.2f, 199.7f, 217.5f},
    {217.2f, 199.3f, 216.8f}, {218.2f, 198.7f, 216.1f}, {219.2f, 197.9f, 215.4f}, {220.2f, 197.2f, 214.5f},
    {221.3f, 196.5f, 213.8f}, {222.2f, 195.6f, 212.9f}, {223.2f, 194.7f, 211.8f}, {224.2f, 193.8f, 211.2f},
    {225.2f, 192.6f, 210.1f}, {226.2f, 191.1f, 209.2f}, {227.2f, 189.7f, 208.2f}, {228.2f, 188.2f, 207.6f},
    {229.2f, 185.9f, 207.2f}, {230.2f, 183.6f, 206.9f}, {231.2f, 181.1f, 206.5f}, {232.3f, 178.5f, 206.9f},
    {233.2f, 176.0f, 207.4f}, {234.2f, 174.0f, 208.0f}, {235.2f, 171.3f, 208.3f}, {236.2f, 169.1f, 208.7f},
    {237.2f, 166.8f, 208.7f}, {238.2f, 164.6f, 208.2f}, {239.2f, 162.6f, 207.3f}, {240.2f, 161.0f, 206.3f},
    {241.2f, 159.5f, 205.4f}, {242.3f, 158.5f, 204.6f}, {243.2f, 157.8f, 203.9f}, {244.2f, 157.2f, 203.2f},
    {245.2f, 157.0f, 201.8f},
};

/* How much further apart than logged the sides are in the fall, each by half, so that the average is the logged one.
 * It comes in evenly over the climb, which starts too near the cold junction to take the whole of it. */
static float wider;

static uint16_t code_of(float shown) { return (uint16_t)lroundf((shown - AMBIENT_C) / CODE_C); }

/* The logged run through the application: the profile, its setpoint, the control's fan and its pulses are the
 * firmware's own, only the readings are the log's. The run time is the profile's clock after its preheat, 16 s as
 * logged. The fan is asked for until about 235 s; as logged the sides came 57.3 C apart by the raw readings. 6 C
 * further apart they pass 60 C just after it, 16 C further apart while it is still asked for. */
static void the_logged_run_at_33(void)
{
    host_adc[6] = plant_cj_code();
    set_probes(300.0, 300.0);
    app_init();
    app_adjust_right_cal_offset_c_x10(-112);
    settings_set_profile_fan_duty_percent(33);
    CHECK(app_save_settings() == SETTINGS_SAVE_WRITTEN);
    app_init();
    profiles_select_builtin(PROFILE_BUILTIN_SAC305_RAMP);
    host_model_lost_off = 1;
    app_toggle_profile(host_tick);
    unsigned wide = 0, alert_asked = 0, rows = sizeof RUN33 / sizeof RUN33[0];
    float asked_first = 0.0f, asked_last = 0.0f, alert_at = 0.0f;
    int widest = 0;
    for (unsigned k = 0; profiles_get_status()->active; ++k) {
        CHECK(k < 4000U);
        const profile_status_t *p = profiles_get_status();
        float at = p->preheating ? RUN33[0].at : RUN33[0].at + p->elapsed_ms / 1000.0f;
        unsigned i = 1;
        while (i + 1U < rows && RUN33[i].at < at)
            ++i;
        float share = (at - RUN33[i - 1U].at) / (RUN33[i].at - RUN33[i - 1U].at);
        share = share < 0.0f ? 0.0f : share > 1.0f ? 1.0f : share;
        float l = RUN33[i - 1U].left + share * (RUN33[i].left - RUN33[i - 1U].left);
        float r = RUN33[i - 1U].right + share * (RUN33[i].right - RUN33[i - 1U].right);
        float in = (at - RUN33[0].at) / (210.2f - RUN33[0].at); /* 210.2 s: the peak. */
        float half = wider / 2.0f * (in < 0.0f ? 0.0f : in > 1.0f ? 1.0f : in);
        host_adc[0] = code_of(l - half);
        host_adc[2] = code_of(r + half + 11.2f);
        sensors_filter_reset();
        app_cycle();
        read_serial();
        CHECK(supervisor_stop()->cause == STOP_NONE);
        if (!p->active)
            break;
        if (at > 210.0f && fan_asked()) {
            asked_first = asked_first > 0.0f ? asked_first : at;
            asked_last = at;
        }
        if (readings_apart()) {
            if (!wide++) {
                alert_at = at;
                alert_asked = fan_asked();
            }
            CHECK(supervisor_sides_apart() && !heating_pin());
            const app_temps_t *t = &app_get_status()->temps;
            int gap = abs(t->left_uncalibrated_c_x10 - t->right_uncalibrated_c_x10);
            widest = gap > widest ? gap : widest;
        }
    }
    CHECK(profiles_get_status()->completed);
    printf("  logged run %.0f C wider: fan asked for %.1f to %.1f s; sides apart from %.1f s for %u cycles, at most "
           "%.1f C by the raw readings\n", wider, asked_first, asked_last, alert_at, wide, widest / 10.0);
    CHECK(asked_first > 215.0f && asked_first < 220.0f && asked_last > 230.0f && asked_last < 240.0f);
    if (wider == 0.0f) {
        CHECK(!wide && !sides_lines);
        return;
    }
    CHECK(wide > 3U && sides_lines == 1U && (alert_asked != 0U) == (wider > 10.0f));
}

/* The manual hold's overshoot fan, on the panel's BAKE page. */
static void hold_fall(void)
{
    host_model_lost_off = 1; /* These temperatures are set, not simulated. */
    host_adc_flicker = 1;
    host_adc[6] = 1992;
    double a = 2000.0, b = 2000.0;
    set_probes(a, b);
    app_init();
    leave_start_screen(tap);
    app_adjust_hold_target_c_x10((int16_t)(1000 - control_hold_target()));
    app_toggle_heat_force(host_tick);
    CHECK(app_get_status()->control_enabled);
    for (unsigned k = 0, more = 0; more < 4U; ++k) {
        CHECK(k < 400U && supervisor_stop()->cause == STOP_NONE);
        set_probes(a -= 8.0, b -= 1.0);
        app_cycle();
        more += supervisor_sides_apart();
    }
    CHECK(fan_pin() && !heating_pin());
    CHECK(lcd_text(0, 0, "BAKE/MANUAL MODE", false));
    CHECK(lcd_text(7, 0, "SIDES APART", false));
    app_stop_hold(host_tick);
    app_cycle();
    CHECK(!supervisor_sides_apart() && !lcd_text(7, 0, "SIDES APART", false));
}

/* A code that stands still from the fan's stop on, in a profile whose alert comes from the window. The right
 * frozen, the gap passes 60 C, and 15 s later the run stops. The left frozen, it stays too close for an alert and
 * the profile finishes. Neither gets heat after the freeze. */
static void frozen_in_the_window(void)
{
    sn63_fit = hot_right = deep_fall = true;
    start_profile(100);
    bool was = false;
    unsigned after = 0, heated = 0, alert_at = 0, fanned_after = 0;
    for (unsigned k = 0; profiles_get_status()->active; ++k) {
        CHECK(k < 4000U);
        const app_temps_t *t = &app_get_status()->temps;
        /* The first such stop of the fan with no alert yet and the gap near the limit but not at it. The profile
         * reaches its peak, so the sides are already apart at an earlier one. */
        int gap = t->right_uncalibrated_c_x10 - t->left_uncalibrated_c_x10;
        if (fault == SOUND && was && !fan_pin() && !supervisor_sides_apart() && gap >= 570 && gap <= 585) {
            fault = DEAD;
            held = (uint16_t)host_adc[fault_side * 2U];
        }
        was = fan_pin() && profiles_get_status()->current_step >= 3U;
        oven_cycle();
        if (fault != SOUND) {
            ++after;
            heated += heating_pin();
            fanned_after += fan_pin();
            if (!alert_at && supervisor_sides_apart()) {
                alert_at = after;
                CHECK(!fanned_after); /* From the window: the fan has not run since. */
            }
        }
    }
    stop_cause_t cause = supervisor_stop()->cause;
    printf("  %-5s frozen as the fan stops: %s after %.2f s, alert after %.2f s, heat on %.2f s\n",
           fault_side ? "right" : "left", cause == STOP_DISAGREE ? "DISAGREE" : "completed", after / 4.0,
           alert_at / 4.0, heated / 4.0);
    CHECK(after > 0U && !heated);
    if (fault_side)
        CHECK(alert_at && cause == STOP_DISAGREE && after <= 61U);
    else
        CHECK(!alert_at && cause == STOP_NONE && profiles_get_status()->completed);
}

/* One probe goes wrong at one of four moments of the same profile. Whatever it then reads, the run ends with the
 * heater off; an excused gap gets no heat, and any other gets at most the two samples before the third stops. */
typedef enum { BEFORE_FAN, UNDER_FAN, EXCUSED, AFTER_FAN, MOMENTS } moment_t;
static moment_t moment;

static void faulty_probe(void)
{
    static const char *const faults[] = {"", "unplugged", "dead", "reads high", "reads low"};
    static const char *const moments[] = {"before the fan", "under the fan", "excused", "after the fan"};
    static const char *const causes[] = {"completed", "OVERTEMP", "ABOVE_TARGET", "NO_RISE", "STUCK", "DISAGREE",
                                         "PROBE", "CJ", "TIME", "", "", "", "", "", "", "", "CANNOT_FOLLOW"};
    fault_t wanted = fault;
    fault = SOUND;
    start_profile(100);
    bool fanned_tail = false, excused = false;
    unsigned under_fan = 0, heated = 0, heated_wide = 0, wide = 0, after = 0;
    for (unsigned k = 0; profiles_get_status()->active; ++k) {
        CHECK(k < 4000U);
        if (fault == SOUND) {
            const profile_status_t *p = profiles_get_status();
            bool tail = p->current_step >= 3U; /* From the fall on. */
            fanned_tail |= tail && fan_pin();
            excused |= supervisor_sides_apart();
            under_fan += fanned_tail && fan_pin();
            if ((moment == BEFORE_FAN && p->current_step == 2U && p->step_elapsed_ms > 20000U) ||
                (moment == UNDER_FAN && under_fan == 8U) || (moment == EXCUSED && supervisor_sides_apart()) ||
                (moment == AFTER_FAN && excused && !fan_pin())) {
                fault = wanted;
                held = (uint16_t)(host_adc[fault_side * 2U]);
            }
        }
        oven_cycle();
        bool heat_on = heating_pin();
        wide = readings_apart() ? wide + 1U : 0U;
        CHECK(!supervisor_sides_apart() || !heat_on);
        CHECK(supervisor_stop()->cause == STOP_NONE || !heat_on);
        if (fault != SOUND) {
            ++after;
            heated += heat_on;
            if (heat_on && wide) {
                ++heated_wide;
                CHECK(wide <= 2U); /* Only the two samples before the third one stops. */
            }
        }
    }
    CHECK(after > 0U && !heating_pin());
    stop_cause_t cause = supervisor_stop()->cause;
    printf("  %-5s %-10s %-14s: %-13s after %6.2f s, heat on %5.2f s of it (%u cycles while apart)\n",
           fault_side ? "right" : "left", faults[wanted], moments[moment], causes[cause], after / 4.0, heated / 4.0,
           heated_wide);
    /* A code that stands still ends the alert with no heat. Not the left frozen as the alert begins, or earlier:
     * the right falls towards it, and the gap is within the limit before 15 s are over. */
    if (wanted == DEAD && (moment == AFTER_FAN || (fault_side == 1U && (moment == UNDER_FAN || moment == EXCUSED))))
        CHECK(cause == STOP_DISAGREE && !heated);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    int failed = 0;
    failed |= test_case("the logged fall at 215 C is an alert, not a stop", logged_fall);
    failed |= test_case("a side that stops or rises ends the exception", falling_limits);
    failed |= test_case("only a gap that opens under the cooling fan is excused", begins_only_under_the_fan);
    failed |= test_case("a gap may still pass 60 C within 10 s of a cooling fan", begins_just_after_the_fan);
    failed |= test_case("the logged fall with its own fan timing is an alert", logged_fall_with_its_fan);
    failed |= test_case("the raw pair counts too", uncalibrated_pair);
    failed |= test_case("no heat before the gap closes", gap_closes_after_the_fan);
    failed |= test_case("without the fan the gap must go on closing", closing_rules);
    failed |= test_case("a flicker at the limit neither heats nor stops", flicker_at_the_limit);
    failed |= test_case("a probe frozen during the alert ends it", frozen_probe_ends_the_alert);
    failed |= test_case("the logged SN63PB37 fall stays within the limit", logged_sn63_fall);
    failed |= test_case("the fan stopping and starting keeps the excuse", fan_comes_back);
    failed |= test_case("every other stop still ends the run", other_stops);
    failed |= test_case("a run's end forgets the excuse", run_end_forgets);
    failed |= test_case("a side stuck in a profile's climb stops the run", a_side_stuck_in_a_climb);
    failed |= test_case("a code change or a falling setpoint restarts the climb", what_restarts_the_count);
    failed |= test_case("after a jump the other side's rise counts from it", after_a_jump_of_the_setpoint);
    failed |= test_case("a failed sample does not restart a stuck side's climb", a_failed_sample_is_no_change_of_code);
    failed |= test_case("the climb rule leaves holds, falls, flicker and code 0", a_stuck_side_the_climb_rule_leaves_alone);
    failed |= test_case("a profile's fan fall finishes with the alert shown", profile_fall);
    failed |= test_case("the fall fitted to the SN63PB37 run finishes with no alert", profile_fall_sn63);
    for (unsigned i = 0; i < 5; ++i) {
        static const unsigned duties[] = {0U, 1U, 33U, 99U, 100U};
        fall_duty = duties[i];
        char name[80];
        snprintf(name, sizeof name, "a gap under PROFILE FAN %u %s", fall_duty,
                 fall_duty == 0U ? "stops the run" : "is an alert");
        failed |= test_case(name, gap_under_a_profile_fan);
    }
    for (unsigned i = 0; i < 3; ++i) {
        static const float wide[] = {0.0f, 6.0f, 16.0f};
        wider = wide[i];
        char name[80];
        snprintf(name, sizeof name, "the logged run at PROFILE FAN 33, %.0f C wider", wider);
        failed |= test_case(name, the_logged_run_at_33);
    }
    fall_duty = 33U;
    for (unsigned i = 0; i < 2; ++i) {
        wrong = i != 0U;
        printf("  at PROFILE FAN 33, %s:\n", wrong ? "one thing wrong" : "the same with nothing wrong");
        failed |= test_case(wrong ? "a side not falling stops" : "a side falling slowly is an alert",
                            a_side_not_falling);
        failed |= test_case(wrong ? "the average not falling stops" : "the average falling again is an alert",
                            the_average_not_falling);
        failed |= test_case(wrong ? "a side 6 C up stops" : "a side under 6 C up is an alert", a_side_heating);
    }
    failed |= test_case("at 33, heat asked for stops", heat_asked_for);
    failed |= test_case("at 33, no fan asked for stops", no_fan_asked_for);
    failed |= test_case("at 33, a gap there before the fan stops", a_gap_there_before_the_fan);
    for (frozen_side = 0; frozen_side < 2; ++frozen_side)
        failed |= test_case(frozen_side ? "at 33, the right probe frozen in the alert stops"
                                        : "at 33, the left probe frozen in the alert stops",
                            a_probe_frozen_in_the_alert);
    failed |= test_case("a manual hold's fan fall shows the alert", hold_fall);
    failed |= test_case("a profile that heats again after the fall finishes", profile_fall_long);
    fault = SOUND;
    fault_side = 0;
    failed |= test_case("the left probe frozen inside the window", frozen_in_the_window);
    fault_side = 1;
    failed |= test_case("the right probe frozen inside the window", frozen_in_the_window);
    for (unsigned tail = 0; tail < 2; ++tail) {
        long_tail = tail != 0U;
        printf("  one probe going wrong, %s:\n", long_tail ? "SAC305 and a hold at 180 C" : "SAC305");
        for (fault = UNPLUGGED; fault <= READS_LOW; ++fault)
            for (fault_side = 0; fault_side < 2; ++fault_side)
                for (moment = BEFORE_FAN; moment < MOMENTS; ++moment) {
                    char name[80];
                    snprintf(name, sizeof name, "faulty probe %d side %u moment %d profile %u", fault, fault_side,
                             moment, tail);
                    failed |= test_case(name, faulty_probe);
                }
    }
    return failed;
}
