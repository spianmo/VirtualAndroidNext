// SPDX-License-Identifier: GPL-2.0-or-later
//
// The surface present path (present_surface.h), ported from the author's
// earlier VirtualAndroid libva_gfx (va_gfx_present_gl.cpp): gfxstream calls
// the post hook (gfx/patches/apple/0002-post-texture-hook.patch) on the
// posting thread with its FrameBuffer lock held and its pbuffer helper
// context current, naming the posted color buffer's texture as ANGLE knows
// it. The hook blits that texture into an IOSurface-backed ANGLE pbuffer
// (EGL_ANGLE_iosurface_client_buffer) with ANGLE's own calls on the context
// that is current, waits for the GPU, and records the surface for the frame
// thread: no glReadPixels, no CPU copy. Every GL binding it changes is
// restored, so the translator's state cache stays right.
#include "present_surface.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <dlfcn.h>

#include <cstring>
#include <mutex>
#include <string>

#include "frame_pacing.h"
#include "services.h"

extern "C" {
typedef void (*gfxstream_post_texture_hook_t)(void* ctx, uint32_t display_id, uint32_t global_tex, uint32_t width,
                                              uint32_t height);
void gfxstream_set_post_texture_hook(gfxstream_post_texture_hook_t hook, void* ctx);
}

namespace van::gfx::surfaces {
namespace {

typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLSurface;
typedef void* EGLClientBuffer;
typedef int32_t EGLint;
typedef unsigned int EGLenum;
typedef unsigned int EGLBoolean;
typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned int GLbitfield;
typedef unsigned char GLboolean;

constexpr EGLint EGL_NONE = 0x3038;
constexpr EGLint EGL_RED_SIZE = 0x3024, EGL_GREEN_SIZE = 0x3023, EGL_BLUE_SIZE = 0x3022, EGL_ALPHA_SIZE = 0x3021,
                 EGL_SURFACE_TYPE = 0x3033, EGL_PBUFFER_BIT = 0x0001, EGL_BIND_TO_TEXTURE_RGBA = 0x303A,
                 EGL_WIDTH = 0x3057, EGL_HEIGHT = 0x3056, EGL_TEXTURE_TARGET = 0x3081, EGL_TEXTURE_FORMAT = 0x3080,
                 EGL_TEXTURE_RGBA = 0x305E, EGL_TEXTURE_2D = 0x305F, EGL_BACK_BUFFER = 0x3084,
                 EGL_EXTENSIONS = 0x3055, EGL_RENDERABLE_TYPE = 0x3040, EGL_OPENGL_ES2_BIT = 0x0004;
constexpr EGLint EGL_IOSURFACE_ANGLE = 0x3454, EGL_IOSURFACE_PLANE_ANGLE = 0x345A,
                 EGL_TEXTURE_RECTANGLE_ANGLE = 0x345B, EGL_TEXTURE_TYPE_ANGLE = 0x345C,
                 EGL_TEXTURE_INTERNAL_FORMAT_ANGLE = 0x345D, EGL_BIND_TO_TEXTURE_TARGET_ANGLE = 0x348D;
constexpr GLenum GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE_RECTANGLE_ANGLE = 0x84F5, GL_TEXTURE_BINDING_2D = 0x8069,
                 GL_TEXTURE_BINDING_RECTANGLE_ANGLE = 0x84F6, GL_READ_FRAMEBUFFER = 0x8CA8,
                 GL_DRAW_FRAMEBUFFER = 0x8CA9, GL_READ_FRAMEBUFFER_BINDING = 0x8CAA,
                 GL_DRAW_FRAMEBUFFER_BINDING = 0x8CA6, GL_COLOR_ATTACHMENT0 = 0x8CE0,
                 GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_SCISSOR_TEST = 0x0C11, GL_COLOR_BUFFER_BIT = 0x4000,
                 GL_NEAREST = 0x2600, GL_BGRA_EXT = 0x80E1, GL_UNSIGNED_BYTE = 0x1401;
constexpr uint32_t kPixelFormatBGRA = 0x42475241;  // 'BGRA'

struct Angle {
    EGLDisplay (*GetCurrentDisplay)();
    const char* (*QueryString)(EGLDisplay, EGLint);
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);
    EGLBoolean (*GetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint*);
    EGLSurface (*CreatePbufferFromClientBuffer)(EGLDisplay, EGLenum, EGLClientBuffer, EGLConfig, const EGLint*);
    EGLBoolean (*BindTexImage)(EGLDisplay, EGLSurface, EGLint);
    EGLBoolean (*ReleaseTexImage)(EGLDisplay, EGLSurface, EGLint);
    EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
    void (*GenTextures)(GLsizei, GLuint*);
    void (*DeleteTextures)(GLsizei, const GLuint*);
    void (*BindTexture)(GLenum, GLuint);
    void (*GenFramebuffers)(GLsizei, GLuint*);
    void (*DeleteFramebuffers)(GLsizei, const GLuint*);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum (*CheckFramebufferStatus)(GLenum);
    void (*BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    void (*GetIntegerv)(GLenum, GLint*);
    GLboolean (*IsEnabled)(GLenum);
    void (*Enable)(GLenum);
    void (*Disable)(GLenum);
    void (*Finish)();
};

// One surface of the ring and the ANGLE objects that render into it
struct Slot {
    IOSurfaceRef surface = nullptr;
    EGLSurface pbuffer = nullptr;
    GLuint tex = 0;
    GLuint fbo = 0;
};

struct State {
    std::mutex mu;  // the hook (posting threads) and latest() (the frame thread)
    Angle f{};
    bool failed = false;
    EGLDisplay display = nullptr;
    EGLConfig config = nullptr;
    GLenum target = GL_TEXTURE_2D;
    GLuint read_fbo = 0;
    uint32_t width = 0, height = 0;
    Slot slots[kSurfaceCount];
    unsigned latest = kSurfaceCount;  // none yet
    uint64_t frames = 0;              // posts that reached a surface
};

// Leaked: posting threads may call the hook while the process exits
State& state()
{
    static State* s = new State;
    return *s;
}

template <typename T>
bool resolve(void* lib, T* out, const char* name)
{
    *out = reinterpret_cast<T>(dlsym(lib, name));
    if (!*out) gfx_log(VAN_GFX_LOG_ERROR, "surfaces: ANGLE has no %s", name);
    return *out != nullptr;
}

}  // namespace

// ANGLE's libGLESv2.dylib, which gfxstream loaded from the directory of
// the image that holds it (gfx/patches/apple/0001-angle-next-to-the-renderer.patch)
void* angle_library()
{
    Dl_info info{};
    std::string path = "libGLESv2.dylib";
    if (dladdr(reinterpret_cast<const void*>(&gfxstream_set_post_texture_hook), &info) && info.dli_fname) {
        const std::string self = info.dli_fname;
        const size_t slash = self.rfind('/');
        if (slash != std::string::npos) path = self.substr(0, slash + 1) + path;
    }
    void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
    if (!lib) lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) gfx_log(VAN_GFX_LOG_ERROR, "surfaces: cannot load %s: %s", path.c_str(), dlerror());
    return lib;
}

