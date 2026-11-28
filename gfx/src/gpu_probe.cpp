// SPDX-License-Identifier: GPL-2.0-or-later
//
// The GPU probe of Apple hosts (gpu_probe.h): ANGLE's own EGL and GLES
// calls on a 1x1 pbuffer context of the renderer's display, current on the
// probe's thread for its life.
#include "gpu_probe.h"

#include <dlfcn.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

#include "present_surface.h"
#include "services.h"

namespace van::gfx::probe {
namespace {

typedef void* EGLDisplay;
typedef void* EGLConfig;
typedef void* EGLSurface;
typedef void* EGLContext;
typedef int32_t EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef float GLfloat;

constexpr EGLint EGL_NONE = 0x3038, EGL_RED_SIZE = 0x3024, EGL_GREEN_SIZE = 0x3023, EGL_BLUE_SIZE = 0x3022,
                 EGL_ALPHA_SIZE = 0x3021, EGL_SURFACE_TYPE = 0x3033, EGL_PBUFFER_BIT = 0x0001,
                 EGL_RENDERABLE_TYPE = 0x3040, EGL_OPENGL_ES2_BIT = 0x0004, EGL_WIDTH = 0x3057,
                 EGL_HEIGHT = 0x3056, EGL_CONTEXT_CLIENT_VERSION = 0x3098,
                 // EGL 1.5: a lost context reports its reset (glGetGraphicsResetStatusEXT)
                 EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY = 0x31BD, EGL_LOSE_CONTEXT_ON_RESET = 0x31BF;
constexpr GLenum GL_COLOR_BUFFER_BIT = 0x4000, GL_NO_ERROR = 0, GL_CONTEXT_LOST = 0x0507,
                 GL_GUILTY_CONTEXT_RESET = 0x8253, GL_INNOCENT_CONTEXT_RESET = 0x8254,
                 GL_UNKNOWN_CONTEXT_RESET = 0x8255;

struct Fns {
    EGLDisplay (*GetCurrentDisplay)();
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint*, EGLConfig*, EGLint, EGLint*);
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint*);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint*);
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext);
    EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
    EGLint (*EglGetError)();
    void (*ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    void (*Clear)(GLbitfield);
    void (*Finish)();
    GLenum (*GlGetError)();
    GLenum (*GetGraphicsResetStatus)();
};

struct State {
    std::mutex mu;
    std::condition_variable cv;
    Fns f{};  // set before the thread and the gate start, then read only
    std::atomic<EGLDisplay> display{nullptr};
    bool started = false;
    bool stopping = false;
    bool exited = false;
    // GPU checks (a clear and glFinish, then the status) asked for, done,
    // and done with the context (its glFinish ran)
    uint64_t requested = 0;
    uint64_t done = 0;
    uint64_t finished = 0;
    std::atomic<bool> context{false};
    bool lost = false;
    std::string reason;
    std::atomic<uint64_t> checks{0};
    std::function<void(const std::string&)> on_lost;
    std::thread thread;
};

// Leaked: render threads may call see_current_display() while the process exits
State& state()
{
    static State* s = new State;
    return *s;
}

template <typename T>
bool resolve(void* lib, T* out, const char* name)
{
    *out = reinterpret_cast<T>(dlsym(lib, name));
    if (!*out) gfx_log(VAN_GFX_LOG_ERROR, "gpu probe: ANGLE has no %s", name);
    return *out != nullptr;
}

bool resolve_all(Fns& f)
{
    void* lib = surfaces::angle_library();
    if (!lib) return false;
    bool ok = true;
    ok &= resolve(lib, &f.GetCurrentDisplay, "EGL_GetCurrentDisplay");
    ok &= resolve(lib, &f.ChooseConfig, "EGL_ChooseConfig");
    ok &= resolve(lib, &f.CreatePbufferSurface, "EGL_CreatePbufferSurface");
    ok &= resolve(lib, &f.CreateContext, "EGL_CreateContext");
    ok &= resolve(lib, &f.MakeCurrent, "EGL_MakeCurrent");
    ok &= resolve(lib, &f.DestroyContext, "EGL_DestroyContext");
    ok &= resolve(lib, &f.DestroySurface, "EGL_DestroySurface");
    ok &= resolve(lib, &f.EglGetError, "EGL_GetError");
    ok &= resolve(lib, &f.ClearColor, "glClearColor");
    ok &= resolve(lib, &f.Clear, "glClear");
    ok &= resolve(lib, &f.Finish, "glFinish");
    ok &= resolve(lib, &f.GlGetError, "glGetError");
    ok &= resolve(lib, &f.GetGraphicsResetStatus, "GL_GetGraphicsResetStatusEXT");
    return ok;
}

