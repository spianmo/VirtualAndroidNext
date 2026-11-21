// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0 (Darwin host): `m0 <probe> [arguments]`. Exit status 0 when every
// check of the probe passed, 1 when one failed, 2 on a usage error.
//
// On iOS the spike app (ios/) calls m0_main() from a background thread
// after launch: without arguments it runs every probe in turn (the negative
// controls last, because they may end the process) and copies its output to
// Documents/m0.log.
#include "m0.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <TargetConditionals.h>

static const struct {
    const char* name;
    int (*fn)(int, char**);
    const char* what;
} probes[] = {
    {"image", m0_probe_image, "run the test kernel image from an alias of its signed section"},
    {"window", m0_probe_window, "reservation limits, RAM memory entries, views, discard"},
    {"pages", m0_probe_pages, "16 KiB host-page granularity of map, protect, remap"},
    {"faults", m0_probe_faults, "SIGSEGV/SIGBUS and Mach exception handlers: resume, emulate, cost"},
    {"preg", m0_probe_x18, "does Darwin clear the platform register on preemption, syscalls, signals"},
};

static int run(int argc, char** argv)
{
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++)
        if (!strcmp(argv[0], probes[i].name)) {
            int rc = probes[i].fn(argc - 1, argv + 1);
            printf("m0.exit.%s=%d\n", argv[0], rc);
            fflush(stdout);
            return rc;
        }
    return -1;
}

#if TARGET_OS_IPHONE
static int tee_fds[2] = {-1, -1};
static int tee_out = -1, tee_log = -1;

static void* tee_thread(void* arg)
{
    (void)arg;
    char buf[4096];
    for (;;) {
        ssize_t n = read(tee_fds[0], buf, sizeof(buf));
        if (n <= 0)
            break;
        if (write(tee_out, buf, (size_t)n) < 0 || (tee_log >= 0 && write(tee_log, buf, (size_t)n) < 0))
            break;
    }
    return NULL;
}

static void start_tee(void)
{
    const char* home = getenv("HOME");
    char path[1024];
    snprintf(path, sizeof(path), "%s/Documents/m0.log", home ? home : ".");
    tee_log = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    tee_out = dup(STDOUT_FILENO);
    if (pipe(tee_fds) != 0)
        return;
    dup2(tee_fds[1], STDOUT_FILENO);
    pthread_t t;
    pthread_create(&t, NULL, tee_thread, NULL);
    pthread_detach(t);
}
#endif

int m0_main(int argc, char** argv);

int m0_main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
#if TARGET_OS_IPHONE
    start_tee();
    if (argc < 2) {
        static char* steps[][4] = {
            {"preg", "--iters", "300000000", NULL},
            {"pages", NULL},
            {"faults", NULL},
            {"window", NULL},
            {"image", "--variant", "pie", NULL},
            {"image", "--variant", "fixed", NULL},
            {"image", "--variant", "pie", "--controls"},
        };
        int failed = 0;
        for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
            int n = 0;
            while (n < 4 && steps[i][n])
                n++;
            failed |= run(n, steps[i]) != 0;
        }
        printf("m0.exit.all=%d\n", failed);
        fflush(stdout);
        sleep(1); /* let the tee drain */
        return failed;
    }
#endif
    if (argc >= 2) {
        int rc = run(argc - 1, argv + 1);
        if (rc >= 0)
            return rc;
    }
    fprintf(stderr, "usage: m0 <probe> [arguments]\n");
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++)
        fprintf(stderr, "  %-8s %s\n", probes[i].name, probes[i].what);
    return 2;
}

#ifndef M0_APP
int main(int argc, char** argv)
{
    return m0_main(argc, argv);
}
#endif