namespace {

bool resolve_all(Angle& f)
{
    void* lib = angle_library();
    if (!lib) return false;
    bool ok = true;
    ok &= resolve(lib, &f.GetCurrentDisplay, "EGL_GetCurrentDisplay");
    ok &= resolve(lib, &f.QueryString, "EGL_QueryString");
    ok &= resolve(lib, &f.ChooseConfig, "EGL_ChooseConfig");
    ok &= resolve(lib, &f.GetConfigAttrib, "EGL_GetConfigAttrib");
    ok &= resolve(lib, &f.CreatePbufferFromClientBuffer, "EGL_CreatePbufferFromClientBuffer");
    ok &= resolve(lib, &f.BindTexImage, "EGL_BindTexImage");
    ok &= resolve(lib, &f.ReleaseTexImage, "EGL_ReleaseTexImage");
    ok &= resolve(lib, &f.DestroySurface, "EGL_DestroySurface");
    ok &= resolve(lib, &f.GenTextures, "glGenTextures");
    ok &= resolve(lib, &f.DeleteTextures, "glDeleteTextures");
    ok &= resolve(lib, &f.BindTexture, "glBindTexture");
    ok &= resolve(lib, &f.GenFramebuffers, "glGenFramebuffers");
    ok &= resolve(lib, &f.DeleteFramebuffers, "glDeleteFramebuffers");
    ok &= resolve(lib, &f.BindFramebuffer, "glBindFramebuffer");
    ok &= resolve(lib, &f.FramebufferTexture2D, "glFramebufferTexture2D");
    ok &= resolve(lib, &f.CheckFramebufferStatus, "glCheckFramebufferStatus");
    ok &= resolve(lib, &f.BlitFramebuffer, "glBlitFramebuffer");
    ok &= resolve(lib, &f.GetIntegerv, "glGetIntegerv");
    ok &= resolve(lib, &f.IsEnabled, "glIsEnabled");
    ok &= resolve(lib, &f.Enable, "glEnable");
    ok &= resolve(lib, &f.Disable, "glDisable");
    ok &= resolve(lib, &f.Finish, "glFinish");
    return ok;
}

// A pbuffer config the IOSurface can be bound to as an RGBA texture; the
// texture target ANGLE binds it as (2D on Metal, rectangle on desktop GL)
bool ensure_config(State& s, EGLDisplay dpy)
{
    if (s.config) return true;
    const char* exts = s.f.QueryString(dpy, EGL_EXTENSIONS);
    if (!exts || !std::strstr(exts, "EGL_ANGLE_iosurface_client_buffer")) {
        gfx_log(VAN_GFX_LOG_ERROR, "surfaces: EGL_ANGLE_iosurface_client_buffer is not offered");
        return false;
    }
    const EGLint attribs[] = {EGL_RED_SIZE,       8, EGL_GREEN_SIZE,          8,
                              EGL_BLUE_SIZE,      8, EGL_ALPHA_SIZE,          8,
                              EGL_SURFACE_TYPE,   EGL_PBUFFER_BIT, EGL_BIND_TO_TEXTURE_RGBA, 1,
                              EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    EGLint n = 0;
    if (!s.f.ChooseConfig(dpy, attribs, &s.config, 1, &n) || n < 1) {
        gfx_log(VAN_GFX_LOG_ERROR, "surfaces: no pbuffer config bindable to an RGBA texture");
        s.config = nullptr;
        return false;
    }
    EGLint target = EGL_TEXTURE_2D;
    s.f.GetConfigAttrib(dpy, s.config, EGL_BIND_TO_TEXTURE_TARGET_ANGLE, &target);
    s.target = target == EGL_TEXTURE_RECTANGLE_ANGLE ? GL_TEXTURE_RECTANGLE_ANGLE : GL_TEXTURE_2D;
    gfx_log(VAN_GFX_LOG_INFO, "surfaces: IOSurface present on (texture target %s)",
            s.target == GL_TEXTURE_2D ? "2D" : "rectangle");
    return true;
}

void release_slot(State& s, Slot& slot)
{
    if (slot.fbo) s.f.DeleteFramebuffers(1, &slot.fbo);
    if (slot.pbuffer) {
        s.f.ReleaseTexImage(s.display, slot.pbuffer, EGL_BACK_BUFFER);
        s.f.DestroySurface(s.display, slot.pbuffer);
    }
    if (slot.tex) s.f.DeleteTextures(1, &slot.tex);
    if (slot.surface) CFRelease(slot.surface);
    slot = Slot{};
}

void put(CFMutableDictionaryRef d, CFStringRef key, int64_t value)
{
    CFNumberRef n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

IOSurfaceRef make_surface(uint32_t w, uint32_t h)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    put(d, kIOSurfaceWidth, w);
    put(d, kIOSurfaceHeight, h);
    put(d, kIOSurfaceBytesPerElement, 4);
    put(d, kIOSurfaceBytesPerRow, static_cast<int64_t>(IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, size_t{w} * 4)));
    put(d, kIOSurfacePixelFormat, kPixelFormatBGRA);
    IOSurfaceRef surface = IOSurfaceCreate(d);
    CFRelease(d);
    return surface;
}

// The surface, its pbuffer, the texture bound to it and its framebuffer
bool make_slot(State& s, Slot& slot)
{
    slot.surface = make_surface(s.width, s.height);
    if (!slot.surface) {
        gfx_log(VAN_GFX_LOG_ERROR, "surfaces: IOSurfaceCreate(%ux%u) failed", s.width, s.height);
        return false;
    }
    const EGLint attribs[] = {EGL_WIDTH,
                              static_cast<EGLint>(s.width),
                              EGL_HEIGHT,
                              static_cast<EGLint>(s.height),
                              EGL_IOSURFACE_PLANE_ANGLE,
                              0,
                              EGL_TEXTURE_TARGET,
                              s.target == GL_TEXTURE_2D ? EGL_TEXTURE_2D : EGL_TEXTURE_RECTANGLE_ANGLE,
                              EGL_TEXTURE_INTERNAL_FORMAT_ANGLE,
                              static_cast<EGLint>(GL_BGRA_EXT),
                              EGL_TEXTURE_FORMAT,
                              EGL_TEXTURE_RGBA,
                              EGL_TEXTURE_TYPE_ANGLE,
                              static_cast<EGLint>(GL_UNSIGNED_BYTE),
                              EGL_NONE};
    slot.pbuffer = s.f.CreatePbufferFromClientBuffer(s.display, EGL_IOSURFACE_ANGLE, slot.surface, s.config, attribs);
    if (!slot.pbuffer) {
        gfx_log(VAN_GFX_LOG_ERROR, "surfaces: eglCreatePbufferFromClientBuffer(IOSurface) failed");
        return false;
    }
    const GLenum binding = s.target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : GL_TEXTURE_BINDING_RECTANGLE_ANGLE;
    GLint previous = 0;
    s.f.GetIntegerv(binding, &previous);
    s.f.GenTextures(1, &slot.tex);
    s.f.BindTexture(s.target, slot.tex);
    const bool bound = s.f.BindTexImage(s.display, slot.pbuffer, EGL_BACK_BUFFER);
    s.f.BindTexture(s.target, static_cast<GLuint>(previous));
    if (!bound) {
        gfx_log(VAN_GFX_LOG_ERROR, "surfaces: eglBindTexImage(IOSurface) failed");
        return false;
    }
    s.f.GenFramebuffers(1, &slot.fbo);
    return true;
}

void post_texture_hook(void*, uint32_t display_id, uint32_t tex, uint32_t width, uint32_t height)
{
    if (display_id != 0 || !tex || !width || !height) return;
    State& s = state();
    std::lock_guard lock(s.mu);
    if (s.failed) return;
    const EGLDisplay dpy = s.f.GetCurrentDisplay();
    if (dpy && s.display && dpy != s.display)
        gfx_log(VAN_GFX_LOG_ERROR, "surfaces: the posting context is on another EGL display");
    if (!dpy || (s.display && dpy != s.display)) {
        s.failed = true;
        return;
    }
    s.display = dpy;
    if (!ensure_config(s, dpy)) {
        s.failed = true;
        return;
    }
    if (width != s.width || height != s.height) {
        for (Slot& slot : s.slots) release_slot(s, slot);
        s.width = width;
        s.height = height;
        s.latest = kSurfaceCount;
    }
    const unsigned i = next_surface(s.latest, kSurfaceCount, [&](unsigned c) {
        return s.slots[c].surface && IOSurfaceIsInUse(s.slots[c].surface);
    });
    Slot& slot = s.slots[i];
    if (!slot.surface && !make_slot(s, slot)) {
        release_slot(s, slot);
        s.failed = true;
        return;
    }

    GLint previous_read = 0, previous_draw = 0;
    s.f.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous_read);
    s.f.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previous_draw);
    const bool scissor = s.f.IsEnabled(GL_SCISSOR_TEST);
    if (!s.read_fbo) s.f.GenFramebuffers(1, &s.read_fbo);
    s.f.BindFramebuffer(GL_READ_FRAMEBUFFER, s.read_fbo);
    s.f.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    s.f.BindFramebuffer(GL_DRAW_FRAMEBUFFER, slot.fbo);
    s.f.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, s.target, slot.tex, 0);
    const bool complete = s.f.CheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
                          s.f.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        if (scissor) s.f.Disable(GL_SCISSOR_TEST);
        // color buffer row 0 is the top of the screen, as IOSurface row 0 is
        s.f.BlitFramebuffer(0, 0, static_cast<GLint>(width), static_cast<GLint>(height), 0, 0,
                            static_cast<GLint>(width), static_cast<GLint>(height), GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (scissor) s.f.Enable(GL_SCISSOR_TEST);
    }
    s.f.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    s.f.BindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(previous_read));
    s.f.BindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(previous_draw));
    if (!complete) {
        gfx_log(VAN_GFX_LOG_ERROR, "surfaces: a framebuffer of the blit is incomplete");
        return;
    }
    // the surface is complete before the frame thread hands it out
    s.f.Finish();
    s.latest = i;
    s.frames++;
}

}  // namespace

bool start()
{
    State& s = state();
    {
        std::lock_guard lock(s.mu);
        if (!s.f.Finish && !resolve_all(s.f)) {
            s.f = Angle{};
            return false;
        }
        s.failed = false;
    }
    gfxstream_set_post_texture_hook(post_texture_hook, nullptr);
    return true;
}

void stop() { gfxstream_set_post_texture_hook(nullptr, nullptr); }

bool latest(uint64_t after, VanGfxSurfaceFrame* out)
{
    State& s = state();
    std::lock_guard lock(s.mu);
    if (s.latest >= kSurfaceCount || s.frames <= after) return false;
    IOSurfaceRef surface = s.slots[s.latest].surface;
    CFRetain(surface);
    *out = VanGfxSurfaceFrame{0, s.width, s.height, s.latest, kSurfaceCount, kPixelFormatBGRA, surface, s.frames};
    return true;
}

void release(const VanGfxSurfaceFrame& frame)
{
    if (frame.surface) CFRelease(frame.surface);
}

}  // namespace van::gfx::surfaces
