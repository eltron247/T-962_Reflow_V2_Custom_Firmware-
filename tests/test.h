#ifndef TEST_H
#define TEST_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    _exit(1); \
} } while (0)

#define CHECK_BYTES(actual, expected, size) CHECK(memcmp(actual, expected, size) == 0)

static int test_case(const char *name, void (*run)(void))
{
    int status;
    pid_t child = fork();
    if (child == 0) {
        run();
        _exit(0);
    }
    int failed = child < 0 || waitpid(child, &status, 0) != child ||
                 !WIFEXITED(status) || WEXITSTATUS(status) != 0;
    printf("%s %s\n", failed ? "FAIL" : "PASS", name);
    return failed;
}
#endif