struct Context {
    EGLDisplay display = nullptr;
    EGLSurface surface = nullptr;
    EGLContext context = nullptr;
};

void destroy(const Fns& f, Context& c)
{
    if (c.context) f.MakeCurrent(c.display, nullptr, nullptr, nullptr);
    if (c.context) f.DestroyContext(c.display, c.context);
    if (c.surface) f.DestroySurface(c.display, c.surface);
    c = Context{};
}

// A 1x1 pbuffer context on the display, current on this thread (a failure
// logged unless quiet)
bool make_context(const Fns& f, EGLDisplay display, Context& c, bool quiet)
{
    const EGLint config_attribs[] = {EGL_RED_SIZE,     8, EGL_GREEN_SIZE,      8,
                                     EGL_BLUE_SIZE,    8, EGL_ALPHA_SIZE,      8,
                                     EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                                     EGL_NONE};
    EGLConfig config = nullptr;
    EGLint n = 0;
    if (!f.ChooseConfig(display, config_attribs, &config, 1, &n) || n < 1) {
        const EGLint e = f.EglGetError();
        if (!quiet) gfx_log(VAN_GFX_LOG_ERROR, "gpu probe: no pbuffer config (EGL error 0x%x)", e);
        return false;
    }
    c.display = display;
    const EGLint pbuffer[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    c.surface = f.CreatePbufferSurface(display, config, pbuffer);
    const EGLint robust[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY,
                             EGL_LOSE_CONTEXT_ON_RESET, EGL_NONE};
    c.context = f.CreateContext(display, config, nullptr, robust);
    bool notified = true;
    if (!c.context) {
        // without the reset notification a lost context still records
        // GL_CONTEXT_LOST once its status was asked for
        const EGLint plain[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
        c.context = f.CreateContext(display, config, nullptr, plain);
        notified = false;
    }
    if (!c.surface || !c.context || !f.MakeCurrent(display, c.surface, c.surface, c.context)) {
        const EGLint e = f.EglGetError();
        if (!quiet)
            gfx_log(VAN_GFX_LOG_ERROR,
                    "gpu probe: no context on the renderer's display (EGL error 0x%x): the closes do not wait for "
                    "the GPU and no lost context is found until it can be made (tried each second)",
                    e);
        destroy(f, c);
        return false;
    }
    gfx_log(VAN_GFX_LOG_INFO, "gpu probe: a context on the renderer's display (reset notification %s)",
            notified ? "on" : "off");
    return true;
}

// The context's reset status: true with the reason when it was lost
bool context_lost(const Fns& f, std::string* reason)
{
    const GLenum status = f.GetGraphicsResetStatus();
    GLenum error = GL_NO_ERROR;
    // the oldest errors first; a lost context records GL_CONTEXT_LOST
    for (int i = 0; i < 8; i++) {
        const GLenum e = f.GlGetError();
        if (e == GL_NO_ERROR) break;
        if (error != GL_CONTEXT_LOST) error = e;
    }
    char why[160];
    if (status != GL_NO_ERROR) {
        const char* kind = status == GL_GUILTY_CONTEXT_RESET     ? "guilty"
                           : status == GL_INNOCENT_CONTEXT_RESET ? "innocent"
                           : status == GL_UNKNOWN_CONTEXT_RESET  ? "unknown"
                                                                 : "other";
        std::snprintf(why, sizeof(why), "the probe's context reports a reset: glGetGraphicsResetStatusEXT 0x%04x (%s)",
                      status, kind);
        *reason = why;
        return true;
    }
    if (error == GL_CONTEXT_LOST) {
        *reason = "the probe's context reports GL_CONTEXT_LOST";
        return true;
    }
    return false;
}

void run(State& s)
{
    Context c;
    // the context's tries: the next one (each second after a failure)
    uint64_t tries = 0;
    Clock::time_point retry_at{};
    std::unique_lock lock(s.mu);
    for (;;) {
        // each second (the status only; a context not made yet tried
        // again), or at once for a GPU check
        s.cv.wait_for(lock, std::chrono::seconds(1), [&s, &c, &retry_at] {
            return s.stopping || s.requested > s.done ||
                   (!c.context && s.display.load() && Clock::now() >= retry_at);
        });
        if (s.stopping) break;
        const uint64_t want = s.requested;
        const bool gpu = want > s.done;
        EGLDisplay display = s.display.load();
        lock.unlock();
        if (!c.context && display && Clock::now() >= retry_at) {
            // the first failure logged, then each minute's
            if (make_context(s.f, display, c, tries % 60 != 0)) {
                if (tries) gfx_log(VAN_GFX_LOG_INFO, "gpu probe: the context made at try %llu",
                                   static_cast<unsigned long long>(tries + 1));
                s.context.store(true);
            } else {
                retry_at = Clock::now() + std::chrono::seconds(1);
            }
            tries++;
        }
        std::string why;
        bool lost = false;
        bool finished = false;
        if (c.context) {
            if (gpu) {
                // a buffer of this context, completed after every buffer
                // committed before it on the display's queue
                s.f.ClearColor(0, 0, 0, 0);
                s.f.Clear(GL_COLOR_BUFFER_BIT);
                s.f.Finish();
                finished = true;
            }
            lost = context_lost(s.f, &why);
            s.checks.fetch_add(1, std::memory_order_relaxed);
        }
        lock.lock();
        if (s.done < want) s.done = want;
        if (finished && s.finished < want) s.finished = want;
        s.cv.notify_all();
        if (lost && !s.lost) {
            s.lost = true;
            s.reason = why;
            const auto on_lost = s.on_lost;
            lock.unlock();
            if (on_lost) on_lost(why);
            lock.lock();
        }
    }
    lock.unlock();
    s.context.store(false);
    destroy(s.f, c);
    lock.lock();
    s.exited = true;
    s.cv.notify_all();
}

}  // namespace

bool start(std::function<void(const std::string&)> lost)
{
    State& s = state();
    std::lock_guard lock(s.mu);
    if (s.started) return true;
    if (!resolve_all(s.f)) {
        s.f = Fns{};
        return false;
    }
    s.on_lost = std::move(lost);
    s.started = true;
    s.thread = std::thread([&s] { run(s); });
    return true;
}

void see_current_display()
{
    State& s = state();
    if (s.display.load(std::memory_order_relaxed) || !s.f.GetCurrentDisplay) return;
    EGLDisplay d = s.f.GetCurrentDisplay();
    if (!d) return;
    EGLDisplay none = nullptr;
    // the worker looks again within a second at the latest
    if (s.display.compare_exchange_strong(none, d)) s.cv.notify_all();
}

Drain drain(Clock::time_point deadline)
{
    State& s = state();
    std::unique_lock lock(s.mu);
    if (!s.started || s.stopping || !s.display.load()) return Drain::Nothing;  // nothing rendered (or no probe)
    const uint64_t mine = ++s.requested;
    s.cv.notify_all();
    if (!s.cv.wait_until(lock, deadline, [&s, mine] { return s.done >= mine || s.stopping; })) return Drain::Timeout;
    if (s.finished >= mine) return Drain::Done;
    return s.stopping ? Drain::Nothing : Drain::NoContext;
}

bool has_context() { return state().context.load(); }

void check()
{
    State& s = state();
    std::lock_guard lock(s.mu);
    if (!s.started || s.stopping) return;
    ++s.requested;
    s.cv.notify_all();
}

bool lost(std::string* reason)
{
    State& s = state();
    std::lock_guard lock(s.mu);
    if (s.lost && reason) *reason = s.reason;
    return s.lost;
}

uint64_t checks() { return state().checks.load(std::memory_order_relaxed); }

void stop(std::chrono::milliseconds timeout)
{
    State& s = state();
    std::unique_lock lock(s.mu);
    if (!s.started || s.stopping) return;
    s.stopping = true;
    s.cv.notify_all();
    const bool ended = s.cv.wait_for(lock, timeout, [&s] { return s.exited; });
    lock.unlock();
    if (ended) {
        s.thread.join();
    } else {
        // inside a glFinish of a GPU that does not answer: left to end
        gfx_log(VAN_GFX_LOG_ERROR, "gpu probe: its thread did not end within %lld ms; leaving it",
                static_cast<long long>(timeout.count()));
        s.thread.detach();
    }
}

}  // namespace van::gfx::probe
