#include "app.h"
#include "serial_log.h"
#include "profiles.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../plant.h"
#pragma GCC diagnostic pop
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* The parent opens a raw PTY and passes its master descriptor. Stdin drives
 * test-only actions. The oven receives commands exclusively through USART1.
 * With a third argument "plant", a simulated oven (plant.h) answers the heat and fan outputs, so that a run
 * or a tune goes as on an oven. */
static plant_t plant;
static int planted;
static unsigned ticks;

static void receive(const unsigned char *bytes, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        host_usart_receive(bytes[i], USART_SR_RXNE);
}

static int tick(int terminal)
{
    unsigned char bytes[256];
    size_t count = 0;
    int byte;

    host_tick += 10U;
    app_task(host_tick);
    if (planted && ++ticks % 25U == 0U) { /* One 250 ms control cycle of the oven. */
        plant_advance(&plant, heat_pin(), fan_pin());
        plant_sample(&plant);
    }
    while ((byte = host_usart_step()) >= 0)
        bytes[count++] = (unsigned char)byte;
    for (size_t sent = 0; sent < count;) {
        ssize_t n = write(terminal, bytes + sent, count - sent);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }
    return 0;
}

/* What the firmware takes as the melting point: of each built-in, then of a custom slot at these peaks. */
static void print_melting(void)
{
    static const int16_t peaks[] = {1000, 1899, 1900, 2299, 2300, 2600};

    printf("melting");
    for (unsigned id = 0; id < PROFILE_BUILTIN_COUNT; ++id) {
        profiles_select_builtin((profile_builtin_id_t)id);
        printf(" %d", profiles_get_melting_c_x10(0));
    }
    profiles_select_slot(0U);
    for (unsigned i = 0; i < sizeof peaks / sizeof peaks[0]; ++i)
        printf(" %d:%d", peaks[i], profiles_get_melting_c_x10(peaks[i]));
    printf("\n");
}

int main(int argc, char **argv)
{
    if (argc != 3 && !(argc == 4 && !strcmp(argv[3], "plant")))
        return 2;
    int terminal = atoi(argv[1]);
    FILE *received = fopen(argv[2], "wb");
    if (!received)
        return 2;
    struct pollfd fds[] = {{.fd = STDIN_FILENO, .events = POLLIN},
                           {.fd = terminal, .events = POLLIN}};

    host_adc[2] = 2;
    host_adc[6] = 3119;
    host_adc_flicker = 1;
    planted = argc == 4;
    if (planted) {
        host_adc_flicker = 0; /* The plant's readings have their own noise. */
        plant_reset(&plant, &OVENS[23], 1.25f, 1.0f); /* Cold, with the built-in heater model's constants. */
    }
    RCC->CSR = RCC_CSR_PORRSTF;
    app_init();
    for (;;) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            return 2;
        }
        if (fds[0].revents & POLLIN) {
            unsigned char action;
            if (read(STDIN_FILENO, &action, 1) != 1)
                return 2;
            if (action == 'r') {
                if (app_factory_reset() == SETTINGS_SAVE_FAILED)
                    return 2;
            } else if (action == 'p') {
                static const unsigned char partial[] = "reflow";
                receive(partial, sizeof partial - 1U);
            } else if (action == 't') {
                for (unsigned i = 0; i < 100U; ++i)
                    if (tick(terminal) < 0)
                        return 2;
            } else if (action == 'M') { /* A simulated minute. */
                for (unsigned i = 0; i < 6000U; ++i)
                    if (tick(terminal) < 0)
                        return 2;
            } else if (action == 'm') {
                print_melting();
            } else {
                return 2;
            }
            if (puts("ready") == EOF || fflush(stdout) == EOF)
                return 2;
        }
        if (fds[1].revents & POLLIN) {
            unsigned char bytes[256];
            ssize_t count = read(terminal, bytes, sizeof bytes);
            if (count <= 0 || fwrite(bytes, 1, count, received) != (size_t)count ||
                fflush(received) == EOF)
                return 2;
            receive(bytes, (size_t)count);
            /* Cover a complete EEPROM reply across temperature deadlines. */
            for (unsigned i = 0; i < 64U; ++i)
                if (tick(terminal) < 0)
                    return 2;
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))
            return 0;
        if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            return 2;
    }
}
