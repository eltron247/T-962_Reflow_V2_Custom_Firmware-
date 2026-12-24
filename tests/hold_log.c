/* Prints the serial log of the host-built firmware holding 150 C on a simulated oven: 15 s at rest, then the
 * hold with the heater pulsed by the firmware itself. test_fit_heat_model.py feeds it to the fit tool.
 *
 *     hold_log <element s> <probe s> <rate> <loss> <convected>
 *
 * The oven's two sides heat as 1 to 1.2, with probe lags of 1.2 and 0.85 times the one given, and no wall mass,
 * which neither the fit tool nor the firmware's model has. */
#include "plant.h"
#include "settings.h"
#include <stdlib.h>

static void drain(void)
{
    int byte;
    while ((byte = host_usart_step()) >= 0)
        putchar(byte);
}

int main(int argc, char **argv)
{
    CHECK(argc == 6);
    const oven_t oven = {.te = strtof(argv[1], NULL), .ts = strtof(argv[2], NULL), .rate = strtof(argv[3], NULL),
                         .loss = strtof(argv[4], NULL), .fan_loss = 0.01f, .tw = 200.0f,
                         .convected = strtof(argv[5], NULL)};
    plant_t p;
    host_adc_flicker = 1;
    plant_reset(&p, &oven, 1.2f, 1.0f);
    app_init();
    for (unsigned k = 0; k < 60U + 2400U; ++k) {
        if (k == 60U)
            start_hold_at(150);
        plant_cycle(&p);
        drain();
    }
    CHECK(supervisor_stop()->cause == STOP_NONE);
    return 0;
}
