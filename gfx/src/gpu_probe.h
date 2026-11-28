// SPDX-License-Identifier: GPL-2.0-or-later
//
// The GPU probe of Apple hosts (gfx/README.md, The GPU gate): a context of
// the library's own on the renderer's EGL display (ANGLE on Metal), current
// on a thread of its own, with a reset notification (made again each second
// until it could be). It waits for the GPU
// once the gate is closed (a clear and glFinish: ANGLE has one Metal command
// queue per display, so its buffer completes after every buffer committed
// before it) and checks the GPU context each second and after each close
// and open (glGetGraphicsResetStatusEXT; a lost context records
// GL_CONTEXT_LOST). A loss is for the process: ANGLE cannot restore a Metal
// device.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

namespace van::gfx::probe {

using Clock = std::chrono::steady_clock;

// Starts the probe's thread (once per process): `lost` runs once, on that
// thread, with the reason, when the context is found lost. false when ANGLE
// lacks what it needs (logged).
bool start(std::function<void(const std::string&)> lost);
// The renderer's display, from a render thread that has one current (the
// first one counts; cheap once known)
void see_current_display();
// Waits for the GPU to finish what was committed, at most until deadline
enum class Drain {
    Done,       // it did
    Nothing,    // nothing rendered yet (no display seen), or the probe stops
    NoContext,  // the probe has no context on the display (yet): not waited for
    Timeout,    // the deadline came first
};
Drain drain(Clock::time_point deadline);
// The probe has its context on the renderer's display (made once a render
// thread showed the display, tried again each second until it is)
bool has_context();
// A check of the context soon (asynchronous)
void check();
// Lost: the reason in *reason
bool lost(std::string* reason);
uint64_t checks();
// Ends the thread, waiting at most `timeout` (then it is left to end)
void stop(std::chrono::milliseconds timeout);

}  // namespace van::gfx::probe
