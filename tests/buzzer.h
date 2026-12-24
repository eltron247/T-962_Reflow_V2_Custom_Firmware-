/* What the buzzer sounded: each pulse's length and the gap after it in passes of 10 ms of simulated time. A beep's
 * length is itself the requirement under test, and the time is the simulated tick, so no machine's speed changes
 * it. */
#ifndef BUZZER_H
#define BUZZER_H
#include <stdbool.h>
#include <string.h>
#include "main.h"
#include "test.h"

static struct { unsigned count, on[32], gap[32]; bool was; } heard;

static void forget(void) { memset(&heard, 0, sizeof heard); }

/* Call once after every pass. */
static void hear(void)
{
    bool on = TIM4->CCR4 != 0U;
    if (on) {
        if (!heard.was) {
            CHECK(heard.count < sizeof heard.on / sizeof heard.on[0]);
            ++heard.count;
        }
        ++heard.on[heard.count - 1U];
    } else if (heard.count) {
        ++heard.gap[heard.count - 1U];
    }
    heard.was = on;
}

/* Exactly count pulses, each this many passes long. */
static inline bool sounded(unsigned count, unsigned passes)
{
    bool same = heard.count == count;
    for (unsigned i = 0; same && i < count; ++i)
        same = heard.on[i] == passes;
    if (!same) {
        fprintf(stderr, "expected %u pulses of %u passes, heard %u:", count, passes, heard.count);
        for (unsigned i = 0; i < heard.count; ++i)
            fprintf(stderr, " %u", heard.on[i]);
        fprintf(stderr, "\n");
    }
    return same;
}

#define THREE_BEEPS 3U, 30U /* The end of a run as it has always sounded: three of 300 ms. */
#define SHORT_PASSES 7U     /* A key's, a save's and a stop alarm's beep: 70 ms. */
#endif
