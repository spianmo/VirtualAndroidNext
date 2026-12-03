// SPDX-License-Identifier: GPL-2.0-or-later
//
// A stand-in for libvan_gfx (gfx/include/van/gfx/van_gfx.h) for the Android
// extension's unit test: it keeps the VanGfxConfig the extension passes and
// records the host signal masks of the threads it would start, as the real
// renderer starts threads in van_gfx_init() and van_gfx_teardown(), and the
// displays van_gfx_set_display() set (refused when refuse_set_display, and
// while open_pipes, the guest connections van_gfx_get_info() reports), and
// the host decoders' pictures van_gfx_update_color_buffer() took, and its
// GPU gate (van_gfx_set_gpu_paused(), van_gfx_set_gpu_lost_callback()).
#pragma once

#include "van/gfx/van_gfx.h"

struct FakeGfxMask {
    bool recorded = false;
    bool sigalrm_blocked = false;
    bool sigio_blocked = false;
    bool sigsegv_blocked = false;
};

struct FakeGfxState {
    VanGfxConfig config{};
    int inits = 0;
    int teardowns = 0;
    int set_displays = 0;  // van_gfx_set_display() calls taken
    uint32_t display_width = 0, display_height = 0, display_dpi = 0;  // the last one's
    bool refuse_set_display = false;
    uint32_t open_pipes = 0;  // van_gfx_get_info()'s opengles_pipes
    FakeGfxMask init_caller, init_thread;          // van_gfx_init() and a thread it starts
    FakeGfxMask teardown_caller, teardown_thread;  // van_gfx_teardown() and a thread it starts
    // van_gfx_update_color_buffer(): calls, the last one's arguments, an
    // FNV-1a of its pixels and its caller's mask
    int updates = 0;
    uint32_t update_handle = 0, update_width = 0, update_height = 0;
    uint64_t update_sum = 0;
    FakeGfxMask update_caller;
    // the GPU gate: van_gfx_set_gpu_paused() calls (the last one's
    // arguments; busy: a close answers VAN_GFX_GPU_E_BUSY), the callback
    // van_gfx_set_gpu_lost_callback() set (the test calls it as the probe
    // would)
    int gpu_calls = 0;
    bool gpu_closed = false;
    uint32_t gpu_timeout_ms = 0;
    bool gpu_busy = false;
    uint64_t gpu_closes = 0;
    VanGfxGpuLostFn gpu_lost = nullptr;
    void* gpu_lost_opaque = nullptr;
    // a renderer without the gate (a host other than Apple's): the state's
    // gate 0, van_gfx_set_gpu_paused() -1 (counted)
    bool no_gate = false;
    // Vulkan: van_gfx_get_info() reports it (device "fake vulkan") when
    // van_gfx_init() was given a library, unless vulkan_fails
    bool vulkan_fails = false;
};

// The library's state (dlsym "van_fake_gfx_state").
typedef FakeGfxState* (*FakeGfxStateFn)(void);
