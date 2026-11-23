// SPDX-License-Identifier: GPL-2.0-or-later
//
// A stand-in for libvan_gfx (gfx/include/van/gfx/van_gfx.h) for the Android
// extension's unit test: it keeps the VanGfxConfig the extension passes and
// records the host signal masks of the threads it would start, as the real
// renderer starts threads in van_gfx_init() and van_gfx_teardown().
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
    FakeGfxMask init_caller, init_thread;          // van_gfx_init() and a thread it starts
    FakeGfxMask teardown_caller, teardown_thread;  // van_gfx_teardown() and a thread it starts
};

// The library's state (dlsym "van_fake_gfx_state").
typedef FakeGfxState* (*FakeGfxStateFn)(void);
