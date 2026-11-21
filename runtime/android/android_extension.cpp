// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's Android extension ("android", runtime/README.md): the host
// services a stock image needs beside the board's models. It installs the
// AndroidPipe services of services/ (qemud, QemuMiscPipe, clipboard,
// multidisplay) on the board's pipe core, and loads the host renderer
// (libvan_gfx.so, gfx/) with dlopen(), wiring it to the pipe core,
// goldfish_sync and goldfish_address_space (DMA into the area's memory, the
// shared-slots allocator, the renderer's own memory in the area). Linked
// whole into the kernel's host bundle by kernel/scripts/build.sh
// --android-extension.
//
// Options (ext.android.<key>):
//   gfx                  path of libvan_gfx.so; absent or "none": no renderer
//   gfx_features         gfxstream feature overrides (VanGfxConfig.feature_overrides)
//   gfx_log              error, warning (default), info or debug
//   screenshot           write the last posted frame of display 0 to this PNG
//   screenshot_period    seconds between checks for a new frame (default 30)
//   sensors_min_period   fastest sensor report period in ms (default 10)
//
// Host signals: the kernel's host signals (SIGIO, SIGALRM, SIGCHLD,
// SIGSEGV of its own faults) must only reach the kernel's thread. Every
// thread the renderer starts inherits the mask of the thread that starts
// it, so the renderer is created and torn down on a thread with every
// signal blocked, and each of its pipe callbacks and goldfish_sync's
// trigger handler, which run on the kernel's thread, runs with every signal
// blocked as well.
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "van/devices/android_pipe.h"
#include "van/devices/goldfish/address_space.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/goldfish/sync.h"
#include "van/gfx/van_gfx.h"
#include "van/runtime/runtime.h"
#include "van/services/services.h"

namespace {

using van::runtime::Runtime;
namespace gf = van::devices::goldfish;
namespace svc = van::services;

class SignalsBlocked {
public:
    SignalsBlocked()
    {
        sigset_t all;
        sigfillset(&all);
        pthread_sigmask(SIG_SETMASK, &all, &old_);
    }
    ~SignalsBlocked() { pthread_sigmask(SIG_SETMASK, &old_, nullptr); }
    SignalsBlocked(const SignalsBlocked&) = delete;
    SignalsBlocked& operator=(const SignalsBlocked&) = delete;

private:
    sigset_t old_;
};

// ---- the renderer's pipe services, called with every signal blocked ----

struct WrappedService {
    const AndroidPipeFuncs* funcs;
    void* opaque;
};

struct WrappedPipe {
    const AndroidPipeFuncs* funcs;
    void* pipe;
};

WrappedPipe* wp(void* pipe) { return static_cast<WrappedPipe*>(pipe); }

void* w_init(void* hwpipe, void* service_opaque, const char* args)
{
    auto* s = static_cast<WrappedService*>(service_opaque);
    void* p;
    {
        SignalsBlocked blocked;
        p = s->funcs->init(hwpipe, s->opaque, args);
    }
    return p ? new WrappedPipe{s->funcs, p} : nullptr;
}

void w_close(void* pipe)
{
    WrappedPipe* w = wp(pipe);
    {
        SignalsBlocked blocked;
        w->funcs->close(w->pipe);
    }
    delete w;
}

int w_send(void* pipe, const AndroidPipeBuffer* buffers, int count)
{
    SignalsBlocked blocked;
    return wp(pipe)->funcs->sendBuffers(wp(pipe)->pipe, buffers, count);
}

int w_recv(void* pipe, AndroidPipeBuffer* buffers, int count)
{
    SignalsBlocked blocked;
    return wp(pipe)->funcs->recvBuffers(wp(pipe)->pipe, buffers, count);
}

unsigned w_poll(void* pipe)
{
    SignalsBlocked blocked;
    return wp(pipe)->funcs->poll(wp(pipe)->pipe);
}

void w_wake_on(void* pipe, int flags)
{
    SignalsBlocked blocked;
    wp(pipe)->funcs->wakeOn(wp(pipe)->pipe, flags);
}

const AndroidPipeFuncs kWrappedFuncs = {w_init, w_close, w_send, w_recv, w_poll, w_wake_on, nullptr, nullptr};

// ---- state ----

struct Gfx {
    void* handle = nullptr;
    VanGfxInitFn init = nullptr;
    VanGfxRegisterPipeServicesFn register_services = nullptr;
    VanGfxGetInfoFn get_info = nullptr;
    VanGfxReadScreenFn read_screen = nullptr;
    VanGfxTeardownFn teardown = nullptr;
    VanGfxWritePngFn write_png = nullptr;
    bool up = false;
};

struct State {
    Runtime* rt = nullptr;
    std::unique_ptr<svc::Services> services;
    std::string gfx_path;
    std::string gfx_features;
    int gfx_log = VAN_GFX_LOG_WARNING;
    Gfx gfx;
    VanGfxTriggerWaitFn trigger_wait = nullptr;
    uint32_t width = 720;  // display 0
    uint32_t height = 1280;
    std::string screenshot;
    unsigned screenshot_period_s = 30;

