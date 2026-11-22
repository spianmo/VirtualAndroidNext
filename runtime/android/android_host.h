// SPDX-License-Identifier: GPL-2.0-or-later
//
// What an embedder of the Android extension (the in-process guest of
// van/vm.h) gets from it beyond the option file: the frames, the guest's
// clipboard and its boot, and the host side of the clipboard and the
// screen. The extension keeps the renderer for the life of the process
// (gfx/: one renderer per process), across guest reboots and boots in the
// same process; the rest is per run (runtime/README.md, Android
// extension).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "van/gfx/van_gfx.h"

namespace van::runtime::android {

struct Embedder {
    void* opaque = nullptr;
    // Apple hosts: the surface of the last post (VanGfxConfig.present_surface)
    void (*surface)(void* opaque, const VanGfxSurfaceFrame* frame) = nullptr;
    // other hosts: the last post read back (VanGfxConfig.present)
    void (*frame)(void* opaque, const VanGfxFrame* frame) = nullptr;
    // the guest copied text (UTF-8); on the pipe services' thread with the
    // pipe lock held: never call back into the extension from it
    void (*clipboard)(void* opaque, const char* utf8, size_t len) = nullptr;
    // QemuMiscPipe reported the guest's boot completed
    void (*boot_completed)(void* opaque) = nullptr;
};

// Before the first run of the process (the renderer is created then, with
// the frame callbacks it needs); null: none. The pointer is kept.
void set_embedder(const Embedder* embedder);

// The host clipboard changed: to the guest's clipboard service, and to
// every later run's (any thread but the embedder's callbacks)
void clipboard_to_guest(std::string_view utf8);
// The guest's clipboard monitor is connected and has read every host text
// sent to it (it sets the guest's clip right after); false without a run
bool clipboard_delivered();
// van_gfx_read_screen() of the process's renderer; -1 without one
int read_screen(uint8_t* rgba, size_t size, uint32_t* width, uint32_t* height);
// The renderer's strings ("" without one)
std::string renderer_name();

}  // namespace van::runtime::android
