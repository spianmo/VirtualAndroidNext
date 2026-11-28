// SPDX-License-Identifier: GPL-2.0-or-later
//
// A test library of macOS (never shipped): Metal refuses command buffers as
// iOS refuses those of an application in the background. While a refusal
// is set, a command buffer that is enqueued (ANGLE enqueues each right
// before its commit) is neither enqueued nor committed: nothing of it runs
// on the GPU, its event signals included, and its completed handlers run
// on a queue of the library's with status MTLCommandBufferStatusError and an
// NSError of MTLCommandBufferErrorDomain with the refusal's code
// (MTLCommandBufferErrorNotPermitted 7 is iOS's; another code makes ANGLE
// lose its Metal device). The command buffer classes of the system's Metal
// devices are swizzled once, by van_mtl_refuse_install() or, when
// VAN_MTL_REFUSE names a control file, when the library is loaded
// (DYLD_INSERT_LIBRARIES): while that file exists, its first number is the
// code (default 7), and a file "<code> once" refuses one buffer and is then
// removed. Each refusal and each buffer that really failed on the GPU is a
// line "mtl-refuse: ..." on standard error with the counts so far.
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// MTLCommandBufferError's codes the tests use (Metal's values)
enum { VAN_MTL_ERROR_TIMEOUT = 2, VAN_MTL_ERROR_NOT_PERMITTED = 7 };

// 1 when the command buffer classes are swizzled (also before), 0 if not
int van_mtl_refuse_install(void);
// code 0: no refusal; else every buffer enqueued from now is refused with
// code, or with once only the next one
void van_mtl_refuse_set(long code, int once);
// buffers refused so far, and buffers that failed on the GPU (not refused)
void van_mtl_refuse_counts(uint64_t* refused, uint64_t* failed);

#ifdef __cplusplus
}
#endif