    std::mutex mu;
    std::condition_variable cv;
    bool stopping = false;
    std::thread screenshot_thread;
};

State* g = nullptr;

const std::string* option(const Runtime& rt, const char* key)
{
    const auto& opts = rt.config().extension_options;
    auto it = opts.find(std::string("android.") + key);
    return it == opts.end() ? nullptr : &it->second;
}

bool parse_unsigned(const std::string& s, unsigned lo, unsigned hi, unsigned& out)
{
    if (s.empty() || s.size() > 9) return false;
    unsigned v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<unsigned>(c - '0');
    }
    if (v < lo || v > hi) return false;
    out = v;
    return true;
}

// ---- services host ----

void guest_event(void* opaque, VanGuestEvent event)
{
    auto* rt = static_cast<Runtime*>(opaque);
    switch (event) {
    case VAN_GUEST_EVENT_BOOT_PROPERTIES:
        rt->log("android: guest read its boot properties");
        break;
    case VAN_GUEST_EVENT_HEARTBEAT:
        rt->debug("android: guest heartbeat");
        break;
    case VAN_GUEST_EVENT_BOOT_COMPLETED:
        rt->log("android: guest boot completed");
        rt->guest_boot_completed();
        break;
    }
}

// Into one allocation of the area (services/README.md): the area's blocks
// are adjacent host memory, so both ends being backed proves nothing.
bool address_space_write(void* opaque, uint64_t offset, const void* data, size_t len)
{
    auto* rt = static_cast<Runtime*>(opaque);
    gf::GoldfishAddressSpace* as = rt->board().address_space();
    const uint64_t base = van::devices::ranchu::kAddressSpaceAreaBase;
    if (!as || len == 0 || offset > UINT64_MAX - base) return false;
    void* host = as->host_range(base + offset, len);
    if (!host) return false;
    std::memcpy(host, data, len);
    return true;
}

VanServicesHost services_host(Runtime& rt)
{
    VanServicesHost h{};
    h.abi_version = VAN_SERVICES_HOST_ABI_VERSION;
    h.opaque = &rt;
    h.guest_event = guest_event;
    h.address_space_write = address_space_write;
    return h;
}

// ---- renderer host ----

void gfx_add_type(void* opaque, const char* name, void* service_opaque, const AndroidPipeFuncs* funcs)
{
    (void)opaque;
    // Registered once per process and never removed (PipeCore has no removal).
    auto* s = new WrappedService{funcs, service_opaque};
    android_pipe_add_type(name, s, &kWrappedFuncs);
}

void gfx_lock(void* opaque) { static_cast<gf::PipeCore*>(opaque)->lock(); }
void gfx_unlock(void* opaque) { static_cast<gf::PipeCore*>(opaque)->unlock(); }

gf::GoldfishSync* sync_of(void* opaque) { return static_cast<Runtime*>(opaque)->board().sync(); }
uint64_t sync_create_timeline(void* opaque) { return sync_of(opaque)->create_timeline(); }
int sync_create_fence(void* opaque, uint64_t timeline, uint32_t point)
{
    return sync_of(opaque)->create_fence(timeline, point);
}
void sync_timeline_inc(void* opaque, uint64_t timeline, uint32_t count)
{
    sync_of(opaque)->timeline_inc(timeline, count);
}
void sync_destroy_timeline(void* opaque, uint64_t timeline) { sync_of(opaque)->destroy_timeline(timeline); }
void sync_register_trigger_wait(void* opaque, VanGfxTriggerWaitFn fn)
{
    if (!fn) {
        sync_of(opaque)->register_trigger_wait(nullptr);
        return;
    }
    sync_of(opaque)->register_trigger_wait([fn](uint64_t glsync, uint64_t thread, uint64_t timeline) {
        SignalsBlocked blocked;
        fn(glsync, thread, timeline);
    });
}

