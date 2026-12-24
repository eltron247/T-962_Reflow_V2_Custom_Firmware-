/* Independent simulated runs, one forked process each, as many at a time as there are processors. */
#ifndef PARALLEL_H
#define PARALLEL_H
#include <sys/mman.h>
#include "test.h"

/* Fills results[0..count) by calling run(i, &results[i]). A run that fails a CHECK fails the caller. */
static void *run_parallel(unsigned count, size_t size, void (*run)(unsigned, void *))
{
    char *results = mmap(NULL, count * size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(results != MAP_FAILED);
    long processors = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned limit = processors > 1 ? (unsigned)processors : 1U, running = 0, started = 0;
    fflush(NULL);
    while (started < count || running) {
        if (started < count && running < limit) {
            pid_t child = fork();
            CHECK(child >= 0);
            if (child == 0) {
                run(started, results + started * size);
                _exit(0);
            }
            ++started;
            ++running;
        } else {
            int status;
            CHECK(wait(&status) > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
            --running;
        }
    }
    return results;
}
#endif
