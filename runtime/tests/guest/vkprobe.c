// SPDX-License-Identifier: GPL-2.0-or-later
//
// vkprobe: the first Vulkan call an app makes (the loader, libvulkan.so,
// opens the HAL that ro.hardware.vulkan names), bounded: it prints the
// result and the time it took, or HANG after 10 s (exit status 1). A guest
// program (Android, bionic), built with the NDK (runtime/README.md, the
// Android boot test's webview stage):
//
//   <ndk>/toolchains/llvm/prebuilt/<host>/bin/aarch64-linux-android30-clang \
//       -O2 -o vkprobe runtime/tests/guest/vkprobe.c
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

typedef int32_t (*EnumerateInstanceVersion)(uint32_t *);

static volatile int done;
static int32_t result = -9999;
static uint32_t version;

static void *call(void *fn)
{
    result = ((EnumerateInstanceVersion)fn)(&version);
    done = 1;
    return NULL;
}

int main(void)
{
    void *lib = dlopen("libvulkan.so", RTLD_NOW);
    if (!lib) {
        printf("vkprobe: no libvulkan: %s\n", dlerror());
        return 2;
    }
    void *fn = dlsym(lib, "vkEnumerateInstanceVersion");
    if (!fn) {
        printf("vkprobe: no vkEnumerateInstanceVersion\n");
        return 2;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_t t;
    if (pthread_create(&t, NULL, call, fn) != 0) {
        printf("vkprobe: no thread\n");
        return 2;
    }
    for (int i = 0; i < 1000 && !done; i++)
        usleep(10000);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double s = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    if (!done) {
        printf("vkprobe: HANG: vkEnumerateInstanceVersion did not return in %.1f s\n", s);
        fflush(stdout);
        _exit(1);
    }
    printf("vkprobe: vkEnumerateInstanceVersion = %d, version %u.%u.%u, %.3f s\n", (int)result,
           (unsigned)((version >> 22) & 0x7f), (unsigned)((version >> 12) & 0x3ff), (unsigned)(version & 0xfff), s);
    return result == 0 ? 0 : 1;
}