// goldfish_address_space memory for the renderer: allocator blocks, shared
// slots and its own memory are host memory the guest maps (the engine and
// the ptrace-mode stubs alike): the renderer reads and writes them in place,
// never more than the one allocation that holds [gpa, gpa + size).
void* dma_host_addr(void* opaque, uint64_t gpa, uint64_t size)
{
    gf::GoldfishAddressSpace* as = static_cast<Runtime*>(opaque)->board().address_space();
    return as ? as->host_range(gpa, size) : nullptr;
}

int map_user_memory(void* opaque, uint64_t gpa, void* host, uint64_t size)
{
    gf::GoldfishAddressSpace* as = static_cast<Runtime*>(opaque)->board().address_space();
    return as && as->map_user_memory(gpa, host, size) ? 0 : -1;
}

void unmap_user_memory(void* opaque, uint64_t gpa, uint64_t)
{
    if (gf::GoldfishAddressSpace* as = static_cast<Runtime*>(opaque)->board().address_space()) {
        as->unmap_user_memory(gpa);
    }
}

void gfx_log(void* opaque, int level, const char* message)
{
    auto* rt = static_cast<Runtime*>(opaque);
    const char* what = level <= VAN_GFX_LOG_ERROR     ? "error"
                       : level == VAN_GFX_LOG_WARNING ? "warning"
                       : level == VAN_GFX_LOG_INFO    ? "info"
                                                      : "debug";
    rt->log("gfx: %s: %s", what, message);
}

template <typename Fn>
bool resolve(void* handle, const char* name, Fn& out, std::string* error)
{
    out = reinterpret_cast<Fn>(dlsym(handle, name));
    if (!out) {
        if (error) *error = std::string("android: ") + name + " is missing from the renderer";
        return false;
    }
    return true;
}

// On a thread with every signal blocked (start_host_thread): the library's
// static constructors and every renderer thread inherit that mask.
bool start_renderer(State& s, std::string* error)
{
    Runtime& rt = *s.rt;
    Gfx& x = s.gfx;
#ifdef __linux__
    // Mesa's llvmpipe JIT resolves the math functions its shaders call
    // (powf, exp2f, ...) with dlsym(RTLD_DEFAULT): the C library's libm must
    // be in the process's global scope, which the kernel's link does not
    // put it in (the host bundle carries the libm.a functions it uses).
    if (!dlopen("libm.so.6", RTLD_NOW | RTLD_GLOBAL)) {
        if (error) *error = std::string("android: cannot load libm.so.6: ") + dlerror();
        return false;
    }
#endif
    x.handle = dlopen(s.gfx_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!x.handle) {
        if (error) *error = std::string("android: cannot load ") + s.gfx_path + ": " + dlerror();
        return false;
    }
    if (!resolve(x.handle, "van_gfx_init", x.init, error) ||
        !resolve(x.handle, "van_gfx_register_pipe_services", x.register_services, error) ||
        !resolve(x.handle, "van_gfx_get_info", x.get_info, error) ||
        !resolve(x.handle, "van_gfx_read_screen", x.read_screen, error) ||
        !resolve(x.handle, "van_gfx_teardown", x.teardown, error) ||
        !resolve(x.handle, "van_gfx_write_png", x.write_png, error)) {
        return false;
    }
    const auto& cfg = rt.config();
    VanGfxConfig c{};
    c.struct_size = sizeof(c);
    c.abi_version = VAN_GFX_ABI_VERSION;
    c.display_width = s.width;
    c.display_height = s.height;
    c.display_dpi = cfg.display.density ? cfg.display.density : 320;
    c.refresh_hz = cfg.display.vsync ? cfg.display.vsync : 60;
    c.guest_api_level = static_cast<uint32_t>(cfg.api_level);
    c.feature_overrides = s.gfx_features.empty() ? nullptr : s.gfx_features.c_str();
    gf::PipeCore& core = gf::PipeCore::global();
    c.pipe.opaque = &core;
    c.pipe.add_type = gfx_add_type;
    c.pipe.host_close = android_pipe_host_close;
    c.pipe.host_signal_wake = android_pipe_host_signal_wake;
    c.pipe.lock = gfx_lock;
    c.pipe.unlock = gfx_unlock;
    if (rt.board().sync()) {
        c.sync.opaque = &rt;
        c.sync.create_timeline = sync_create_timeline;
        c.sync.create_fence = sync_create_fence;
        c.sync.timeline_inc = sync_timeline_inc;
        c.sync.destroy_timeline = sync_destroy_timeline;
        c.sync.register_trigger_wait = sync_register_trigger_wait;
    }
    if (rt.board().address_space()) {
        c.dma_host_addr = dma_host_addr;
        c.dma_opaque = &rt;
        c.shared_slots = 1;
        c.map_user_memory = map_user_memory;
        c.unmap_user_memory = unmap_user_memory;
        c.memory_opaque = &rt;
    }
    c.log = gfx_log;
    c.log_opaque = &rt;
    c.min_log_level = s.gfx_log;
    if (x.init(&c) != 0) {
        if (error) *error = "android: the renderer did not start (van_gfx_init)";
        return false;
    }
    if (x.register_services() != 0) {
        if (error) *error = "android: the renderer's pipe services did not register";
        return false;
    }
    VanGfxInfo info{};
    info.struct_size = sizeof(info);
    if (x.get_info(&info) == 0) {
        rt.log("android: renderer %s (%s), GLES %d.%d, display %ux%u at %u dpi, read color buffer DMA %s",
               info.renderer, info.vendor, info.gles_major, info.gles_minor, c.display_width, c.display_height,
               c.display_dpi, info.read_color_buffer_dma ? "on" : "off");
    }
    x.up = true;
    return true;
}

