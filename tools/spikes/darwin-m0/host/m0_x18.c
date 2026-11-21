// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, probe `preg`: how often the host kernel changes the platform
// register under a user thread that holds a value in it, while the thread
// spins, makes system calls, yields, takes signals, or competes with busy
// threads. Portable: part of `m0` on Darwin, and with -DM0_X18_MAIN a
// standalone program for the Linux build server (built with -ffixed-x18 so
// that no compiled code of the program itself uses the register).
//
//   m0 preg [--iters N]   (preg: the platform register)
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

uint64_t m0_x18_spin(uint64_t magic, uint64_t iters, uint64_t mode, uint64_t seen[2]);
int m0_probe_x18(int argc, char** argv);

#define MAGIC 0x1800cafe5a5a1818ull

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static atomic_int stop;
static atomic_ulong signals;
static pthread_t target;

static void on_signal(int sig)
{
    (void)sig;
    atomic_fetch_add_explicit(&signals, 1, memory_order_relaxed);
}

static void* kicker(void* arg)
{
    (void)arg;
    while (!atomic_load(&stop)) {
        pthread_kill(target, SIGUSR1);
        usleep(100);
    }
    return NULL;
}

static void* spinner(void* arg)
{
    volatile uint64_t x = (uint64_t)(uintptr_t)arg;
    while (!atomic_load(&stop))
        x = x * 6364136223846793005ull + 1;
    return NULL;
}

static uint64_t run(const char* name, uint64_t iters, uint64_t mode, int kick, int busy)
{
    pthread_t k = (pthread_t)0, s[32];
    int ns = 0;
    atomic_store(&stop, 0);
    atomic_store(&signals, 0);
    target = pthread_self();
    if (kick)
        pthread_create(&k, NULL, kicker, NULL);
    if (busy) {
        long n = sysconf(_SC_NPROCESSORS_ONLN) * 2;
        ns = n > 32 ? 32 : (int)n;
        for (int i = 0; i < ns; i++)
            pthread_create(&s[i], NULL, spinner, (void*)(uintptr_t)(i + 1));
    }
    uint64_t t0 = now_ns();
    uint64_t seen[2] = {0, 0};
    uint64_t diffs = m0_x18_spin(MAGIC, iters, mode, seen);
    uint64_t dt = now_ns() - t0;
    atomic_store(&stop, 1);
    if (kick)
        pthread_join(k, NULL);
    for (int i = 0; i < ns; i++)
        pthread_join(s[i], NULL);
    printf("m0.preg.%s=%llu changes in %llu iterations, %llu ms", name, (unsigned long long)diffs,
           (unsigned long long)iters, (unsigned long long)(dt / 1000000));
    if (kick)
        printf(", %lu signals", (unsigned long)atomic_load(&signals));
    if (busy)
        printf(", %d busy threads", ns);
    if (diffs)
        printf("; %llu of them zero, last value %#llx", (unsigned long long)seen[1], (unsigned long long)seen[0]);
    printf("\n");
    fflush(stdout);
    return diffs;
}

int m0_probe_x18(int argc, char** argv)
{
    uint64_t iters = 1000000000ull;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--iters") && i + 1 < argc)
            iters = strtoull(argv[++i], NULL, 0);
        else {
            fprintf(stderr, "preg: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    signal(SIGUSR1, on_signal);
#ifdef __APPLE__
    printf("m0.preg.host=darwin\n");
#else
    printf("m0.preg.host=linux\n");
#endif
    uint64_t total = 0;
    total += run("spin", iters, 0, 0, 0);
    total += run("spin_busy", iters, 0, 0, 1);
    total += run("syscalls", iters / 100, 1, 0, 0);
    /* Linux's sched_yield behind 2 x ncpu busy threads takes ~0.1-0.3 ms. */
    total += run("yields", iters / 30000, 2, 0, 1);
    total += run("signals", iters, 0, 1, 0);
    printf("m0.preg.preserved=%s\n", total == 0 ? "yes" : "no");
    /* A fact, not a requirement: the exit status is 0 either way. */
    return 0;
}

#ifdef M0_X18_MAIN
int main(int argc, char** argv)
{
    return m0_probe_x18(argc - 1, argv + 1);
}
#endif
