// SPDX-License-Identifier: GPL-2.0-or-later
//
// The surface present path of Apple hosts (gfx/README.md, Frames): every
// guest post is blitted on the GPU into one of a ring of IOSurfaces
// (gfx/patches/apple/0002-post-texture-hook.patch gives the posted color
// buffer's ANGLE texture on the posting thread); the frame thread then
// hands the latest one to VanGfxConfig.present_surface.
#pragma once

#include <cstdint>

#include "van/gfx/van_gfx.h"

namespace van::gfx::surfaces {

inline constexpr unsigned kSurfaceCount = 3;

// Installs the post hook: false (logged) when ANGLE lacks what it needs.
// Once per process (one renderer); the state is never freed.
bool start();
// Removes the hook (a post in flight still completes)
void stop();
// The surface the latest post was blitted into, when its frame number is
// above `after`; false otherwise. The surface is retained for the caller
// (a post of another size releases the ring's surfaces): release() it
// after present_surface returned.
bool latest(uint64_t after, VanGfxSurfaceFrame* out);
void release(const VanGfxSurfaceFrame& frame);
// ANGLE's libGLESv2.dylib beside the renderer (the gpu probe's too); NULL
// (logged) when it cannot be loaded
void* angle_library();

}  // namespace van::gfx::surfaces