void screenshot_loop(State* s)
{
    std::vector<uint8_t> rgba;
    uint64_t last_sum = 0;
    bool have_last = false;
    std::unique_lock lock(s->mu);
    while (!s->stopping) {
        s->cv.wait_for(lock, std::chrono::seconds(s->screenshot_period_s), [s] { return s->stopping; });
        if (s->stopping) break;
        lock.unlock();
        uint32_t w = 0, h = 0;
        rgba.resize(static_cast<size_t>(s->width) * s->height * 4);
        if (s->gfx.read_screen(rgba.data(), rgba.size(), &w, &h) == 0) {
            uint64_t sum = 1469598103934665603ull;  // FNV-1a over the frame
            for (size_t i = 0; i < static_cast<size_t>(w) * h * 4; i += 61) sum = (sum ^ rgba[i]) * 1099511628211ull;
            if (!have_last || sum != last_sum) {
                const std::string tmp = s->screenshot + ".tmp";
                if (s->gfx.write_png(tmp.c_str(), rgba.data(), w, h, w * 4) == 0 &&
                    std::rename(tmp.c_str(), s->screenshot.c_str()) == 0) {
                    s->rt->log("android: screenshot %s (%ux%u)", s->screenshot.c_str(), w, h);
                }
                last_sum = sum;
                have_last = true;
            }
        }
        lock.lock();
    }
}

// ---- extension ----

