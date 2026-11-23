// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0 (Darwin host): `m0 <probe> [arguments]`. Exit status 0 when every
// check of the probe passed, 1 when one failed, 2 on a usage error.
//
// On iOS the spike app (ios/) calls m0_main() from a background thread
// after launch with its launch arguments: without any it runs every probe in
// turn but those that may end the process (mem, files, image --controls, faults
// --blocked: launches of their own), and copies its output to
// Documents/<name>.log (m0.log, or --log-name <name>).
#include "m0.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <TargetConditionals.h>
#include <mach-o/dyld.h>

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
    {"mem", m0_probe_mem, "commit RAM of a memory entry (one or two views) until the limit"},
    {"files", m0_probe_files, "a read-only disk file mapped as the host's files area: footprint, limit"},
#ifdef M0_APP
    {"big", m0_probe_big, "alias and run a large section of an embedded framework"},
#endif
};

static int run(int argc, char** argv)
{
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++)
        if (!strcmp(argv[0], probes[i].name)) {
            m0_failures = 0;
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

static char documents[1024];

static void start_tee(const char* name)
{
    const char* home = getenv("HOME");
    snprintf(documents, sizeof(documents), "%s/Documents", home ? home : ".");
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s.log", documents, name);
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

#if TARGET_OS_IPHONE
/* Every probe in turn (those that may end the process run in launches of
   their own: mem, image --controls, faults --blocked). The images and the
   large sections are also read from frameworks embedded in the app. */
static int run_all(void)
{
    char exe[1024];
    uint32_t n = sizeof(exe);
    char kfw[1200] = "";
    if (_NSGetExecutablePath(exe, &n) != 0)
        exe[0] = 0;
    char* slash = strrchr(exe, '/');
    if (slash)
        *slash = 0;
    snprintf(kfw, sizeof(kfw), "%s/Frameworks/M0KImage.framework/M0KImage", exe);
    static char* steps[][6] = {
        {"preg", "--iters", "300000000", NULL},
        {"pages", NULL},
        {"faults", NULL},
        {"window", NULL},
        {"image", "--variant", "pie", NULL},
        {"image", "--variant", "fixed", NULL},
        {"image", "--variant", "pie", "--source", "dylib"},
        {"image", "--variant", "fixed", "--source", "dylib"},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        char* v[8] = {0};
        int k = 0;
        while (k < 6 && steps[i][k]) {
            v[k] = steps[i][k];
            k++;
        }
        if (!strcmp(v[k - 1], "dylib")) { /* --source dylib: the embedded framework */
            if (access(kfw, R_OK) != 0) {
                printf("m0.app.skip=image %s from a framework: none embedded\n", v[2]);
                continue;
            }
            v[k++] = "--dylib";
            v[k++] = kfw;
        }
        failed |= run(k, v) != 0;
    }
    static const unsigned big_mib[] = {16, 256, 1024};
    for (size_t i = 0; i < sizeof(big_mib) / sizeof(big_mib[0]); i++) {
        char fw[1200];
        snprintf(fw, sizeof(fw), "%s/Frameworks/M0Big%u.framework/M0Big%u", exe, big_mib[i], big_mib[i]);
        if (access(fw, R_OK) != 0) {
            printf("m0.app.skip=big %u MiB: no framework\n", big_mib[i]);
            continue;
        }
        char* v[3] = {"big", "--dylib", fw};
        failed |= run(3, v) != 0;
    }
    printf("m0.exit.all=%d\n", failed);
    fflush(stdout);
    sleep(1); /* let the tee drain */
    return failed;
}
#endif

int m0_main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
#if TARGET_OS_IPHONE
    /* devicectl passes the -- that separates the arguments on */
    if (argc >= 2 && !strcmp(argv[1], "--")) {
        argv[1] = argv[0];
        argv++;
        argc--;
    }
    /* [--log-name <name>]: the copy goes to Documents/<name>.log (default
       m0 for every probe, else the probe's name) */
    const char* name = argc >= 2 ? argv[1] : "m0";
    if (argc >= 3 && !strcmp(argv[1], "--log-name")) {
        name = argv[2];
        argv[2] = argv[0];
        argv += 2;
        argc -= 2;
    }
    start_tee(argc >= 2 ? name : "m0");
    printf("m0.app.args=");
    for (int i = 1; i < argc; i++)
        printf("%s%s", i > 1 ? " " : "", argv[i]);
    printf("\n");
    if (argc < 2)
        return run_all();
    if (!strcmp(argv[1], "mem") || !strcmp(argv[1], "files")) {
        /* the steps are also written with fsync: the system may end the process */
        static char log[1300];
        snprintf(log, sizeof(log), "%s/%s.sync.log", documents, name);
        char** v = calloc((size_t)argc + 3, sizeof(char*));
        for (int i = 0; i < argc; i++)
            v[i] = argv[i];
        v[argc] = "--log";
        v[argc + 1] = log;
        argv = v;
        argc += 2;
    }
    int rc = run(argc - 1, argv + 1);
    if (rc >= 0) {
        sleep(1); /* let the tee drain */
        return rc;
    }
#else
    if (argc >= 2) {
        int rc = run(argc - 1, argv + 1);
        if (rc >= 0)
            return rc;
    }
#endif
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
