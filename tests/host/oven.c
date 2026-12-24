#include "app.h"
#include "serial_log.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* The parent opens a raw PTY and passes its master descriptor. Stdin drives
 * test-only actions. The oven receives commands exclusively through USART1. */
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

int main(int argc, char **argv)
{
    if (argc != 3)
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
