/*
 * Host test for the driver-call watchdog in common/gpu-lifecycle.c.
 *
 * The GPU payloads cannot recover if sceAgcDriverSubmitDcb never returns:
 * main is wedged, so the only useful outcome is a verdict written before the
 * process dies. This test pins that path without a console by running a
 * deliberately blocking submit under gpu_watchdog_arm_phase(..., "submit") in
 * a child process. The child must exit 3 and leave "RESULT: SKIP submit
 * stalled" in its probe log; if the watchdog regresses the parent kills the
 * child after a bound and fails instead of hanging CI.
 *
 * The child is a fork rather than a separate binary because the handler calls
 * _exit(3) — the watchdog would otherwise terminate the whole test suite.
 */
#define _POSIX_C_SOURCE 200809L

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../common/gpu-lifecycle.h"
#include "../../common/probe.h"

static int failures;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            failures++;                                                        \
        }                                                                      \
    } while (0)

/*
 * gpu-lifecycle.c also carries the allocation ladder and teardown, which the
 * payload links against libkernel. The watchdog test never calls them, but the
 * object file still references this symbol, so provide the link-time stub.
 */
int sceKernelAllocateMainDirectMemory(size_t len, size_t alignment,
                                      int memory_type, int64_t *offset)
{
    (void)len;
    (void)alignment;
    (void)memory_type;
    (void)offset;
    return -1;
}

static int blocking_submit(void)
{
    const struct timespec past_timeout = {2, 0}; /* deadline below is 50 ms */

    (void)nanosleep(&past_timeout, NULL);
    return 0;
}

/* Runs in the child; the watchdog handler should _exit(3) inside this call. */
static int stalled_child(const char *log_path)
{
    probe_set_path(log_path);
    if (probe_open("watchdog-test", "0.0.0") != 0) {
        return 20; /* cannot write a verdict, so the test cannot prove anything */
    }
    if (gpu_watchdog_arm_phase(50, "submit") != 0) {
        return 21; /* timer unavailable */
    }

    (void)blocking_submit();

    /* Reached only when SIGALRM did not fire: the watchdog is broken. */
    gpu_watchdog_disarm();
    return 22;
}

static int file_contains(const char *path, const char *needle)
{
    FILE *f = fopen(path, "rb");
    char buf[1024];
    size_t n;
    int found = 0;

    if (f == NULL) {
        return 0;
    }
    n = fread(buf, 1, sizeof buf - 1u, f);
    buf[n] = '\0';
    if (strstr(buf, needle) != NULL) {
        found = 1;
    }
    (void)fclose(f);
    return found;
}

static void test_submit_stall(void)
{
    const struct timespec poll = {0, 10 * 1000 * 1000}; /* 10 ms */
    char path[128];
    pid_t pid;
    int status = 0;
    int reaped = 0;
    int waited;

    (void)snprintf(path, sizeof path, "/tmp/ps5-hw-probe-watchdog-%ld.log",
                   (long)getpid());
    (void)unlink(path);

    pid = fork();
    if (pid < 0) {
        CHECK(0, "fork failed");
        return;
    }
    if (pid == 0) {
        _exit(stalled_child(path));
    }

    /* Bound the wait so a broken watchdog fails this suite instead of hanging
     * CI. 500 * 10 ms = 5 s, far longer than the 50 ms deadline. */
    for (waited = 0; waited < 500; waited++) {
        pid_t r = waitpid(pid, &status, WNOHANG);

        if (r == pid) {
            reaped = 1;
            break;
        }
        if (r < 0) {
            break;
        }
        (void)nanosleep(&poll, NULL);
    }

    if (!reaped) {
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, &status, 0);
        CHECK(0, "blocked submit was not terminated by the watchdog");
        (void)unlink(path);
        return;
    }

    CHECK(WIFEXITED(status), "watchdog child did not exit normally");
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3,
          "watchdog child exit %d, want 3",
          WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    CHECK(file_contains(path, "RESULT: SKIP submit stalled"),
          "probe log lacks 'RESULT: SKIP submit stalled'");
    (void)unlink(path);
}

int main(void)
{
    test_submit_stall();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("watchdog: stalled submit -> SKIP submit stalled, exit 3 OK\n");
    return 0;
}
