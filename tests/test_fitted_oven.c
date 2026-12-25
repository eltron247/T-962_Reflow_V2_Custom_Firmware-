/* The five built-in profiles on a plant fitted to the logs of the one oven that has run them (2026-12-24), with
 * the constants that oven was tuned to. Time is the simulated tick. */
#pragma GCC diagnostic ignored "-Wunused-function" /* Not all of plant.h: this oven is its own. */
#include "plant.h"
#include "settings.h"

/* Element, probe, and a chamber with a wall node whose loss grows with temperature. Both sides read the average. */
#define RATE 2.304185f
#define LOSS 0.001050075f
#define LOSS_GROWTH 1.260066f /* Of the loss, per 100 C above the room. */
#define FAN_LOSS 0.006124524f
#define WALL_COUPLING 0.005558363f
#define WALL_TAU_S 272.8407f
#define WALL_LOSS 0.000001752f
#define ELEMENT_TAU_S 27.68449f
#define PROBE_TAU_S 0.5f
#define CONVECTED 0.1406628f

static float g_element, g_air, g_wall, g_probe;

static void advance(plant_t *p, bool heat, bool fan)
{
    const float cold = ELEMENT_START * ELEMENT_START * ELEMENT_START * ELEMENT_START;
    const float full = (1.0f - cold) * (1.0f - CONVECTED) + CONVECTED * (1.0f - ELEMENT_START);
    const float dt = 0.0625f;

    for (int step = 0; step < 4; ++step) {
        float x = g_element, rise = g_air - AMBIENT_C, air = g_air;
        float output = ((x * x * x * x - cold) * (1.0f - CONVECTED) + CONVECTED * (x - ELEMENT_START)) / full;
        g_element += dt * ((heat ? 1.0f : 0.0f) - output) / ELEMENT_TAU_S;
        if (g_element < ELEMENT_START)
            g_element = ELEMENT_START;
        g_air += dt * (RATE * output - (LOSS * (1.0f + LOSS_GROWTH * rise / 100.0f) + (fan ? FAN_LOSS : 0.0f)) * rise -
                       WALL_COUPLING * (air - g_wall));
        g_wall += dt * ((air - g_wall) / WALL_TAU_S - WALL_LOSS * (g_wall - AMBIENT_C));
        g_probe += dt * (g_air - g_probe) / PROBE_TAU_S;
    }
    p->probe[0] = p->probe[1] = g_probe;
}

/* The highest shown average less the profile's peak. */
static float top_less_peak(profile_builtin_id_t id)
{
    static const uint32_t TUNED[HEAT_CONSTANTS] = {30663236U, 2200000U, 2347847U, 3687U, 139260U};
    plant_t p;
    plant_reset(&p, &OVENS[0], 1.0f, 1.0f); /* Only its pins and ADC: the oven is the one above. */
    app_init();
    CHECK(settings_set_heat_model(TUNED));
    g_element = ELEMENT_START;
    g_air = g_wall = g_probe = AMBIENT_C;
    profiles_select_builtin(id);
    app_toggle_profile(host_tick);
    CHECK(profiles_get_status()->active);
    float peak = profiles_get_highest_target_c_x10(profiles_get_profile()) * 0.1f, top = 0;
    while (app_get_status()->control_enabled && supervisor_stop()->cause == STOP_NONE) {
        plant_sample(&p);
        host_tick += 250U;
        app_task(host_tick);
        CHECK(!heat_pin() || !fan_pin());
        advance(&p, heat_pin(), fan_pin());
        top = shown_average() > top ? shown_average() : top;
    }
    CHECK(profiles_get_status()->completed && supervisor_stop()->cause == STOP_NONE);
    return top - peak;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    bool reached = true;
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        profiles_select_builtin((profile_builtin_id_t)id);
        const char *name = profiles_get_profile()->name;
        float error = top_less_peak((profile_builtin_id_t)id);
        printf("  %-14s top less peak %+.1f C (simulated)\n", name, error);
        reached &= fabsf(error) <= 2.0f;
    }
    printf("%s every built-in tops within 2 C of its peak on the fitted oven\n", reached ? "PASS" : "FAIL");
    return !reached;
}
