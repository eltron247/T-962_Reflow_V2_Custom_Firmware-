/* Holds on the simulated ovens must arrive with little overshoot and then stay still. Uses nothing the on/off
 * firmware did not also have, so that it can be run against it: 73d878f fails it. */
#include "parallel.h"
#include "plant.h"

static const int HOLDS[] = {75, 100, 150, 200};
static const float RATIOS[] = {1.15f, 1.25f, 1.4f};
static const float MAINS[] = {0.81f, 1.0f, 1.15f};
static unsigned plausible_ovens[OVEN_COUNT], plausible_count;
#define PER_HOLD (26U * 3U * 3U)

typedef struct { float over, swing; bool stopped; } hold_t;

static void hold_run(unsigned index, void *out)
{
    hold_t *result = out;
    int target = HOLDS[index / PER_HOLD];
    unsigned one = index % PER_HOLD;
    plant_t p;
    plant_reset(&p, &OVENS[plausible_ovens[one / 9U]], RATIOS[one / 3U % 3U], MAINS[one % 3U]);
    app_init();
    start_hold_at(target);
    float high = -1000.0f, low = 1000.0f, top = -1000.0f;
    for (unsigned k = 0; k < 3600 && supervisor_stop()->cause == STOP_NONE; ++k) {
        plant_cycle(&p);
        float shown = shown_average();
        top = shown > top ? shown : top;
        if (k >= 2400) { /* The last 300 s. */
            high = shown > high ? shown : high;
            low = shown < low ? shown : low;
        }
    }
    *result = (hold_t){top - target, high - low, supervisor_stop()->cause != STOP_NONE};
}

static int ascending(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return x > y ? 1 : x < y ? -1 : 0;
}

static void overshoot(void)
{
    CHECK(plausible_count == 26);
    hold_t *all = run_parallel(4U * PER_HOLD, sizeof *all, hold_run);
    bool good = true;
    for (unsigned h = 0; h < 4; ++h) {
        float over[PER_HOLD], swing[PER_HOLD];
        unsigned n = 0;
        for (unsigned i = 0; i < PER_HOLD; ++i)
            if (!all[h * PER_HOLD + i].stopped) {
                over[n] = all[h * PER_HOLD + i].over;
                swing[n++] = all[h * PER_HOLD + i].swing;
            }
        CHECK(n > 0);
        qsort(over, n, sizeof *over, ascending);
        qsort(swing, n, sizeof *swing, ascending);
        printf("  hold %3d C: %u of %u runs not stopped, overshoot median %.1f max %.1f C, swing median %.1f "
               "max %.1f C\n", HOLDS[h], n, PER_HOLD, over[n / 2], over[n - 1], swing[n / 2], swing[n - 1]);
        good &= n * 5U >= PER_HOLD * 3U && over[n / 2] < 3.0f && over[n - 1] < 14.0f && swing[n / 2] < 1.0f;
    }
    CHECK(good);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    for (unsigned i = 0; i < OVEN_COUNT; ++i)
        if (plausible(&OVENS[i]))
            plausible_ovens[plausible_count++] = i;
    return test_case("holds arrive with little overshoot and stay still", overshoot);
}
