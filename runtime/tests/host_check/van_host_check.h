/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * VanHostCheck.framework (a test target, iOS): the kernel host's checks
 * for an application on a device (tools/spikes/ios-host-check). Each
 * function runs one check in this process, writes its report to standard
 * error and returns its exit status (0: passed).
 */
#ifndef VAN_HOST_CHECK_H
#define VAN_HOST_CHECK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* runtime-kernel-host-darwin: the Darwin platform piece by piece, on the
 * kernel package of tests/kernel_host/make_text.py */
int van_host_check_darwin(const char *text_package);

/* runtime-kernel-host-darwin-image: the whole host on the stand-in image's
 * package; mode NULL or "" (the default checks), "smp", "release", "stop"
 * or "stuck" (which never returns: the process ends with the status);
 * host_page 0 for the system's */
int van_host_check_image(const char *image_package, uint64_t host_page, const char *mode);

/* A kernel package run as van-kernel runs it (cmdline: its command line;
 * vcpus 0 for 1), asked to stop after seconds if it still runs: the
 * kernel's halt status, VAN_KERNEL_HOST_STOPPED, or -1 */
int64_t van_host_check_kernel(const char *package, const char *cmdline, uint64_t vcpus, uint64_t seconds);

#ifdef __cplusplus
}
#endif

#endif