bool android_init(Runtime& rt, std::string* error)
{
    g = new State;
    g->rt = &rt;
    if (const auto* v = option(rt, "gfx"); v && *v != "none") g->gfx_path = *v;
    if (const auto* v = option(rt, "gfx_features")) g->gfx_features = *v;
    if (const auto* v = option(rt, "gfx_log")) {
        if (*v == "error") g->gfx_log = VAN_GFX_LOG_ERROR;
        else if (*v == "warning") g->gfx_log = VAN_GFX_LOG_WARNING;
        else if (*v == "info") g->gfx_log = VAN_GFX_LOG_INFO;
        else if (*v == "debug") g->gfx_log = VAN_GFX_LOG_DEBUG;
        else {
            if (error) *error = "android: gfx_log is error, warning, info or debug";
            return false;
        }
    }
    if (const auto* v = option(rt, "screenshot")) g->screenshot = *v;
    if (const auto* v = option(rt, "screenshot_period")) {
        if (!parse_unsigned(*v, 1, 86400, g->screenshot_period_s)) {
            if (error) *error = "android: screenshot_period is 1..86400 seconds";
            return false;
        }
    }
    const auto& cfg = rt.config();
    if (cfg.display.width && cfg.display.height) {
        g->width = cfg.display.width;
        g->height = cfg.display.height;
    }
    svc::Config sc;
    if (const auto* v = option(rt, "sensors_min_period")) {
        unsigned ms = 0;
        if (!parse_unsigned(*v, 1, 10000, ms)) {
            if (error) *error = "android: sensors_min_period is 1..10000 ms";
            return false;
        }
        sc.sensors_min_period_ms = ms;
    }
    // The stock host's list, then the instance's qemud properties (boot.json).
    sc.boot_properties = svc::default_boot_properties();
    for (const auto& [name, value] : cfg.qemud_props) {
        bool replaced = false;
        for (auto& p : sc.boot_properties) {
            if (p.name == name) {
                p.value = value;
                replaced = true;
            }
        }
        if (!replaced) sc.boot_properties.push_back({name, value});
    }
    sc.use_default_boot_properties = false;
    if (cfg.display.density) {
        for (auto& p : sc.boot_properties) {
            if (p.name == "qemu.sf.lcd_density") p.value = std::to_string(cfg.display.density);
        }
    }
    if (auto it = cfg.androidboot.find("androidboot.timezone"); it != cfg.androidboot.end()) {
        sc.timezone = it->second;
    }
    if (auto it = cfg.androidboot.find("androidboot.qemu.camera_protocol_ver"); it != cfg.androidboot.end()) {
        sc.camera_protocol = std::atoi(it->second.c_str());
    }
    if (cfg.display.width && cfg.display.height) {
        sc.primary_display.width = cfg.display.width;
        sc.primary_display.height = cfg.display.height;
        sc.primary_display.dpi = cfg.display.density ? cfg.display.density : sc.primary_display.dpi;
    }
    static VanServicesHost host;  // Services copies it; kept for the process
    host = services_host(rt);
    g->services = std::make_unique<svc::Services>(gf::PipeCore::global(), &host, sc, &rt.loop());
    if (!g->services->install(svc::kTransportVsock | svc::kTransportGoldfishPipe)) {
        if (error) *error = "android: the pipe services did not install";
        return false;
    }
    std::string names;
    for (const auto& n : g->services->installed()) names += (names.empty() ? "" : " ") + n;
    rt.log("android: pipe services %s", names.c_str());
    if (!g->gfx_path.empty()) {
        // The renderer's environment, before any thread reads it (gfx/README.md).
        setenv("ANDROID_EMU_HEADLESS", "1", 0);
        setenv("EGL_PLATFORM", "surfaceless", 0);
    }
    return true;
}

bool android_start(Runtime& rt, std::string* error)
{
    if (g->gfx_path.empty()) {
        rt.log("android: no renderer (ext.android.gfx); the guest's graphics pipes are refused");
        return true;
    }
    bool ok = false;
    std::string why;
    van::runtime::start_host_thread([&] { ok = start_renderer(*g, &why); }).join();
    if (!ok) {
        if (error) *error = why;
        return false;
    }
    if (!g->screenshot.empty()) g->screenshot_thread = van::runtime::start_host_thread([] { screenshot_loop(g); });
    return true;
}

void android_stop(Runtime& rt)
{
    if (!g) return;
    if (g->screenshot_thread.joinable()) {
        {
            std::lock_guard lock(g->mu);
            g->stopping = true;
        }
        g->cv.notify_all();
        g->screenshot_thread.join();
    }
    if (g->gfx.up) {
        // On a thread with every signal blocked: the renderer may start
        // threads to stop itself (gfx/README.md), which inherit that mask.
        int rc = 0;
        van::runtime::start_host_thread([&] { rc = g->gfx.teardown(5000); }).join();
        if (rc != 0) rt.log("android: the renderer did not stop within 5 s");
        g->gfx.up = false;
    }
    // The services stay: the board, destroyed after the extensions stop,
    // may still hold guest pipes on them (services/README.md).
    (void)g->services.release();
}

const van::runtime::Extension kAndroid = {"android", android_init, android_start, android_stop};
const van::runtime::Extension* const kList[] = {&kAndroid, nullptr};

}  // namespace

extern "C" const van::runtime::Extension* const* van_runtime_extensions(void) { return kList; }
