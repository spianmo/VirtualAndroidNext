// SPDX-License-Identifier: GPL-2.0-or-later
//
// End-to-end protocol test of libvan_gfx without a guest. It loads the
// library with dlopen() as the runtime does, gives it devices' pipe core
// (PipeCore::global() through the AndroidPipe C ABI) and fake goldfish_sync,
// and plays the guest's side of a goldfish pipe: "pipe:<service>\0", then
// the service streams, every call under the pipe lock, AGAIN answered with
// wakeOn() and a bounded wait for the wake. The renderControl, GLESv2 and
// GLESv1 commands are encoded by hand from gfxstream's protocol definitions
// (renderControl.in, gles2.in, gles1.in; checksums off): no guest library is
// involved.
//
// usage: van-gfx-test-protocol --lib <libvan_gfx.so> [--expect-renderer <s>]
//                              [--out <dir>] <case>
// Each case runs in its own process (one renderer per process).
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "check.h"
#include "van/devices/android_pipe.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/gfx/van_gfx.h"
#ifdef __APPLE__
#include "metal_refuse.h"
#endif

extern char** environ;

using namespace std::chrono_literals;
using van::devices::goldfish::PipeCloseReason;
using van::devices::goldfish::PipeConnection;
using van::devices::goldfish::PipeCore;
using van::devices::goldfish::PipeHw;
using van::devices::goldfish::PipeLockGuard;

namespace {

// ---- options and the library ------------------------------------------------------

struct Options {
    std::string lib;
    std::string expect_renderer;
    std::string out_dir = ".";
    std::string self;  // this program, for the cases that run a case in a child
} g_opt;

struct Api {
    VanGfxInitFn init = nullptr;
    VanGfxRegisterPipeServicesFn register_services = nullptr;
    VanGfxGetInfoFn get_info = nullptr;
    VanGfxReadScreenFn read_screen = nullptr;
    VanGfxTeardownFn teardown = nullptr;
    VanGfxWritePngFn write_png = nullptr;
    VanGfxSetDisplayFn set_display = nullptr;
    VanGfxUpdateColorBufferFn update_color_buffer = nullptr;
    // the GPU gate's (optional: the cases that use them require them)
    VanGfxSetGpuPausedFn set_gpu_paused = nullptr;
    VanGfxGetGpuStateFn get_gpu_state = nullptr;
    VanGfxSetGpuLostCallbackFn set_gpu_lost_callback = nullptr;
} g_api;

bool load_api()
{
    void* h = dlopen(g_opt.lib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        std::fprintf(stderr, "dlopen %s: %s\n", g_opt.lib.c_str(), dlerror());
        return false;
    }
    g_api.init = reinterpret_cast<VanGfxInitFn>(dlsym(h, "van_gfx_init"));
    g_api.register_services =
        reinterpret_cast<VanGfxRegisterPipeServicesFn>(dlsym(h, "van_gfx_register_pipe_services"));
    g_api.get_info = reinterpret_cast<VanGfxGetInfoFn>(dlsym(h, "van_gfx_get_info"));
    g_api.read_screen = reinterpret_cast<VanGfxReadScreenFn>(dlsym(h, "van_gfx_read_screen"));
    g_api.teardown = reinterpret_cast<VanGfxTeardownFn>(dlsym(h, "van_gfx_teardown"));
    g_api.write_png = reinterpret_cast<VanGfxWritePngFn>(dlsym(h, "van_gfx_write_png"));
    g_api.set_display = reinterpret_cast<VanGfxSetDisplayFn>(dlsym(h, "van_gfx_set_display"));
    g_api.update_color_buffer =
        reinterpret_cast<VanGfxUpdateColorBufferFn>(dlsym(h, "van_gfx_update_color_buffer"));
    g_api.set_gpu_paused = reinterpret_cast<VanGfxSetGpuPausedFn>(dlsym(h, "van_gfx_set_gpu_paused"));
    g_api.get_gpu_state = reinterpret_cast<VanGfxGetGpuStateFn>(dlsym(h, "van_gfx_get_gpu_state"));
    g_api.set_gpu_lost_callback =
        reinterpret_cast<VanGfxSetGpuLostCallbackFn>(dlsym(h, "van_gfx_set_gpu_lost_callback"));
    if (!g_api.init || !g_api.register_services || !g_api.get_info || !g_api.read_screen ||
        !g_api.teardown || !g_api.write_png || !g_api.set_display || !g_api.update_color_buffer) {
        return false;
    }
    // Nothing but the C API may be exported by libvan_gfx itself (dlsym also
    // searches its dependencies, where gfxstream's symbols live).
    Dl_info self{};
    if (!dladdr(reinterpret_cast<void*>(g_api.init), &self)) return false;
    for (const char* internal : {"_ZN3van3gfx5WakerD1Ev", "_ZN3van3gfx7gfx_logEiPKcz", "initLibrary",
                                 "android_pipe_add_type"}) {
        void* sym = dlsym(h, internal);
        Dl_info where{};
        if (sym && dladdr(sym, &where) && where.dli_fbase == self.dli_fbase) {
            std::fprintf(stderr, "libvan_gfx exports %s\n", internal);
            return false;
        }
    }
    return true;
}

// ---- the board side: pipe core, fake goldfish_sync, frames -----------------------

void core_add_type(void*, const char* name, void* opaque, const AndroidPipeFuncs* funcs)
{
    android_pipe_add_type(name, opaque, funcs);
}
void core_lock(void*) { PipeCore::global().lock(); }
void core_unlock(void*) { PipeCore::global().unlock(); }

struct FakeSync {
    std::mutex mu;
    std::condition_variable cv;
    uint64_t next_timeline = 100;
    std::vector<std::pair<uint64_t, uint32_t>> incs;
    std::atomic<VanGfxTriggerWaitFn> trigger{nullptr};
} g_sync;

uint64_t sync_create_timeline(void*)
{
    std::lock_guard lock(g_sync.mu);
    return ++g_sync.next_timeline;
}
int sync_create_fence(void*, uint64_t, uint32_t) { return -1; }
void sync_timeline_inc(void*, uint64_t timeline, uint32_t count)
{
    {
        std::lock_guard lock(g_sync.mu);
        g_sync.incs.emplace_back(timeline, count);
    }
    g_sync.cv.notify_all();
}
void sync_destroy_timeline(void*, uint64_t) {}
void sync_register_trigger_wait(void*, VanGfxTriggerWaitFn fn) { g_sync.trigger.store(fn); }

struct Frames {
    std::mutex mu;
    std::condition_variable cv;
    uint64_t count = 0;
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> last;
    int with_pipe_lock = 0;
} g_frames;

void on_present(void*, const VanGfxFrame* f)
{
    const bool locked = PipeCore::global().held_by_current_thread();
    {
        std::lock_guard lock(g_frames.mu);
        if (locked) g_frames.with_pipe_lock++;
        g_frames.width = f->width;
        g_frames.height = f->height;
        g_frames.last.resize(size_t{f->width} * f->height * 4);
        for (uint32_t y = 0; y < f->height; y++) {
            std::memcpy(g_frames.last.data() + size_t{y} * f->width * 4,
                        f->rgba + size_t{y} * f->stride, size_t{f->width} * 4);
        }
        g_frames.count = f->frame_number;
    }
    g_frames.cv.notify_all();
}

#ifdef __APPLE__
// The surface present path: the surface of each presented post, its pixels
// as RGBA (row 0 = top) read on the CPU here, never by the library
struct Surfaces {
    std::mutex mu;
    std::condition_variable cv;
    uint64_t frame = 0;
    uint32_t width = 0, height = 0, index = 0, count = 0, format = 0;
    std::vector<uint8_t> rgba;
    int with_pipe_lock = 0;
    std::set<void*> seen;
} g_surfaces;

void on_surface(void*, const VanGfxSurfaceFrame* f)
{
    const bool locked = PipeCore::global().held_by_current_thread();
    auto* s = static_cast<IOSurfaceRef>(f->surface);
    std::vector<uint8_t> rgba(size_t{f->width} * f->height * 4);
    if (IOSurfaceLock(s, kIOSurfaceLockReadOnly, nullptr) == 0) {  // kIOReturnSuccess
        const auto* base = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(s));
        const size_t stride = IOSurfaceGetBytesPerRow(s);
        for (uint32_t y = 0; y < f->height; y++) {
            for (uint32_t x = 0; x < f->width; x++) {
                const uint8_t* p = base + y * stride + size_t{x} * 4;  // B G R A
                uint8_t* q = &rgba[(size_t{y} * f->width + x) * 4];
                q[0] = p[2];
                q[1] = p[1];
                q[2] = p[0];
                q[3] = p[3];
            }
        }
        IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, nullptr);
    }
    {
        std::lock_guard lock(g_surfaces.mu);
        if (locked) g_surfaces.with_pipe_lock++;
        g_surfaces.frame = f->frame_number;
        g_surfaces.width = f->width;
        g_surfaces.height = f->height;
        g_surfaces.index = f->surface_index;
        g_surfaces.count = f->surface_count;
        g_surfaces.format = f->pixel_format;
        g_surfaces.rgba = std::move(rgba);
        g_surfaces.seen.insert(f->surface);
    }
    g_surfaces.cv.notify_all();
}
#endif

// gfxstream's errors of a GL context that answers nothing
std::atomic<int> g_fence_errors{0};
// every line the renderer logged (logged())
struct Logs {
    std::mutex mu;
    std::vector<std::string> lines;
} g_logs;

void on_log(void*, int level, const char* message)
{
    if (std::strstr(message, "Failed to create EGL fence sync")) g_fence_errors.fetch_add(1);
    std::fprintf(stderr, "[van_gfx %d] %s\n", level, message);
    std::lock_guard lock(g_logs.mu);
    g_logs.lines.emplace_back(message);
}

// The renderer's log lines so far that contain |text|.
size_t logged(const char* text)
{
    std::lock_guard lock(g_logs.mu);
    size_t n = 0;
    for (const std::string& line : g_logs.lines) n += line.find(text) != std::string::npos;
    return n;
}

constexpr uint32_t kW = 320;
constexpr uint32_t kH = 480;
constexpr uint32_t kDpi = 240;

// goldfish_address_space memory as the board shows it: one host buffer at
// a guest-physical range of the area. The DMA hook translates into it; the
// renderer must read and write it in place, never past it: the host memory
// after it (kCanary bytes, as the next block of the runtime's area would
// be) is not the guest's to reach.
struct FakeDeviceMemory {
    static constexpr uint64_t kBase = 0x800000000ull + 0x200000;
    static constexpr size_t kSize = 2 * size_t{kW} * kH * 4 + 0x10000;
    static constexpr size_t kCanary = size_t{kW} * kH * 4;
    static constexpr uint8_t kCanaryByte = 0xa5;
    std::vector<uint8_t> bytes = std::vector<uint8_t>(kSize + kCanary, kCanaryByte);
    std::mutex mu;
    std::vector<std::pair<uint64_t, uint64_t>> lookups;  // gpa, size
    int maps = 0;

    bool canary_intact() const
    {
        return std::all_of(bytes.begin() + kSize, bytes.end(), [](uint8_t b) { return b == kCanaryByte; });
    }
} g_devmem;

// A lookup of kProbeGpa first runs the probe (if set) on the thread that
// looks it up: the render thread that decodes the DMA command.
constexpr uint64_t kProbeGpa = FakeDeviceMemory::kBase + 0x1000;
std::atomic<void (*)()> g_dma_probe{nullptr};

void* devmem_host_addr(void*, uint64_t gpa, uint64_t size)
{
    if (gpa == kProbeGpa) {
        if (void (*probe)() = g_dma_probe.load()) probe();
    }
    std::lock_guard lock(g_devmem.mu);
    g_devmem.lookups.emplace_back(gpa, size);
    if (gpa < FakeDeviceMemory::kBase || gpa - FakeDeviceMemory::kBase >= FakeDeviceMemory::kSize ||
        size > FakeDeviceMemory::kSize - (gpa - FakeDeviceMemory::kBase)) {
        return nullptr;
    }
    return g_devmem.bytes.data() + (gpa - FakeDeviceMemory::kBase);
}
int devmem_map_user(void*, uint64_t, void*, uint64_t)
{
    std::lock_guard lock(g_devmem.mu);
    g_devmem.maps++;
    return 0;
}
void devmem_unmap_user(void*, uint64_t, uint64_t) {}

// vulkan_library: VanGfxConfig.vulkan_library (nullptr: none)
int start_renderer(bool shared_slots = false, const char* vulkan_library = nullptr)
{
    VanGfxConfig cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.abi_version = VAN_GFX_ABI_VERSION;
    cfg.display_width = kW;
    cfg.display_height = kH;
    cfg.display_dpi = kDpi;
    cfg.refresh_hz = 60;
    cfg.guest_api_level = 37;
    cfg.pipe = VanGfxPipeHost{nullptr, core_add_type, android_pipe_host_close,
                              android_pipe_host_signal_wake, core_lock, core_unlock};
    cfg.sync = VanGfxSyncHost{nullptr, sync_create_timeline, sync_create_fence, sync_timeline_inc,
                              sync_destroy_timeline, sync_register_trigger_wait};
    cfg.present = on_present;
#ifdef __APPLE__
    cfg.present_surface = on_surface;
#endif
    cfg.log = on_log;
    cfg.min_log_level = VAN_GFX_LOG_INFO;
    if (shared_slots) {
        cfg.dma_host_addr = devmem_host_addr;
        cfg.shared_slots = 1;
        cfg.map_user_memory = devmem_map_user;
        cfg.unmap_user_memory = devmem_unmap_user;
    }
    cfg.vulkan_library = vulkan_library;
    if (g_api.init(&cfg) != 0) return -1;
    return g_api.register_services();
}

VanGfxInfo info()
{
    VanGfxInfo i{};
    i.struct_size = sizeof(i);
    g_api.get_info(&i);
    return i;
}

// ---- the guest side of a goldfish pipe --------------------------------------------

class GuestPipe final : public PipeHw {
public:
    GuestPipe() : PipeHw(PipeCore::global()), conn_(PipeCore::global(), *this) {}
    ~GuestPipe() { close(); }

    // Transport callbacks; the pipe lock is held.
    void signal_wake(unsigned flags) override
    {
        std::lock_guard lock(mu_);
        wakes_ |= flags;
        cv_.notify_all();
    }
    void close_from_host() override
    {
        std::lock_guard lock(mu_);
        host_closed_ = true;
        wakes_ |= PIPE_WAKE_CLOSED;
        cv_.notify_all();
    }

    bool connect(const std::string& service)
    {
        std::string name = "pipe:" + service;
        name.push_back('\0');
        PipeLockGuard guard(core());
        AndroidPipeBuffer b{reinterpret_cast<uint8_t*>(name.data()), name.size()};
        return conn_.send(&b, 1) == static_cast<int>(name.size()) && conn_.service() == service;
    }

    // As the guest driver: page-sized buffers, a short count is retried,
    // AGAIN waits (bounded) for the wake it asked for.
    bool write_all(const void* data, size_t len)
    {
        const auto* p = static_cast<const uint8_t*>(data);
        while (len) {
            AndroidPipeBuffer bufs[64];
            int n = 0;
            for (size_t off = 0; off < len && n < 64; off += 4096, n++) {
                bufs[n] = AndroidPipeBuffer{const_cast<uint8_t*>(p + off), std::min<size_t>(4096, len - off)};
            }
            int r;
            {
                PipeLockGuard guard(core());
                r = conn_.send(bufs, n);
                if (r == PIPE_ERROR_AGAIN) arm(PIPE_WAKE_WRITE);
            }
            if (r > 0) {
                p += r;
                len -= static_cast<size_t>(r);
            } else if (r != PIPE_ERROR_AGAIN || !wait(PIPE_WAKE_WRITE)) {
                std::fprintf(stderr, "write to %s failed (%d)\n", conn_.service().c_str(), r);
                return false;
            }
        }
        return true;
    }

    bool read_all(void* data, size_t len)
    {
        auto* p = static_cast<uint8_t*>(data);
        while (len) {
            AndroidPipeBuffer bufs[64];
            int n = 0;
            for (size_t off = 0; off < len && n < 64; off += 4096, n++) {
                bufs[n] = AndroidPipeBuffer{p + off, std::min<size_t>(4096, len - off)};
            }
            int r;
            {
                PipeLockGuard guard(core());
                r = conn_.recv(bufs, n);
                if (r == PIPE_ERROR_AGAIN) arm(PIPE_WAKE_READ);
            }
            if (r > 0) {
                p += r;
                len -= static_cast<size_t>(r);
            } else if (r != PIPE_ERROR_AGAIN || !wait(PIPE_WAKE_READ)) {
                std::fprintf(stderr, "read from %s failed (%d)\n", conn_.service().c_str(), r);
                return false;
            }
        }
        return true;
    }

    int send_once(const void* data, size_t len)
    {
        PipeLockGuard guard(core());
        AndroidPipeBuffer b{const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), len};
        return conn_.send(&b, 1);
    }

    int recv_once(void* data, size_t len)
    {
        PipeLockGuard guard(core());
        AndroidPipeBuffer b{static_cast<uint8_t*>(data), len};
        return conn_.recv(&b, 1);
    }

    unsigned poll()
    {
        PipeLockGuard guard(core());
        return conn_.poll();
    }

    bool wait_host_closed(std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mu_);
        return cv_.wait_for(lock, timeout, [this] { return host_closed_; });
    }

    void close()
    {
        PipeLockGuard guard(core());
        conn_.close(PipeCloseReason::Graceful);
    }

private:
    // Pipe lock held: clear the flag before asking for it.
    void arm(unsigned flag)
    {
        {
            std::lock_guard lock(mu_);
            wakes_ &= ~flag;
        }
        conn_.wake_on(static_cast<int>(flag));
    }
    bool wait(unsigned flag)
    {
        std::unique_lock lock(mu_);
        const bool ok = cv_.wait_for(lock, 20s, [&] { return (wakes_ & (flag | PIPE_WAKE_CLOSED)) != 0; });
        if (!ok) std::fprintf(stderr, "%s: no wake 0x%x within 20 s\n", conn_.service().c_str(), flag);
        return ok && !(wakes_ & PIPE_WAKE_CLOSED);
    }

    PipeConnection conn_;
    std::mutex mu_;
    std::condition_variable cv_;
    unsigned wakes_ = 0;
    bool host_closed_ = false;
};

// ---- encoder (renderControl / GLESv2 wire format, checksums off) -----------------

class Packet {
public:
    explicit Packet(uint32_t opcode)
    {
        u32(opcode);
        u32(0);  // total size, set by data()
    }
    Packet& u32(uint32_t v) { return raw(&v, 4); }
    Packet& i32(int32_t v) { return raw(&v, 4); }
    Packet& u64(uint64_t v) { return raw(&v, 8); }
    Packet& f32(float v) { return raw(&v, 4); }
    // An input pointer: its size, then the bytes.
    Packet& in(const void* p, uint32_t n)
    {
        u32(n);
        return raw(p, n);
    }
    // An output pointer: only its size; the host writes it back.
    Packet& out(uint32_t n) { return u32(n); }
    // Bytes as they are (an input pointer whose size field is written apart).
    Packet& bytes(const void* p, uint32_t n) { return raw(p, n); }
    const std::vector<uint8_t>& data()
    {
        const uint32_t size = static_cast<uint32_t>(b_.size());
        std::memcpy(b_.data() + 4, &size, 4);
        return b_;
    }

private:
    Packet& raw(const void* p, size_t n)
    {
        const auto* c = static_cast<const uint8_t*>(p);
        b_.insert(b_.end(), c, c + n);
        return *this;
    }
    std::vector<uint8_t> b_;
};

enum : uint32_t {
    OP_rcGetRendererVersion = 10000,
    OP_rcGetEGLVersion = 10001,
    OP_rcGetGLString = 10003,
    OP_rcChooseConfig = 10006,
    OP_rcGetFBParam = 10007,
    OP_rcCreateContext = 10008,
    OP_rcDestroyContext = 10009,
    OP_rcCreateWindowSurface = 10010,
    OP_rcDestroyWindowSurface = 10011,
    OP_rcCreateColorBuffer = 10012,
    OP_rcCloseColorBuffer = 10014,
    OP_rcSetWindowColorBuffer = 10015,
    OP_rcFlushWindowColorBuffer = 10016,
    OP_rcMakeCurrent = 10017,
    OP_rcFBPost = 10018,
    OP_rcReadColorBuffer = 10023,
    OP_rcUpdateColorBuffer = 10024,
    OP_rcCreateSyncKHR = 10029,
    OP_rcClientWaitSyncKHR = 10030,
    OP_rcDestroySyncKHR = 10032,
    OP_rcSetPuid = 10033,
    OP_rcUpdateColorBufferDMA = 10034,
    OP_rcCreateColorBufferDMA = 10035,
    OP_rcReadColorBufferYUV = 10046,
    OP_rcReadColorBufferDMA = 10064,
    OP_rcCompose = 10037,
    OP_rcComposeAsync = 10058,
    OP_rcComposeWithoutPost = 10060,
    OP_glAttachShader = 2049,
    OP_glBindBuffer = 2051,
    OP_glBindFramebuffer = 2052,
    OP_glBindTexture = 2054,
    OP_glBufferData = 2060,
    OP_glCheckFramebufferStatus = 2062,
    OP_glClear = 2063,
    OP_glClearColor = 2064,
    OP_glCompileShader = 2068,
    OP_glCreateProgram = 2073,
    OP_glCreateShader = 2074,
    OP_glDisable = 2086,
    OP_glDrawArrays = 2088,
    OP_glEnable = 2090,
    OP_glFinish = 2092,
    OP_glFlush = 2093,
    OP_glFramebufferTexture2D = 2095,
    OP_glGenBuffers = 2097,
    OP_glGenFramebuffers = 2099,
    OP_glGenTextures = 2101,
    OP_glGetError = 2108,
    OP_glGetProgramiv = 2112,
    OP_glGetProgramInfoLog = 2113,
    OP_glGetShaderiv = 2115,
    OP_glGetShaderInfoLog = 2116,
    OP_glGetUniformLocation = 2124,
    OP_glLinkProgram = 2137,
    OP_glReadPixels = 2140,
    OP_glScissor = 2144,
    OP_glTexImage2D = 2153,
    OP_glUniform1f = 2159,
    OP_glUseProgram = 2178,
    OP_glViewport = 2189,
    OP_glShaderString = 2254,
    OP_glMapBufferRangeDMA = 2459,
    OP_glUnmapBufferDMA = 2460,
};

constexpr uint32_t GL_VENDOR = 0x1F00, GL_RENDERER = 0x1F01, GL_VERSION = 0x1F02,
                   GL_EXTENSIONS = 0x1F03, GL_RGBA = 0x1908, GL_UNSIGNED_BYTE = 0x1401,
                   GL_COLOR_BUFFER_BIT = 0x4000, GL_SCISSOR_TEST = 0x0C11;
constexpr uint32_t FB_WIDTH = 1, FB_HEIGHT = 2, FB_XDPI = 3, FB_FPS = 5;
constexpr uint32_t GLES_API_CM = 1, GLES_API_2 = 2, GLES_API_3_0 = 3;
constexpr uint32_t GL_ARRAY_BUFFER = 0x8892, GL_STATIC_DRAW = 0x88E4, GL_MAP_READ_BIT = 0x1,
                   GL_MAP_WRITE_BIT = 0x2;

// renderControl and GLESv2 over one opengles connection.
class Gl {
public:
    explicit Gl(GuestPipe& pipe) : pipe_(pipe) {}

    void send(Packet& p) { REQUIRE(pipe_.write_all(p.data().data(), p.data().size())); }
    uint32_t u32()
    {
        uint32_t v = 0;
        REQUIRE(pipe_.read_all(&v, 4));
        return v;
    }
    uint64_t u64()
    {
        uint64_t v = 0;
        REQUIRE(pipe_.read_all(&v, 8));
        return v;
    }
    std::vector<uint8_t> bytes(size_t n)
    {
        std::vector<uint8_t> v(n);
        REQUIRE(pipe_.read_all(v.data(), n));
        return v;
    }
    // A command with only 32-bit arguments.
    uint32_t call(uint32_t op, std::initializer_list<uint32_t> args, bool reply)
    {
        Packet p(op);
        for (uint32_t a : args) p.u32(a);
        send(p);
        return reply ? u32() : 0;
    }

    int32_t renderer_version() { return static_cast<int32_t>(call(OP_rcGetRendererVersion, {}, true)); }
    std::string gl_string(uint32_t name)
    {
        constexpr uint32_t kMax = 64 * 1024;
        Packet p(OP_rcGetGLString);
        p.u32(name).out(kMax).i32(static_cast<int32_t>(kMax));
        send(p);
        const std::vector<uint8_t> buf = bytes(kMax);
        const int32_t len = static_cast<int32_t>(u32());
        CHECK(len > 0);
        return std::string(reinterpret_cast<const char*>(buf.data()),
                           strnlen(reinterpret_cast<const char*>(buf.data()), kMax));
    }
    uint32_t choose_config()
    {
        const int32_t attribs[] = {0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8,  // R G B A
                                   0x3033, 0x5,   // EGL_SURFACE_TYPE: WINDOW | PBUFFER
                                   0x3040, 0x4,   // EGL_RENDERABLE_TYPE: ES2
                                   0x3038};       // EGL_NONE
        Packet p(OP_rcChooseConfig);
        p.in(attribs, sizeof(attribs)).u32(sizeof(attribs)).out(4).u32(1);
        send(p);
        const uint32_t config = u32();
        const int32_t n = static_cast<int32_t>(u32());
        return n > 0 ? config : 0xffffffffu;
    }
    std::vector<uint8_t> read_color_buffer(uint32_t cb, uint32_t w, uint32_t h)
    {
        Packet p(OP_rcReadColorBuffer);
        p.u32(cb).u32(0).u32(0).u32(w).u32(h).u32(GL_RGBA).u32(GL_UNSIGNED_BYTE).out(w * h * 4);
        send(p);
        return bytes(size_t{w} * h * 4);
    }
    int32_t update_color_buffer(uint32_t cb, uint32_t w, uint32_t h, const std::vector<uint8_t>& px)
    {
        Packet p(OP_rcUpdateColorBuffer);
        p.u32(cb).u32(0).u32(0).u32(w).u32(h).u32(GL_RGBA).u32(GL_UNSIGNED_BYTE);
        p.in(px.data(), static_cast<uint32_t>(px.size()));
        send(p);
        return static_cast<int32_t>(u32());
    }
    // The DMA forms: the pixels are guest memory at a guest-physical
    // address, never in the stream; pixels_size is the guest's (default:
    // w * h * 4).
    int32_t color_buffer_dma(uint32_t op, uint32_t cb, uint32_t w, uint32_t h, uint64_t gpa,
                             uint32_t pixels_size = 0)
    {
        Packet p(op);
        p.u32(cb).u32(0).u32(0).u32(w).u32(h).u32(GL_RGBA).u32(GL_UNSIGNED_BYTE).u64(gpa);
        p.u32(pixels_size ? pixels_size : w * h * 4);
        send(p);
        return static_cast<int32_t>(u32());
    }
    void clear(float r, float g, float b)
    {
        Packet p(OP_glClearColor);
        p.f32(r).f32(g).f32(b).f32(1.0f);
        send(p);
        call(OP_glClear, {GL_COLOR_BUFFER_BIT}, false);
    }

private:
    GuestPipe& pipe_;
};

uint64_t open_process(GuestPipe& proc)
{
    REQUIRE(proc.connect("GLProcessPipe"));
    const int32_t confirm = 100;
    REQUIRE(proc.write_all(&confirm, 4));
    uint64_t puid = 0;
    REQUIRE(proc.read_all(&puid, 8));
    return puid;
}

void open_gl(GuestPipe& pipe, Gl& gl, uint64_t puid)
{
    REQUIRE(pipe.connect("opengles"));
    const uint32_t client_flags = 0;
    REQUIRE(pipe.write_all(&client_flags, 4));
    Packet p(OP_rcSetPuid);
    p.u64(puid);
    gl.send(p);
}

bool has_token(const std::string& list, const std::string& token)
{
    std::istringstream in(list);
    for (std::string t; in >> t;) {
        if (t == token) return true;
    }
    return false;
}

const uint8_t* px(const std::vector<uint8_t>& img, uint32_t w, uint32_t x, uint32_t y)
{
    return &img[(size_t{y} * w + x) * 4];
}

bool near(const uint8_t* p, int r, int g, int b)
{
    return std::abs(p[0] - r) <= 2 && std::abs(p[1] - g) <= 2 && std::abs(p[2] - b) <= 2 &&
           p[3] == 255;
}

std::string rgba(const uint8_t* p)
{
    char s[48];
    std::snprintf(s, sizeof(s), "(%d,%d,%d,%d)", p[0], p[1], p[2], p[3]);
    return s;
}

// Posts |cb| and waits for the frame of that post.
bool post_and_wait(Gl& gl, uint32_t cb, uint64_t after)
{
    gl.call(OP_rcFBPost, {cb}, false);
    (void)gl.renderer_version();  // round trip: the post has been decoded
    std::unique_lock lock(g_frames.mu);
    return g_frames.cv.wait_for(lock, 10s, [&] { return g_frames.count > after; });
}

std::vector<uint8_t> last_frame()
{
    std::lock_guard lock(g_frames.mu);
    return g_frames.last;
}

void write_png(const std::vector<uint8_t>& img, uint32_t w, uint32_t h, const char* name)
{
    const std::string path = g_opt.out_dir + "/" + name;
    CHECK(g_api.write_png(path.c_str(), img.data(), w, h, w * 4) == 0);
    std::printf("wrote %s\n", path.c_str());
}

// The gralloc-style test image: row 0 (the top) is distinct from the rest.
std::vector<uint8_t> gradient(uint32_t w, uint32_t h)
{
    std::vector<uint8_t> img(size_t{w} * h * 4);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t* p = &img[(size_t{y} * w + x) * 4];
            p[0] = static_cast<uint8_t>(x * 255 / (w - 1));
            p[1] = static_cast<uint8_t>(y * 255 / (h - 1));
            p[2] = y == 0 ? 255 : static_cast<uint8_t>((x ^ y) & 0x7f);
            p[3] = 255;
        }
    }
    return img;
}

// ---- fence lifetime (sync_lifetime) ------------------------------------------------

constexpr uint32_t EGL_SYNC_FENCE_KHR = 0x30F9, EGL_SYNC_NATIVE_FENCE_ANDROID = 0x3144;
constexpr int32_t EGL_CONDITION_SATISFIED_KHR = 0x30F6;
constexpr int32_t EGL_SYNC_FLUSH_COMMANDS_BIT_KHR = 0x1;
constexpr uint32_t GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER = 0x8B31, GL_COMPILE_STATUS = 0x8B81,
                   GL_LINK_STATUS = 0x8B82, GL_TRIANGLES = 0x0004;

// A guest connection (its own render thread) with a GLES 3 context current
// on a window surface of w x h and a fragment shader whose cost is a
// uniform: a draw that keeps the renderer's GPU (llvmpipe: its rasterizer
// threads) busy for as long as the test wants
struct Conn {
    GuestPipe pipe;
    Gl gl{pipe};
    GuestPipe ref;
    uint32_t program = 0;
    int32_t loop = -1;
    uint32_t cb = 0;  // the window surface's color buffer
    uint32_t surf = 0;
};

constexpr char kVertexShader[] =
    "#version 300 es\n"
    "void main() {\n"
    "    vec2 p = vec2(float((gl_VertexID & 1) << 2) - 1.0, float((gl_VertexID & 2) << 1) - 1.0);\n"
    "    gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";
constexpr char kSlowFragmentShader[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform float n;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "    float a = gl_FragCoord.x * 0.001 + gl_FragCoord.y;\n"
    "    for (float i = 0.0; i < n; i += 1.0) a = fract(sin(a) * 43758.5453 + 0.25);\n"
    "    color = vec4(a, 0.5, 0.25, 1.0);\n"
    "}\n";

uint32_t compile_shader(Gl& gl, uint32_t type, const char* source)
{
    const uint32_t shader = gl.call(OP_glCreateShader, {type}, true);
    REQUIRE(shader);
    // with its terminating NUL, as the guest's encoder sends it
    const uint32_t len = static_cast<uint32_t>(std::strlen(source)) + 1;
    Packet p(OP_glShaderString);
    p.u32(shader).in(source, len).i32(static_cast<int32_t>(len));
    gl.send(p);
    gl.call(OP_glCompileShader, {shader}, false);
    Packet q(OP_glGetShaderiv);
    q.u32(shader).u32(GL_COMPILE_STATUS).out(4);
    gl.send(q);
    const uint32_t compiled = gl.u32();
    if (compiled != 1) {
        Packet r(OP_glGetShaderInfoLog);
        r.u32(shader).i32(1024).out(4).out(1024);
        gl.send(r);
        (void)gl.u32();
        const std::vector<uint8_t> log = gl.bytes(1024);
        std::fprintf(stderr, "shader: %.*s\n", 1024, reinterpret_cast<const char*>(log.data()));
    }
    REQUIRE(compiled == 1);
    return shader;
}

std::unique_ptr<Conn> open_conn(uint64_t puid, uint32_t w, uint32_t h)
{
    auto c = std::make_unique<Conn>();
    Gl& gl = c->gl;
    open_gl(c->pipe, gl, puid);
    REQUIRE(gl.renderer_version() == 1);
    const uint32_t config = gl.choose_config();
    REQUIRE(config != 0xffffffffu);
    const uint32_t ctx = gl.call(OP_rcCreateContext, {config, 0, GLES_API_3_0}, true);
    const uint32_t surf = gl.call(OP_rcCreateWindowSurface, {config, w, h}, true);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {w, h, GL_RGBA}, true);
    REQUIRE(ctx && surf && cb);
    c->cb = cb;
    c->surf = surf;
    REQUIRE(c->ref.connect("refcount"));
    REQUIRE(c->ref.write_all(&cb, 4));
    gl.call(OP_rcSetWindowColorBuffer, {surf, cb}, false);
    REQUIRE(gl.call(OP_rcMakeCurrent, {ctx, surf, surf}, true) == 1);
    gl.call(OP_glViewport, {0, 0, w, h}, false);
    const uint32_t vs = compile_shader(gl, GL_VERTEX_SHADER, kVertexShader);
    const uint32_t fs = compile_shader(gl, GL_FRAGMENT_SHADER, kSlowFragmentShader);
    c->program = gl.call(OP_glCreateProgram, {}, true);
    REQUIRE(c->program);
    gl.call(OP_glAttachShader, {c->program, vs}, false);
    gl.call(OP_glAttachShader, {c->program, fs}, false);
    gl.call(OP_glLinkProgram, {c->program}, false);
    Packet q(OP_glGetProgramiv);
    q.u32(c->program).u32(GL_LINK_STATUS).out(4);
    gl.send(q);
    REQUIRE(gl.u32() == 1);
    gl.call(OP_glUseProgram, {c->program}, false);
    Packet u(OP_glGetUniformLocation);
    u.u32(c->program).in("n", 2);
    gl.send(u);
    c->loop = static_cast<int32_t>(gl.u32());
    REQUIRE(c->loop >= 0);
    return c;
}

// A full-screen draw of n iterations per pixel, flushed
void slow_draw(Conn& c, float n)
{
    Packet u(OP_glUniform1f);
    u.i32(c.loop).f32(n);
    c.gl.send(u);
    c.gl.call(OP_glDrawArrays, {GL_TRIANGLES, 0, 3}, false);
    c.gl.call(OP_glFlush, {}, false);
}

// rcCreateSyncKHR: a native fence (EGL_SYNC_NATIVE_FENCE_ANDROID, as the
// guest's eglDupNativeFenceFDANDROID path makes) or a plain one
uint64_t create_sync(Gl& gl, bool native, bool destroy_when_signaled, uint64_t* thread = nullptr)
{
    const int32_t attribs[] = {0x3145 /* EGL_SYNC_NATIVE_FENCE_FD_ANDROID */,
                               -1 /* EGL_NO_NATIVE_FENCE_FD_ANDROID */, 0x3038};
    const int32_t none[] = {0x3038};
    Packet p(OP_rcCreateSyncKHR);
    if (native) {
        p.u32(EGL_SYNC_NATIVE_FENCE_ANDROID).in(attribs, sizeof(attribs)).u32(sizeof(attribs));
    } else {
        p.u32(EGL_SYNC_FENCE_KHR).in(none, sizeof(none)).u32(sizeof(none));
    }
    p.i32(destroy_when_signaled ? 1 : 0).out(8).out(8);
    gl.send(p);
    const uint64_t sync = gl.u64();
    const uint64_t t = gl.u64();
    if (thread) *thread = t;
    return sync;
}

int32_t client_wait_sync(Gl& gl, uint64_t sync, uint64_t timeout_ns)
{
    Packet p(OP_rcClientWaitSyncKHR);
    p.u64(sync).i32(EGL_SYNC_FLUSH_COMMANDS_BIT_KHR).u64(timeout_ns);
    gl.send(p);
    return static_cast<int32_t>(gl.u32());
}

int32_t destroy_sync(Gl& gl, uint64_t sync)
{
    Packet p(OP_rcDestroySyncKHR);
    p.u64(sync);
    gl.send(p);
    return static_cast<int32_t>(gl.u32());
}

// Slow GPU work: kSlowPieces slow draws. On Apple hosts ten, each a command
// buffer of its own and a tenth of the work: one draw of a few hundred ms
// hangs the Mac's GPU when another process waits for it (Metal's
// kIOGPUCommandBufferCallbackErrorHang, ANGLE's device lost for the
// process)
#ifdef __APPLE__
constexpr int kSlowPieces = 10;
#else
constexpr int kSlowPieces = 1;
#endif

void slow_work(Conn& c, float n)
{
    for (int i = 0; i < kSlowPieces; i++) slow_draw(c, n);
}

struct SlowWork {
    float n = 0;                        // iterations per pixel of each draw
    std::chrono::milliseconds took{0};  // the whole work's fence wait
};

// How many iterations make slow_work() on c take at least `target` (its
// fence's wait)
SlowWork calibrate(Conn& c, std::chrono::milliseconds target)
{
    float n = 8;
    std::chrono::milliseconds took{0};
    const auto end = std::chrono::steady_clock::now() + 60s;
    for (;;) {
        slow_work(c, n);
        const uint64_t s = create_sync(c.gl, false, false);
        REQUIRE(s);
        const auto t0 = std::chrono::steady_clock::now();
        CHECK(client_wait_sync(c.gl, s, 20000000000ull) == EGL_CONDITION_SATISFIED_KHR);
        took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
        CHECK(destroy_sync(c.gl, s) == 0);
        if (took >= target || n >= (1 << 24) || std::chrono::steady_clock::now() >= end) break;
        n *= took < target / 16 ? 8 : 2;
    }
    std::printf("slow work: %d draws of %.0f iterations per pixel, %lld ms\n", kSlowPieces, n,
                static_cast<long long>(took.count()));
    REQUIRE(took >= target);
    return {n, took};
}

// goldfish_sync's TRIGGER_HOST_WAIT for a native fence, then the timeline's
// signal (the sync thread's wait for the fence ended)
void trigger_wait(uint64_t sync, uint64_t thread, uint64_t timeline)
{
    const VanGfxTriggerWaitFn trigger = g_sync.trigger.load();
    REQUIRE(trigger);
    trigger(sync, thread, timeline);
}

bool timeline_signalled(uint64_t timeline, std::chrono::milliseconds timeout)
{
    std::unique_lock lock(g_sync.mu);
    return g_sync.cv.wait_for(lock, timeout, [timeline] {
        return std::any_of(g_sync.incs.begin(), g_sync.incs.end(),
                           [timeline](const std::pair<uint64_t, uint32_t>& i) { return i.first == timeline; });
    });
}

}  // namespace

// ---- cases ---------------------------------------------------------------------------

TEST(protocol)
{
    REQUIRE(start_renderer() == 0);
#ifdef __linux__
    // Not set by the test: van_gfx_init() set it (Linux; Apple hosts write
    // no environment).
    const char* headless = std::getenv("ANDROID_EMU_HEADLESS");
    CHECK(headless && std::strcmp(headless, "1") == 0);
#endif
    const VanGfxInfo i0 = info();
    std::printf("renderer: %s | %s | %s, guest GLES %d.%d (opengles.version %u)\n", i0.vendor,
                i0.renderer, i0.version, i0.gles_major, i0.gles_minor, i0.opengles_version);
    CHECK(i0.gles_major >= 2);
    CHECK(i0.opengles_version == ((static_cast<uint32_t>(i0.gles_major) << 16) |
                                  static_cast<uint32_t>(i0.gles_minor)));
    CHECK(PipeCore::global().has_service("opengles"));
    CHECK(PipeCore::global().has_service("GLProcessPipe"));
    CHECK(PipeCore::global().has_service("refcount"));

    // GLProcessPipe: two processes, two ids.
    GuestPipe proc, proc2;
    const uint64_t puid = open_process(proc);
    const uint64_t puid2 = open_process(proc2);
    std::printf("GLProcessPipe: puid %llu, %llu\n", static_cast<unsigned long long>(puid),
                static_cast<unsigned long long>(puid2));
    CHECK(puid != 0 && puid2 != 0 && puid != puid2);

    // HostConnection: client flags, rcSetPuid, then the queries the guest's
    // encoder makes first.
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, puid);
    CHECK(gl.renderer_version() == 1);
    {
        Packet p(OP_rcGetEGLVersion);
        p.out(4).out(4);
        gl.send(p);
        const int32_t major = static_cast<int32_t>(gl.u32());
        const int32_t minor = static_cast<int32_t>(gl.u32());
        const int32_t ok = static_cast<int32_t>(gl.u32());
        std::printf("rcGetEGLVersion: %d.%d (%d)\n", major, minor, ok);
        CHECK(ok == 1 && major == 1 && minor >= 4);
    }
    // Before any context: the host feature list the encoder negotiates with
    // (HostConnection::rcEncoder), as the extension string.
    const std::string extensions = gl.gl_string(GL_EXTENSIONS);
    std::printf("ANDROID_EMU:");
    {
        std::istringstream in(extensions);
        for (std::string t; in >> t;) {
            if (t.rfind("ANDROID_EMU", 0) == 0) std::printf(" %s", t.c_str());
        }
        std::printf("\n");
    }
    CHECK(has_token(extensions, "ANDROID_EMU_host_composition_v1"));
    CHECK(has_token(extensions, "ANDROID_EMU_native_sync_v2"));
    CHECK(has_token(extensions, "ANDROID_EMU_hwc_multi_configs"));
    CHECK(has_token(extensions, "ANDROID_EMU_YUV_Cache"));
    CHECK(extensions.find("ANDROID_EMU_gles_max_version_") != std::string::npos);
    CHECK(!has_token(extensions, "ANDROID_EMU_read_color_buffer_dma"));
    CHECK(!has_token(extensions, "ANDROID_EMU_direct_mem"));
    CHECK(info().read_color_buffer_dma == 0);
    CHECK(!has_token(extensions, "ANDROID_EMU_dma_v1"));
    CHECK(!has_token(extensions, "ANDROID_EMU_vulkan"));

    CHECK(gl.call(OP_rcGetFBParam, {FB_WIDTH}, true) == kW);
    CHECK(gl.call(OP_rcGetFBParam, {FB_HEIGHT}, true) == kH);
    CHECK(gl.call(OP_rcGetFBParam, {FB_XDPI}, true) == kDpi);
    CHECK(gl.call(OP_rcGetFBParam, {FB_FPS}, true) == 60);

    // A window surface backed by a color buffer, a GLES2 context, and a
    // clear with two scissored quadrants.
    const uint32_t config = gl.choose_config();
    REQUIRE(config != 0xffffffffu);
    const uint32_t ctx = gl.call(OP_rcCreateContext, {config, 0, GLES_API_2}, true);
    const uint32_t surf = gl.call(OP_rcCreateWindowSurface, {config, kW, kH}, true);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    std::printf("config %u context %u surface %u color buffer %u\n", config, ctx, surf, cb);
    REQUIRE(ctx && surf && cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    gl.call(OP_rcSetWindowColorBuffer, {surf, cb}, false);
    REQUIRE(gl.call(OP_rcMakeCurrent, {ctx, surf, surf}, true) == 1);
    // With a context current (the guest's glGetString path): the
    // translator's strings over the host driver's.
    const std::string vendor = gl.gl_string(GL_VENDOR);
    const std::string renderer = gl.gl_string(GL_RENDERER);
    const std::string version = gl.gl_string(GL_VERSION);
    std::printf("GL_VENDOR %s\nGL_RENDERER %s\nGL_VERSION %s\n", vendor.c_str(), renderer.c_str(),
                version.c_str());
    if (!g_opt.expect_renderer.empty()) CHECK(renderer.find(g_opt.expect_renderer) != std::string::npos);
    CHECK(version.find("OpenGL ES") != std::string::npos);
    gl.call(OP_glViewport, {0, 0, kW, kH}, false);
    gl.clear(0.1f, 0.2f, 0.6f);
    gl.call(OP_glEnable, {GL_SCISSOR_TEST}, false);
    gl.call(OP_glScissor, {0, 0, kW / 2, kH / 2}, false);  // GL bottom-left
    gl.clear(1.0f, 0.0f, 0.0f);
    gl.call(OP_glScissor, {kW / 2, kH / 2, kW / 2, kH / 2}, false);  // GL top-right
    gl.clear(0.0f, 1.0f, 0.0f);
    gl.call(OP_glDisable, {GL_SCISSOR_TEST}, false);
    CHECK(gl.call(OP_rcFlushWindowColorBuffer, {surf}, true) == 0);

    // Row 0 of a color buffer is the top of the screen: the GL bottom-left
    // quadrant is in the lower rows.
    const std::vector<uint8_t> drawn = gl.read_color_buffer(cb, kW, kH);
    const uint8_t* bl = px(drawn, kW, kW / 4, kH * 3 / 4);
    const uint8_t* tr = px(drawn, kW, kW * 3 / 4, kH / 4);
    const uint8_t* tl = px(drawn, kW, kW / 4, kH / 4);
    const uint8_t* br = px(drawn, kW, kW * 3 / 4, kH * 3 / 4);
    std::printf("rcReadColorBuffer: rows-top-left %s top-right %s bottom-left %s bottom-right %s\n",
                rgba(tl).c_str(), rgba(tr).c_str(), rgba(bl).c_str(), rgba(br).c_str());
    CHECK(near(bl, 255, 0, 0));
    CHECK(near(tr, 0, 255, 0));
    CHECK(near(tl, 26, 51, 153));
    CHECK(near(br, 26, 51, 153));

    // CPU upload (the gralloc path) and readback are lossless.
    const uint32_t cb2 = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(cb2);
    GuestPipe ref2;
    REQUIRE(ref2.connect("refcount"));
    REQUIRE(ref2.write_all(&cb2, 4));
    const std::vector<uint8_t> pattern = gradient(kW, kH);
    CHECK(gl.update_color_buffer(cb2, kW, kH, pattern) == 0);
    CHECK(gl.read_color_buffer(cb2, kW, kH) == pattern);

    // rcFBPost -> present callback and van_gfx_read_screen(), row 0 = top.
    uint64_t before;
    {
        std::lock_guard lock(g_frames.mu);
        before = g_frames.count;
    }
    REQUIRE(post_and_wait(gl, cb2, before));
    std::vector<uint8_t> frame = last_frame();
    CHECK(g_frames.width == kW && g_frames.height == kH);
    CHECK(frame == pattern);
    if (frame != pattern && frame.size() == pattern.size()) {
        std::printf("frame row 0 %s, last row %s (uploaded row 0 %s)\n", rgba(&frame[0]).c_str(),
                    rgba(&frame[size_t{kH - 1} * kW * 4]).c_str(), rgba(&pattern[0]).c_str());
    }
    std::vector<uint8_t> screen(size_t{kW} * kH * 4);
    uint32_t sw = 0, sh = 0;
    CHECK(g_api.read_screen(screen.data(), screen.size(), &sw, &sh) == 0);
    CHECK(sw == kW && sh == kH && screen == frame);
    write_png(frame, kW, kH, "gfx-protocol-upload.png");
#ifdef __APPLE__
    // the surface of the same post (handed out before the readback), the
    // same pixels through the GPU blit, row 0 = top
    void* first_surface = nullptr;
    {
        std::lock_guard lock(g_surfaces.mu);
        CHECK(g_surfaces.frame >= 1);
        CHECK(g_surfaces.width == kW && g_surfaces.height == kH);
        CHECK(g_surfaces.count == 3 && g_surfaces.index < 3 && g_surfaces.format == 0x42475241);
        CHECK(g_surfaces.rgba == pattern);
        if (g_surfaces.rgba != pattern && g_surfaces.rgba.size() == pattern.size())
            std::printf("surface row 0 %s, last row %s\n", rgba(&g_surfaces.rgba[0]).c_str(),
                        rgba(&g_surfaces.rgba[size_t{kH - 1} * kW * 4]).c_str());
        first_surface = g_surfaces.seen.empty() ? nullptr : *g_surfaces.seen.begin();
    }
#endif
    {
        std::lock_guard lock(g_frames.mu);
        before = g_frames.count;
    }
    REQUIRE(post_and_wait(gl, cb, before));
    frame = last_frame();
    CHECK(frame == drawn);
    write_png(frame, kW, kH, "gfx-protocol-gles.png");
#ifdef __APPLE__
    {
        std::lock_guard lock(g_surfaces.mu);
        CHECK(g_surfaces.rgba == drawn);
        // the next post went to another surface of the ring
        CHECK(g_surfaces.seen.size() == 2 && first_surface);
    }
#endif
    // Frames only after posts: none while nothing is posted
    {
        std::lock_guard lock(g_frames.mu);
        before = g_frames.count;
    }
#ifdef __APPLE__
    uint64_t surfaces_before;
    {
        std::lock_guard lock(g_surfaces.mu);
        surfaces_before = g_surfaces.frame;
    }
#endif
    std::this_thread::sleep_for(500ms);
    {
        std::lock_guard lock(g_frames.mu);
        CHECK(g_frames.count == before);
    }
#ifdef __APPLE__
    {
        std::lock_guard lock(g_surfaces.mu);
        CHECK(g_surfaces.frame == surfaces_before);
    }
#endif

    // Native sync: rcCreateSyncKHR, then goldfish_sync's TRIGGER_HOST_WAIT
    // (the handler gfxstream registered) must signal the timeline once.
    {
        const int32_t attribs[] = {0x3145 /* EGL_SYNC_NATIVE_FENCE_FD_ANDROID */,
                                   -1 /* EGL_NO_NATIVE_FENCE_FD_ANDROID */, 0x3038};
        Packet p(OP_rcCreateSyncKHR);
        p.u32(0x3144 /* EGL_SYNC_NATIVE_FENCE_ANDROID */).in(attribs, sizeof(attribs));
        p.u32(sizeof(attribs)).i32(1 /* destroy when signaled */).out(8).out(8);
        gl.send(p);
        const uint64_t glsync = gl.u64();
        const uint64_t thread = gl.u64();
        std::printf("rcCreateSyncKHR: glsync 0x%llx thread 0x%llx\n",
                    static_cast<unsigned long long>(glsync), static_cast<unsigned long long>(thread));
        CHECK(glsync != 0);
        const VanGfxTriggerWaitFn trigger = g_sync.trigger.load();
        REQUIRE(trigger);
        trigger(glsync, thread, 42);
        std::unique_lock lock(g_sync.mu);
        const bool signalled = g_sync.cv.wait_for(lock, 5s, [] {
            return std::find(g_sync.incs.begin(), g_sync.incs.end(),
                             std::pair<uint64_t, uint32_t>(42, 1)) != g_sync.incs.end();
        });
        CHECK(signalled);
    }

    // Orderly guest teardown, then the renderer's.
    CHECK(gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
    gl.call(OP_rcDestroyWindowSurface, {surf}, false);
    gl.call(OP_rcDestroyContext, {ctx}, false);
    ref.close();
    ref2.close();
    (void)gl.renderer_version();
    pipe.close();
    proc.close();
    proc2.close();
    const VanGfxInfo i1 = info();
    CHECK(i1.opengles_pipes == 0 && i1.process_pipes == 0 && i1.refcount_pipes == 0);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(g_api.teardown(10000) == 0);
    std::printf("teardown %lld ms\n", static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
    CHECK(g_api.read_screen(screen.data(), screen.size(), &sw, &sh) == -1);
#ifdef __APPLE__
    {
        std::lock_guard lock(g_surfaces.mu);
        CHECK(g_surfaces.with_pipe_lock == 0);
    }
#endif
    std::lock_guard lock(g_frames.mu);
    CHECK(g_frames.with_pipe_lock == 0);
}

// The guest EGL's query of a GL string (getGLString): its size without a
// buffer (the negative size of the string with its NUL), then the string.
// Each answer must come within kGlStringBound.
constexpr auto kGlStringBound = 5s;

std::string guest_gl_string(Gl& gl, uint32_t name)
{
    const auto t0 = std::chrono::steady_clock::now();
    Packet p(OP_rcGetGLString);
    p.u32(name).out(0).i32(0);
    gl.send(p);
    const int32_t size = static_cast<int32_t>(gl.u32());
    REQUIRE(size < 0);
    Packet q(OP_rcGetGLString);
    q.u32(name).out(static_cast<uint32_t>(-size)).i32(-size);
    gl.send(q);
    const std::vector<uint8_t> buf = gl.bytes(static_cast<size_t>(-size));
    const int32_t n = static_cast<int32_t>(gl.u32());
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(took < kGlStringBound);
    CHECK(n == -size && buf.back() == 0);
    return std::string(reinterpret_cast<const char*>(buf.data()),
                       strnlen(reinterpret_cast<const char*>(buf.data()), buf.size()));
}

constexpr uint32_t OP_gles1_glGetError = 1105;  // gles1.in (GLESv1 encoder)
constexpr uint32_t GL_SHADING_LANGUAGE_VERSION = 0x8B8C, GL_INVALID_ENUM = 0x0500;

// GL strings of an ES 1 context (patches/0005): the GLES 1 translator has
// no GL_SHADING_LANGUAGE_VERSION, which the guest's GLESv1 library asks the
// host for; the answer is an empty string, and so is any name a context
// does not answer (an unknown one, also on an ES 2 context). The
// connection is opened from a thread with the fault signals blocked, whose
// mask its render thread inherits: a fault there repeats forever on macOS,
// as the render thread's did in van-run, and ends the process on Linux.
TEST(gles1)
{
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GuestPipe pipe;
    Gl gl(pipe);
    bool connected = false;
    std::thread([&] {
        sigset_t faults;
        sigemptyset(&faults);
        for (int sig : {SIGSEGV, SIGBUS}) sigaddset(&faults, sig);
        pthread_sigmask(SIG_BLOCK, &faults, nullptr);
        connected = pipe.connect("opengles");
    }).join();
    REQUIRE(connected);
    const uint32_t client_flags = 0;
    REQUIRE(pipe.write_all(&client_flags, 4));
    {
        Packet p(OP_rcSetPuid);
        p.u64(puid);
        gl.send(p);
    }
    REQUIRE(gl.renderer_version() == 1);
    const uint32_t config = gl.choose_config();
    REQUIRE(config != 0xffffffffu);
    const uint32_t es1 = gl.call(OP_rcCreateContext, {config, 0, GLES_API_CM}, true);
    const uint32_t es2 = gl.call(OP_rcCreateContext, {config, 0, GLES_API_2}, true);
    const uint32_t surf = gl.call(OP_rcCreateWindowSurface, {config, kW, kH}, true);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(es1 && es2 && surf && cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    gl.call(OP_rcSetWindowColorBuffer, {surf, cb}, false);

    REQUIRE(gl.call(OP_rcMakeCurrent, {es1, surf, surf}, true) == 1);
    const std::string version = guest_gl_string(gl, GL_VERSION);
    const std::string vendor = guest_gl_string(gl, GL_VENDOR);
    const std::string renderer = guest_gl_string(gl, GL_RENDERER);
    const std::string extensions = guest_gl_string(gl, GL_EXTENSIONS);
    std::printf("ES 1: GL_VERSION %s\nES 1: GL_VENDOR %s\nES 1: GL_RENDERER %s\n", version.c_str(),
                vendor.c_str(), renderer.c_str());
    CHECK(version.rfind("OpenGL ES-CM 1.1", 0) == 0);
    CHECK(!vendor.empty() && !renderer.empty());
    if (!g_opt.expect_renderer.empty()) CHECK(renderer.find(g_opt.expect_renderer) != std::string::npos);
    CHECK(has_token(extensions, "GL_OES_point_sprite"));
    const std::string shading = guest_gl_string(gl, GL_SHADING_LANGUAGE_VERSION);
    std::printf("ES 1: GL_SHADING_LANGUAGE_VERSION \"%s\"\n", shading.c_str());
    CHECK(shading.empty());
    CHECK(guest_gl_string(gl, 0x1F04).empty());
    // the context still answers: the translator's GL_INVALID_ENUM of the
    // queries, once
    CHECK(gl.call(OP_gles1_glGetError, {}, true) == GL_INVALID_ENUM);
    CHECK(gl.call(OP_gles1_glGetError, {}, true) == 0);
    CHECK(guest_gl_string(gl, GL_VERSION) == version);

    REQUIRE(gl.call(OP_rcMakeCurrent, {es2, surf, surf}, true) == 1);
    const std::string shading2 = guest_gl_string(gl, GL_SHADING_LANGUAGE_VERSION);
    std::printf("ES 2: GL_SHADING_LANGUAGE_VERSION %s\n", shading2.c_str());
    CHECK(shading2.rfind("OpenGL ES GLSL ES ", 0) == 0);
    CHECK(guest_gl_string(gl, 0x1F04).empty());
    CHECK(guest_gl_string(gl, GL_VERSION).rfind("OpenGL ES ", 0) == 0);

    CHECK(gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
    gl.call(OP_rcDestroyWindowSurface, {surf}, false);
    gl.call(OP_rcDestroyContext, {es1}, false);
    gl.call(OP_rcDestroyContext, {es2}, false);
    ref.close();
    (void)gl.renderer_version();
    pipe.close();
    proc.close();
    // the render thread ends: none is left in a fault
    CHECK(g_api.teardown(10000) == 0);
}

TEST(processes)
{
    // Guest processes that die with their objects alive: closing the
    // GLProcessPipe must release them, and the renderer keeps serving.
    REQUIRE(start_renderer() == 0);
    for (int n = 0; n < 8; n++) {
        GuestPipe proc;
        const uint64_t puid = open_process(proc);
        GuestPipe pipe;
        Gl gl(pipe);
        open_gl(pipe, gl, puid);
        const uint32_t config = gl.choose_config();
        REQUIRE(config != 0xffffffffu);
        const uint32_t ctx = gl.call(OP_rcCreateContext, {config, 0, GLES_API_2}, true);
        const uint32_t surf = gl.call(OP_rcCreateWindowSurface, {config, 64, 64}, true);
        const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {64, 64, GL_RGBA}, true);
        REQUIRE(ctx && surf && cb);
        GuestPipe ref;
        REQUIRE(ref.connect("refcount"));
        REQUIRE(ref.write_all(&cb, 4));
        gl.call(OP_rcSetWindowColorBuffer, {surf, cb}, false);
        REQUIRE(gl.call(OP_rcMakeCurrent, {ctx, surf, surf}, true) == 1);
        gl.clear(0.0f, 0.0f, 1.0f);
        CHECK(gl.call(OP_rcFlushWindowColorBuffer, {surf}, true) == 0);
        const std::vector<uint8_t> px = gl.read_color_buffer(cb, 64, 64);
        CHECK(near(&px[0], 0, 0, 255));
        // Process death: every fd closes, in no particular order.
        if (n % 2) {
            proc.close();
            pipe.close();
        } else {
            pipe.close();
            proc.close();
        }
        ref.close();
    }
    GuestPipe proc;
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, open_process(proc));
    CHECK(gl.renderer_version() == 1);
    pipe.close();
    proc.close();
    const VanGfxInfo i = info();
    CHECK(i.opengles_pipes == 0 && i.process_pipes == 0 && i.refcount_pipes == 0);
    CHECK(g_api.teardown(10000) == 0);
}

// The display of the next guest (van_gfx_set_display()): refused while a
// guest connection is open and for a display van_gfx_init() refuses; once
// the guest's connections closed, the next guest's rcGetFBParam has the new
// size and density, a post of a color buffer of that size reaches the
// present callback (and on Apple hosts a surface) at that size with its
// pixels, and van_gfx_read_screen() reads that size (a buffer of the old
// size is too small now)
TEST(display)
{
    constexpr uint32_t kW2 = 400, kH2 = 640, kDpi2 = 320;
    REQUIRE(start_renderer() == 0);
    {
        GuestPipe proc;
        GuestPipe pipe;
        Gl gl(pipe);
        open_gl(pipe, gl, open_process(proc));
        CHECK(gl.call(OP_rcGetFBParam, {FB_WIDTH}, true) == kW);
        CHECK(g_api.set_display(kW2, kH2, kDpi2) == -1);
        pipe.close();
        proc.close();
    }
    const VanGfxInfo closed = info();
    CHECK(closed.opengles_pipes == 0 && closed.process_pipes == 0 && closed.refcount_pipes == 0);
    CHECK(g_api.set_display(0, kH2, kDpi2) == -1);
    CHECK(g_api.set_display(kW2, 8193, kDpi2) == -1);
    CHECK(g_api.set_display(kW2, kH2, kDpi2) == 0);

    GuestPipe proc;
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, open_process(proc));
    CHECK(gl.call(OP_rcGetFBParam, {FB_WIDTH}, true) == kW2);
    CHECK(gl.call(OP_rcGetFBParam, {FB_HEIGHT}, true) == kH2);
    CHECK(gl.call(OP_rcGetFBParam, {FB_XDPI}, true) == kDpi2);
    CHECK(gl.call(OP_rcGetFBParam, {FB_FPS}, true) == 60);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {kW2, kH2, GL_RGBA}, true);
    REQUIRE(cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    const std::vector<uint8_t> pattern = gradient(kW2, kH2);
    CHECK(gl.update_color_buffer(cb, kW2, kH2, pattern) == 0);
    uint64_t before;
    {
        std::lock_guard lock(g_frames.mu);
        before = g_frames.count;
    }
    REQUIRE(post_and_wait(gl, cb, before));
    std::printf("after the display change: frame %ux%u\n", g_frames.width, g_frames.height);
    CHECK(g_frames.width == kW2 && g_frames.height == kH2);
    CHECK(last_frame() == pattern);
    std::vector<uint8_t> screen(size_t{kW2} * kH2 * 4);
    uint32_t sw = 0, sh = 0;
    CHECK(g_api.read_screen(screen.data(), screen.size(), &sw, &sh) == 0);
    CHECK(sw == kW2 && sh == kH2 && screen == pattern);
    std::vector<uint8_t> small(size_t{kW} * kH * 4);
    CHECK(g_api.read_screen(small.data(), small.size(), &sw, &sh) == -1);
    CHECK(sw == kW2 && sh == kH2);
#ifdef __APPLE__
    {
        std::lock_guard lock(g_surfaces.mu);
        std::printf("after the display change: surface %ux%u\n", g_surfaces.width, g_surfaces.height);
        CHECK(g_surfaces.width == kW2 && g_surfaces.height == kH2);
        CHECK(g_surfaces.rgba == pattern);
    }
#endif
    ref.close();
    (void)gl.renderer_version();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(10000) == 0);
    CHECK(g_api.set_display(kW, kH, kDpi) == -1);  // no renderer
}

// HWC's host composition (rcCompose, ComposeDevice_v2 of gfxstream's
// hwc2.h): layers composed into a target color buffer that is then posted
// as display 0's frame (patches/0004), WithoutPost composes only, and a
// buffer that does not hold its layers is refused.
struct ComposeLayerWire {
    uint32_t cb_handle;
    uint32_t compose_mode;            // 2 DEVICE, 3 SOLID_COLOR
    int32_t frame[4];                 // left, top, right, bottom
    float crop[4];
    int32_t blend_mode;               // 1 NONE
    float alpha;
    uint8_t color[4];                 // r, g, b, a
    uint32_t transform;
};
static_assert(sizeof(ComposeLayerWire) == 56);

std::vector<uint8_t> compose_v2(uint32_t target, const std::vector<ComposeLayerWire>& layers,
                                uint32_t num_layers)
{
    const uint32_t header[4] = {2, 0, target, num_layers};  // version, display 0
    std::vector<uint8_t> b(sizeof(header) + layers.size() * sizeof(ComposeLayerWire));
    std::memcpy(b.data(), header, sizeof(header));
    if (!layers.empty()) std::memcpy(b.data() + sizeof(header), layers.data(), layers.size() * sizeof(ComposeLayerWire));
    return b;
}

int32_t compose(Gl& gl, uint32_t op, const std::vector<uint8_t>& buffer)
{
    Packet p(op);
    p.u32(static_cast<uint32_t>(buffer.size())).in(buffer.data(), static_cast<uint32_t>(buffer.size()));
    gl.send(p);
    return static_cast<int32_t>(gl.u32());
}

// A compose packet as a guest could write it: bufferSize |declared|, the
// pointer's size field |carried|, then |payload| (the packet's real bytes).
void send_compose(Gl& gl, uint32_t op, uint32_t declared, uint32_t carried,
                  const std::vector<uint8_t>& payload)
{
    Packet p(op);
    p.u32(declared).u32(carried).bytes(payload.data(), static_cast<uint32_t>(payload.size()));
    gl.send(p);
}

uint64_t frame_count()
{
    std::lock_guard lock(g_frames.mu);
    return g_frames.count;
}

bool frame_after(uint64_t after, std::chrono::milliseconds limit)
{
    std::unique_lock lock(g_frames.mu);
    return g_frames.cv.wait_for(lock, limit, [&] { return g_frames.count > after; });
}

TEST(compose)
{
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, open_process(proc));
    CHECK(has_token(gl.gl_string(GL_EXTENSIONS), "ANDROID_EMU_host_composition_v2"));
    const uint32_t src = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    const uint32_t target = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(src && target);
    GuestPipe ref_src, ref_target;
    REQUIRE(ref_src.connect("refcount") && ref_src.write_all(&src, 4));
    REQUIRE(ref_target.connect("refcount") && ref_target.write_all(&target, 4));
    const std::vector<uint8_t> pattern = gradient(kW, kH);
    CHECK(gl.update_color_buffer(src, kW, kH, pattern) == 0);

    // the gradient over the whole display, a red solid color over its right half
    ComposeLayerWire device{};
    device.cb_handle = src;
    device.compose_mode = 2;
    device.frame[2] = static_cast<int32_t>(kW);
    device.frame[3] = static_cast<int32_t>(kH);
    device.crop[2] = static_cast<float>(kW);
    device.crop[3] = static_cast<float>(kH);
    device.blend_mode = 1;
    device.alpha = 1.0f;
    ComposeLayerWire solid = device;
    solid.cb_handle = 0;
    solid.compose_mode = 3;
    solid.frame[0] = static_cast<int32_t>(kW / 2);
    solid.color[0] = 255;
    solid.color[3] = 255;
    const std::vector<ComposeLayerWire> layers = {device, solid};

    // WithoutPost composes the target and posts nothing
    uint64_t before = frame_count();
    CHECK(compose(gl, OP_rcComposeWithoutPost, compose_v2(target, layers, 2)) == 1);
    CHECK(!frame_after(before, 500ms));
    const std::vector<uint8_t> composed = gl.read_color_buffer(target, kW, kH);
    REQUIRE(composed.size() == size_t{kW} * kH * 4);
    using Point = std::pair<uint32_t, uint32_t>;
    for (const auto& [x, y] : {Point{0, 0}, Point{kW / 4, kH / 2}, Point{kW / 2 - 1, kH - 1}}) {
        const uint8_t* want = px(pattern, kW, x, y);
        CHECK(near(px(composed, kW, x, y), want[0], want[1], want[2]));
    }
    for (const auto& [x, y] : {Point{kW / 2, 0}, Point{kW - 1, kH - 1}}) {
        const uint8_t* got = px(composed, kW, x, y);
        CHECK(near(got, 255, 0, 0));
        if (!near(got, 255, 0, 0)) std::printf("solid layer at (%u,%u): %s\n", x, y, rgba(got).c_str());
    }

    // rcCompose posts the target: display 0's frame, the readback and the surface
    before = frame_count();
    CHECK(compose(gl, OP_rcCompose, compose_v2(target, layers, 2)) == 1);
    REQUIRE(frame_after(before, 10s));
    std::printf("composed frame %ux%u\n", g_frames.width, g_frames.height);
    CHECK(g_frames.width == kW && g_frames.height == kH);
    CHECK(last_frame() == composed);
    std::vector<uint8_t> screen(size_t{kW} * kH * 4);
    uint32_t sw = 0, sh = 0;
    CHECK(g_api.read_screen(screen.data(), screen.size(), &sw, &sh) == 0);
    CHECK(sw == kW && sh == kH && screen == composed);
#ifdef __APPLE__
    {
        std::unique_lock lock(g_surfaces.mu);
        CHECK(g_surfaces.cv.wait_for(lock, 10s, [&] { return g_surfaces.frame > before; }));
        CHECK(g_surfaces.width == kW && g_surfaces.height == kH);
        CHECK(g_surfaces.rgba == composed);
    }
#endif

    // a buffer that does not hold its layers, or its header, is refused: no frame
    before = frame_count();
    CHECK(compose(gl, OP_rcCompose, compose_v2(target, layers, 1000)) == 0);
    std::vector<uint8_t> header_only = compose_v2(target, {}, 0);
    header_only.resize(6);
    CHECK(compose(gl, OP_rcCompose, header_only) == 0);
    std::vector<uint8_t> version3 = compose_v2(target, layers, 2);
    version3[0] = 3;
    CHECK(compose(gl, OP_rcCompose, version3) == 0);
    // the packet carries 16 bytes: a header of 8 layers declared as 464 bytes
    // (the size of 8 layers), one with no layers whose size field says 4096
    // (past the packet), one declared as 1 GiB: all refused (0), nothing read
    const std::vector<uint8_t> eight_layers = compose_v2(target, {}, 8);
    const std::vector<uint8_t> no_layers = compose_v2(target, {}, 0);
    const uint32_t eight_size = static_cast<uint32_t>(16 + 8 * sizeof(ComposeLayerWire));
    send_compose(gl, OP_rcCompose, eight_size, 16, eight_layers);
    CHECK(static_cast<int32_t>(gl.u32()) == 0);
    send_compose(gl, OP_rcComposeWithoutPost, eight_size, 16, eight_layers);
    CHECK(static_cast<int32_t>(gl.u32()) == 0);
    send_compose(gl, OP_rcComposeAsync, eight_size, 16, eight_layers);  // no answer
    send_compose(gl, OP_rcCompose, 4096, 4096, no_layers);
    CHECK(static_cast<int32_t>(gl.u32()) == 0);
    send_compose(gl, OP_rcCompose, 1u << 30, 16, no_layers);
    CHECK(static_cast<int32_t>(gl.u32()) == 0);
    // a target the renderer does not know: the post fails, which is logged
    const size_t failed_posts = logged("the post of target 0xdead failed");
    CHECK(compose(gl, OP_rcCompose, compose_v2(0xdead, {device}, 1)) == 0);
    CHECK(logged("the post of target 0xdead failed") == failed_posts + 1);
    CHECK(!frame_after(before, 500ms));
    // the renderer still composes and posts
    CHECK(compose(gl, OP_rcCompose, compose_v2(target, {device}, 1)) == 1);
    REQUIRE(frame_after(before, 10s));
    const std::vector<uint8_t> copy = last_frame();
    REQUIRE(copy.size() == pattern.size());
    size_t off = 0;
    for (size_t i = 0; i < copy.size(); i++) off += std::abs(copy[i] - pattern[i]) > 2;
    std::printf("one layer composed: %zu bytes off the source by more than 2\n", off);
    CHECK(off == 0);

    ref_src.close();
    ref_target.close();
    (void)gl.renderer_version();
    pipe.close();
    proc.close();
}

// Host memory whose last byte is followed by an inaccessible page: a read
// past the end faults
class GuardedBytes {
public:
    explicit GuardedBytes(size_t size)
    {
        const size_t page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
        len_ = (size + page - 1) / page * page + page;
        base_ = static_cast<uint8_t*>(::mmap(nullptr, len_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
        REQUIRE(base_ != MAP_FAILED);
        REQUIRE(::mprotect(base_ + len_ - page, page, PROT_NONE) == 0);
        data_ = base_ + len_ - page - size;
    }
    ~GuardedBytes() { ::munmap(base_, len_); }
    GuardedBytes(const GuardedBytes&) = delete;
    GuardedBytes& operator=(const GuardedBytes&) = delete;
    uint8_t* data() { return data_; }

private:
    uint8_t* base_ = nullptr;
    uint8_t* data_ = nullptr;
    size_t len_ = 0;
};

size_t i420_bytes(uint32_t w, uint32_t h) { return size_t{w} * h + 2 * (size_t{w / 2} * (h / 2)); }

// A host video decoder's picture (van_gfx_update_color_buffer()) in the
// guest's YUV_420_888 color buffer (gralloc's buffer for a decoder's
// output): I420 converted to RGBA as the guest's own YUV uploads are, its
// planes in I420's order (Y, U, V); a color buffer whose format needs more
// bytes than the picture has (RGBA, YV12 with padded strides) is refused
// with nothing read past the picture.
TEST(update_color_buffer_yuv)
{
    constexpr uint32_t kYw = 64, kYh = 32;
    constexpr int kFrameworkYv12 = 1, kFrameworkYuv420888 = 2;
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, open_process(proc));
    const uint32_t cb = gl.call(OP_rcCreateColorBufferDMA, {kYw, kYh, GL_RGBA, kFrameworkYuv420888}, true);
    REQUIRE(cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    // left half white (Y 235), right half black (Y 16), neutral chroma
    std::vector<uint8_t> i420(size_t{kYw} * kYh * 3 / 2, 128);
    for (uint32_t y = 0; y < kYh; y++) {
        for (uint32_t x = 0; x < kYw; x++) i420[size_t{y} * kYw + x] = x < kYw / 2 ? 235 : 16;
    }
    CHECK(g_api.update_color_buffer(cb, kYw, kYh, i420.data(), i420.size()) == 0);
    const std::vector<uint8_t> rgba = gl.read_color_buffer(cb, kYw, kYh);
    REQUIRE(rgba.size() == size_t{kYw} * kYh * 4);
    const auto px = [&](uint32_t x, uint32_t y, int c) { return int(rgba[(size_t{y} * kYw + x) * 4 + c]); };
    std::printf("update_color_buffer: left %d %d %d, right %d %d %d\n", px(8, 16, 0), px(8, 16, 1), px(8, 16, 2),
                px(56, 16, 0), px(56, 16, 1), px(56, 16, 2));
    for (int c = 0; c < 3; c++) {
        CHECK(px(8, 16, c) >= 240);
        CHECK(px(56, 16, c) <= 15);
    }
    // saturated colour (BT.601, limited range): left half red (Y 81, U 90,
    // V 240), right half blue (Y 41, U 240, V 110); U and V swapped, or read
    // in YV12's order (V first), would turn each into the other
    {
        const size_t ys = size_t{kYw} * kYh, cs = size_t{kYw / 2} * (kYh / 2);
        std::vector<uint8_t> colour(ys + 2 * cs);
        for (uint32_t y = 0; y < kYh; y++) {
            for (uint32_t x = 0; x < kYw; x++) colour[size_t{y} * kYw + x] = x < kYw / 2 ? 81 : 41;
        }
        for (uint32_t y = 0; y < kYh / 2; y++) {
            for (uint32_t x = 0; x < kYw / 2; x++) {
                const bool left = x < kYw / 4;
                colour[ys + size_t{y} * (kYw / 2) + x] = left ? 90 : 240;       // U
                colour[ys + cs + size_t{y} * (kYw / 2) + x] = left ? 240 : 110;  // V
            }
        }
        CHECK(g_api.update_color_buffer(cb, kYw, kYh, colour.data(), colour.size()) == 0);
        const std::vector<uint8_t> c = gl.read_color_buffer(cb, kYw, kYh);
        REQUIRE(c.size() == size_t{kYw} * kYh * 4);
        const auto at = [&](uint32_t x, uint32_t y, int ch) { return int(c[(size_t{y} * kYw + x) * 4 + ch]); };
        std::printf("update_color_buffer: red %d %d %d, blue %d %d %d\n", at(8, 16, 0), at(8, 16, 1), at(8, 16, 2),
                    at(56, 16, 0), at(56, 16, 1), at(56, 16, 2));
        CHECK(at(8, 16, 0) >= 200 && at(8, 16, 1) <= 60 && at(8, 16, 2) <= 60);
        CHECK(at(56, 16, 0) <= 60 && at(56, 16, 1) <= 60 && at(56, 16, 2) >= 200);
    }
    // bad arguments: refused before the renderer
    CHECK(g_api.update_color_buffer(0, kYw, kYh, i420.data(), i420.size()) == -1);
    CHECK(g_api.update_color_buffer(cb, kYw, kYh, nullptr, i420.size()) == -1);
    CHECK(g_api.update_color_buffer(cb, kYw, kYh, i420.data(), i420.size() - 1) == -1);
    CHECK(g_api.update_color_buffer(cb, VAN_GFX_MAX_DISPLAY + 1, kYh, i420.data(), i420.size()) == -1);
    // an unknown color buffer is refused by the renderer
    CHECK(g_api.update_color_buffer(cb + 1000, kYw, kYh, i420.data(), i420.size()) == -1);
    // color buffers whose format needs more than the picture's bytes: an
    // RGBA one (width x height x 4) and a YV12 one of a width whose chroma
    // stride is padded (48: 24 to 32), each with the picture right before
    // an inaccessible page; refused, nothing read, the content kept
    {
        constexpr uint32_t kRw = 64, kRh = 64;
        const uint32_t rgba_cb = gl.call(OP_rcCreateColorBuffer, {kRw, kRh, GL_RGBA}, true);
        REQUIRE(rgba_cb);
        GuestPipe rgba_ref;
        REQUIRE(rgba_ref.connect("refcount"));
        REQUIRE(rgba_ref.write_all(&rgba_cb, 4));
        const std::vector<uint8_t> pattern = gradient(kRw, kRh);
        CHECK(gl.update_color_buffer(rgba_cb, kRw, kRh, pattern) == 0);
        const size_t n = i420_bytes(kRw, kRh);
        GuardedBytes pic(n);
        std::memset(pic.data(), 0xAB, n);
        CHECK(g_api.update_color_buffer(rgba_cb, kRw, kRh, pic.data(), n) == -1);
        CHECK(gl.read_color_buffer(rgba_cb, kRw, kRh) == pattern);
        rgba_ref.close();

        constexpr uint32_t kVw = 48, kVh = 32;
        const uint32_t yv12_cb =
            gl.call(OP_rcCreateColorBufferDMA, {kVw, kVh, GL_RGBA, static_cast<uint32_t>(kFrameworkYv12)}, true);
        REQUIRE(yv12_cb);
        GuestPipe yv12_ref;
        REQUIRE(yv12_ref.connect("refcount"));
        REQUIRE(yv12_ref.write_all(&yv12_cb, 4));
        const size_t m = i420_bytes(kVw, kVh);
        GuardedBytes vpic(m);
        std::memset(vpic.data(), 0xAB, m);
        CHECK(g_api.update_color_buffer(yv12_cb, kVw, kVh, vpic.data(), m) == -1);
        yv12_ref.close();
    }
    ref.close();
    (void)gl.renderer_version();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(10000) == 0);
    CHECK(g_api.update_color_buffer(cb, kYw, kYh, i420.data(), i420.size()) == -1);  // no renderer
}

// A YUV color buffer's planes read back as the guest's CPU reads them
// (rcReadColorBufferYUV) and as the renderer copies them into the color
// buffer's Vulkan image (both read the planes' textures through the
// translator's glGetTexImage): byte for byte what was written, for a host
// video decoder's I420 picture in a YUV_420_888 color buffer and for a
// YV12 picture the guest uploads (patches/0007: on ANGLE's Metal back end,
// an OpenGL ES 3.0 driver, nothing was read)
TEST(read_color_buffer_yuv)
{
    constexpr uint32_t kW = 64, kH = 32;
    constexpr uint32_t kFrameworkYv12 = 1, kFrameworkYuv420888 = 2;
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, open_process(proc));
    // one picture: Y a gradient, the chroma planes two others (64 x 32:
    // no padding in either layout, 3072 bytes)
    const size_t ys = size_t{kW} * kH, cs = size_t{kW / 2} * (kH / 2);
    std::vector<uint8_t> picture(ys + 2 * cs);
    for (uint32_t y = 0; y < kH; y++) {
        for (uint32_t x = 0; x < kW; x++) picture[size_t{y} * kW + x] = static_cast<uint8_t>(16 + (3 * x + 5 * y) % 220);
    }
    for (size_t i = 0; i < cs; i++) {
        picture[ys + i] = static_cast<uint8_t>(40 + (i * 7) % 100);
        picture[ys + cs + i] = static_cast<uint8_t>(150 + (i * 11) % 90);
    }
    const auto read_yuv = [&](uint32_t cb) {
        const uint32_t size = static_cast<uint32_t>(picture.size());
        Packet p(OP_rcReadColorBufferYUV);
        p.u32(cb).u32(0).u32(0).u32(kW).u32(kH).out(size).u32(size);
        gl.send(p);
        return gl.bytes(size);
    };
    const auto same = [&](const char* what, const std::vector<uint8_t>& got) {
        size_t first = got.size();
        for (size_t i = 0; i < got.size() && first == got.size(); i++) {
            if (got[i] != picture[i]) first = i;
        }
        if (first < got.size()) {
            std::fprintf(stderr, "%s: byte %zu of %zu read %u, written %u\n", what, first, got.size(),
                         got[first], picture[first]);
        }
        return first == got.size();
    };
    for (const uint32_t framework_format : {kFrameworkYuv420888, kFrameworkYv12}) {
        const uint32_t cb = gl.call(OP_rcCreateColorBufferDMA, {kW, kH, GL_RGBA, framework_format}, true);
        REQUIRE(cb);
        GuestPipe ref;
        REQUIRE(ref.connect("refcount"));
        REQUIRE(ref.write_all(&cb, 4));
        if (framework_format == kFrameworkYuv420888) {
            // a host video decoder's picture
            CHECK(g_api.update_color_buffer(cb, kW, kH, picture.data(), picture.size()) == 0);
            CHECK(same("YUV_420_888", read_yuv(cb)));
        } else {
            // the guest's upload of its YV12 buffer (Y, V, U)
            CHECK(gl.update_color_buffer(cb, kW, kH, picture) == 0);
            CHECK(same("YV12", read_yuv(cb)));
        }
        // a second picture replaces the first
        for (auto& b : picture) b = static_cast<uint8_t>(255 - b);
        if (framework_format == kFrameworkYuv420888) {
            CHECK(g_api.update_color_buffer(cb, kW, kH, picture.data(), picture.size()) == 0);
        } else {
            CHECK(gl.update_color_buffer(cb, kW, kH, picture) == 0);
        }
        CHECK(same("second picture", read_yuv(cb)));
        ref.close();
    }
    (void)gl.renderer_version();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(10000) == 0);
}

// A context's readback of its own rendering while the other contexts of the
// share group finish theirs (gfx/patches/angle/0002): a guest app draws a
// video frame into a texture and reads it back while the renderer's other
// contexts (the color buffers' YUV conversions, other guest connections)
// complete newer GPU work. A clears its texture, B then clears and
// finishes, and A's glReadPixels must read A's clear; eight rounds, each of
// another colour than the one before (the texture starts green). Without the
// patch A's open command buffer counted as complete once B's newer one
// completed, and A read the texture as it was before (ANGLE Metal).
TEST(read_pixels_other_context)
{
    constexpr uint32_t kSize = 16, GL_TEXTURE_2D = 0x0DE1, GL_FRAMEBUFFER = 0x8D40,
                       GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_FRAMEBUFFER_COMPLETE = 0x8CD5;
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    std::unique_ptr<Conn> a = open_conn(puid, 64, 64);
    std::unique_ptr<Conn> b = open_conn(puid, 64, 64);
    // A: a green kSize x kSize texture as its framebuffer's colour
    const auto gen = [](Gl& gl, uint32_t op) {
        Packet p(op);
        p.i32(1).out(4);
        gl.send(p);
        return gl.u32();
    };
    const uint32_t tex = gen(a->gl, OP_glGenTextures);
    REQUIRE(tex);
    a->gl.call(OP_glBindTexture, {GL_TEXTURE_2D, tex}, false);
    std::vector<uint8_t> green(size_t{kSize} * kSize * 4);
    for (size_t i = 0; i < green.size(); i += 4) {
        green[i + 1] = 255;
        green[i + 3] = 255;
    }
    Packet t(OP_glTexImage2D);
    t.u32(GL_TEXTURE_2D).i32(0).i32(static_cast<int32_t>(GL_RGBA)).i32(kSize).i32(kSize).i32(0);
    t.u32(GL_RGBA).u32(GL_UNSIGNED_BYTE).in(green.data(), static_cast<uint32_t>(green.size()));
    a->gl.send(t);
    const uint32_t fbo = gen(a->gl, OP_glGenFramebuffers);
    REQUIRE(fbo);
    a->gl.call(OP_glBindFramebuffer, {GL_FRAMEBUFFER, fbo}, false);
    a->gl.call(OP_glFramebufferTexture2D, {GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0}, false);
    REQUIRE(a->gl.call(OP_glCheckFramebufferStatus, {GL_FRAMEBUFFER}, true) == GL_FRAMEBUFFER_COMPLETE);
    a->gl.call(OP_glViewport, {0, 0, kSize, kSize}, false);
    const auto read = [&](Gl& gl) {
        Packet p(OP_glReadPixels);
        p.i32(0).i32(0).i32(kSize).i32(kSize).u32(GL_RGBA).u32(GL_UNSIGNED_BYTE).out(kSize * kSize * 4);
        gl.send(p);
        return gl.bytes(size_t{kSize} * kSize * 4);
    };
    CHECK(near(read(a->gl).data(), 0, 255, 0));
    // every colour of 0 and 255 but green, then red again
    static constexpr int kColours[8][3] = {{255, 0, 0},   {0, 0, 255},   {255, 255, 255}, {0, 0, 0},
                                           {255, 0, 255}, {0, 255, 255}, {255, 255, 0},   {255, 0, 0}};
    int right = 0;
    for (int round = 0; round < 8; round++) {
        const int* c = kColours[round];
        // A's clear, recorded (an answer after it), not flushed
        a->gl.clear(c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f);
        (void)a->gl.call(OP_glGetError, {}, true);
        // B's clear, finished; its command buffer's completion seen
        b->gl.clear(1.0f, 1.0f, 1.0f);
        b->gl.call(OP_glFinish, {}, false);
        (void)b->gl.call(OP_glGetError, {}, true);
        std::this_thread::sleep_for(50ms);
        const std::vector<uint8_t> px = read(a->gl);
        const bool ok = near(px.data(), c[0], c[1], c[2]) && near(px.data() + px.size() - 4, c[0], c[1], c[2]);
        if (!ok) {
            std::fprintf(stderr, "round %d: A read (%u,%u,%u,%u) after its clear to (%d,%d,%d)\n", round, px[0],
                         px[1], px[2], px[3], c[0], c[1], c[2]);
        }
        right += ok;
    }
    std::printf("read_pixels_other_context: %d of 8 readbacks after another context's finish as drawn\n", right);
    CHECK(right == 8);
    CHECK(a->gl.call(OP_glGetError, {}, true) == 0);
    a->ref.close();
    b->ref.close();
    a->pipe.close();
    b->pipe.close();
    proc.close();
    CHECK(g_api.teardown(10000) == 0);
}

TEST(teardown_open)
{
    // The renderer goes while the guest still has its pipes: they are closed
    // from the host, then fail; new connections are refused; the guest's
    // later close still works.
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, open_process(proc));
    CHECK(gl.renderer_version() == 1);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {64, 64, GL_RGBA}, true);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));

    CHECK(g_api.teardown(10000) == 0);
    CHECK(pipe.wait_host_closed(2s));
    CHECK(pipe.poll() & PIPE_POLL_HUP);
    const uint32_t op[2] = {OP_rcGetRendererVersion, 8};
    CHECK(pipe.send_once(op, sizeof(op)) == PIPE_ERROR_IO);
    uint8_t buf[4];
    CHECK(pipe.recv_once(buf, sizeof(buf)) == PIPE_ERROR_IO);
    GuestPipe late;
    CHECK(!late.connect("opengles"));
    GuestPipe late_proc;
    CHECK(!late_proc.connect("GLProcessPipe"));
    ref.close();
    pipe.close();
    proc.close();
    const VanGfxInfo i = info();
    CHECK(i.opengles_pipes == 0 && i.process_pipes == 0 && i.refcount_pipes == 0);
    CHECK(g_api.teardown(1000) == 0);  // idempotent
}

// With goldfish_address_space's shared slots and DMA the renderer offers
// read_color_buffer_dma (direct memory, the shared-slots allocator), and the
// DMA commands read and write the guest's memory in place: the pixels never
// travel in the stream.
TEST(dma)
{
    REQUIRE(start_renderer(true) == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, puid);
    const std::string extensions = gl.gl_string(GL_EXTENSIONS);
    CHECK(has_token(extensions, "ANDROID_EMU_read_color_buffer_dma"));
    CHECK(has_token(extensions, "ANDROID_EMU_direct_mem"));
    CHECK(has_token(extensions, "ANDROID_EMU_has_shared_slots_host_memory_allocator"));
    CHECK(!has_token(extensions, "ANDROID_EMU_vulkan"));
    CHECK(info().read_color_buffer_dma == 1);

    // mapper.ranchu's order: no context, a color buffer, its CPU copy in
    // device memory.
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    const size_t n = size_t{kW} * kH * 4;
    const uint64_t up = FakeDeviceMemory::kBase + 0x1000, down = FakeDeviceMemory::kBase + 0x2000 + n;
    const std::vector<uint8_t> pattern = gradient(kW, kH);
    std::memcpy(g_devmem.bytes.data() + (up - FakeDeviceMemory::kBase), pattern.data(), n);
    // flushToHost(): rcUpdateColorBufferDMA reads the guest's buffer.
    CHECK(gl.color_buffer_dma(OP_rcUpdateColorBufferDMA, cb, kW, kH, up) == 0);
    CHECK(gl.read_color_buffer(cb, kW, kH) == pattern);
    // readFromHost(): rcReadColorBufferDMA writes the guest's buffer.
    std::memset(g_devmem.bytes.data() + (down - FakeDeviceMemory::kBase), 0, n);
    CHECK(gl.color_buffer_dma(OP_rcReadColorBufferDMA, cb, kW, kH, down) == 0);
    CHECK(std::memcmp(g_devmem.bytes.data() + (down - FakeDeviceMemory::kBase), pattern.data(), n) == 0);
    CHECK(gl.renderer_version() == 1);  // the stream carried only the 4-byte results
    {
        // Each access asked for the pixels' size.
        std::lock_guard lock(g_devmem.mu);
        const auto looked = [](uint64_t gpa, uint64_t size) {
            return std::find(g_devmem.lookups.begin(), g_devmem.lookups.end(), std::make_pair(gpa, size)) !=
                   g_devmem.lookups.end();
        };
        CHECK(looked(up, n));
        CHECK(looked(down, n));
        CHECK(g_devmem.maps == 0);  // renderer memory only with Vulkan
    }
    CHECK(g_devmem.canary_intact());
    ref.close();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(5000) == 0);
}

// Vulkan on the prefix's MoltenVK, named as the runtime names it (a file
// name beside gfxstream): the guest is offered Vulkan with the features of
// the stock image's driver, the info names the device, and GLES still
// answers
TEST(vulkan)
{
    REQUIRE(start_renderer(true, "libMoltenVK.dylib") == 0);
    const VanGfxInfo i = info();
    CHECK(i.vulkan == 1);
    CHECK(std::strlen(i.vulkan_device) > 0);
    CHECK(logged("Vulkan ") > 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, puid);
    const std::string extensions = gl.gl_string(GL_EXTENSIONS);
    for (const char* token : {"ANDROID_EMU_vulkan", "ANDROID_EMU_vulkan_null_optional_strings",
                              "ANDROID_EMU_vulkan_ignored_handles", "ANDROID_EMU_vulkan_queue_submit_with_commands",
                              "ANDROID_EMU_vulkan_batched_descriptor_set_update",
                              "ANDROID_EMU_vulkan_free_memory_sync", "ANDROID_EMU_direct_mem",
                              "ANDROID_EMU_read_color_buffer_dma"}) {
        if (!has_token(extensions, token)) std::fprintf(stderr, "missing %s\n", token);
        CHECK(has_token(extensions, token));
    }
    // a color buffer (it gets its Vulkan image too) round trips
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    const std::vector<uint8_t> pattern = gradient(kW, kH);
    gl.update_color_buffer(cb, kW, kH, pattern);
    CHECK(gl.read_color_buffer(cb, kW, kH) == pattern);
    ref.close();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(5000) == 0);
}

// A Vulkan library that cannot be loaded (and, on a host without Vulkan,
// any): the renderer goes on with GLES, the guest is not offered Vulkan and
// the info says so; without the board's memory hooks a library is refused
// before it is tried
TEST(vulkan_missing)
{
    REQUIRE(start_renderer(true, "/nonexistent/libMoltenVK.dylib") == 0);
    CHECK(info().vulkan == 0);
    CHECK(info().vulkan_device[0] == 0);
    CHECK(logged("Vulkan is off") > 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, puid);
    CHECK(!has_token(gl.gl_string(GL_EXTENSIONS), "ANDROID_EMU_vulkan"));
    CHECK(gl.renderer_version() == 1);
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(5000) == 0);
}

TEST(vulkan_without_memory)
{
    REQUIRE(start_renderer(false, "libMoltenVK.dylib") == 0);
    CHECK(info().vulkan == 0);
#ifdef __APPLE__
    CHECK(logged("needs shared slots, DMA and the renderer-memory hooks") > 0);
#else
    CHECK(logged("no Vulkan library on this host") > 0);
#endif
    CHECK(g_api.teardown(5000) == 0);
}

// The guest's DMA commands reach no more host memory than the device memory
// behind them: pixels that run past their block are refused (the lookup
// asks for pixels_size bytes), an update never reads more than pixels_size
// bytes, and a read never writes more.
TEST(dma_bounds)
{
    REQUIRE(start_renderer(true) == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, puid);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    const size_t n = size_t{kW} * kH * 4;
    uint8_t* mem = g_devmem.bytes.data();
    const std::vector<uint8_t> pattern = gradient(kW, kH);
    const uint64_t ok = FakeDeviceMemory::kBase + 0x1000;
    std::memcpy(mem + 0x1000, pattern.data(), n);
    REQUIRE(gl.color_buffer_dma(OP_rcUpdateColorBufferDMA, cb, kW, kH, ok) == 0);
    REQUIRE(gl.read_color_buffer(cb, kW, kH) == pattern);

    // Pixels that start in the block and run past its end by half: refused
    // both ways; the host memory after the block is neither read nor written.
    const uint64_t tail_off = FakeDeviceMemory::kSize - n / 2;
    const uint64_t tail = FakeDeviceMemory::kBase + tail_off;
    std::memset(mem + tail_off, 0x11, n / 2);
    CHECK(gl.color_buffer_dma(OP_rcUpdateColorBufferDMA, cb, kW, kH, tail) == -1);
    CHECK(gl.read_color_buffer(cb, kW, kH) == pattern);  // the canary never reached the color buffer
    REQUIRE(gl.color_buffer_dma(OP_rcUpdateColorBufferDMA, cb, kW, kH, ok) == 0);  // the pattern again
    CHECK(gl.color_buffer_dma(OP_rcReadColorBufferDMA, cb, kW, kH, tail) == -1);
    CHECK(g_devmem.canary_intact());
    CHECK(std::all_of(mem + tail_off, mem + FakeDeviceMemory::kSize, [](uint8_t b) { return b == 0x11; }));
    // No memory at all there.
    CHECK(gl.color_buffer_dma(OP_rcReadColorBufferDMA, cb, kW, kH, FakeDeviceMemory::kBase + FakeDeviceMemory::kSize) == -1);
    CHECK(gl.color_buffer_dma(OP_rcUpdateColorBufferDMA, cb, kW, kH, 0x1000) == -1);

    // A pixels_size short of w x h x 4 inside the block: the update reads
    // nothing (the bytes after pixels_size are not the guest's buffer), the
    // read writes nothing.
    const uint64_t mid_off = 0x2000 + n;
    const uint64_t mid = FakeDeviceMemory::kBase + mid_off;
    std::memset(mem + mid_off, 0x22, n);
    gl.color_buffer_dma(OP_rcUpdateColorBufferDMA, cb, kW, kH, mid, static_cast<uint32_t>(n - 4));
    CHECK(gl.read_color_buffer(cb, kW, kH) == pattern);
    gl.color_buffer_dma(OP_rcReadColorBufferDMA, cb, kW, kH, mid, static_cast<uint32_t>(n - 4));
    CHECK(std::all_of(mem + mid_off, mem + mid_off + n, [](uint8_t b) { return b == 0x22; }));
    // A read larger than the color buffer, whose size wraps in 32 bits
    // (0x10000 x 0x10000 x 4): nothing written.
    gl.color_buffer_dma(OP_rcReadColorBufferDMA, cb, 0x10000, 0x10000, ok, static_cast<uint32_t>(n));
    CHECK(std::equal(pattern.begin(), pattern.end(), mem + 0x1000));
    CHECK(g_devmem.canary_intact());

    CHECK(gl.renderer_version() == 1);  // the connection still works
    ref.close();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(5000) == 0);
}

// GLESv2's DMA forms of buffer mapping (glMapBufferRangeDMA copies a GL
// buffer into guest memory, glUnmapBufferDMA copies guest memory into it):
// in place inside the device memory, refused when the range runs past it.
TEST(dma_buffers)
{
    REQUIRE(start_renderer(true) == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, puid);
    const uint32_t config = gl.choose_config();
    REQUIRE(config != 0xffffffffu);
    const uint32_t ctx = gl.call(OP_rcCreateContext, {config, 0, GLES_API_3_0}, true);
    const uint32_t surf = gl.call(OP_rcCreateWindowSurface, {config, 64, 64}, true);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {64, 64, GL_RGBA}, true);
    REQUIRE(ctx && surf && cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    gl.call(OP_rcSetWindowColorBuffer, {surf, cb}, false);
    REQUIRE(gl.call(OP_rcMakeCurrent, {ctx, surf, surf}, true) == 1);

    constexpr uint32_t kLen = 4096;
    std::vector<uint8_t> data(kLen), next(kLen);
    for (uint32_t i = 0; i < kLen; i++) {
        data[i] = static_cast<uint8_t>(i * 7 + 1);
        next[i] = static_cast<uint8_t>(i * 13 + 5);
    }
    Packet gen(OP_glGenBuffers);
    gen.u32(1).out(4);
    gl.send(gen);
    const uint32_t buffer = gl.u32();
    REQUIRE(buffer);
    gl.call(OP_glBindBuffer, {GL_ARRAY_BUFFER, buffer}, false);
    Packet bd(OP_glBufferData);
    bd.u32(GL_ARRAY_BUFFER).u32(kLen).in(data.data(), kLen).u32(GL_STATIC_DRAW);
    gl.send(bd);
    auto map_dma = [&](uint64_t gpa, uint32_t len) {
        Packet p(OP_glMapBufferRangeDMA);
        p.u32(GL_ARRAY_BUFFER).u32(0).u32(len).u32(GL_MAP_READ_BIT).u64(gpa);
        gl.send(p);
        CHECK(gl.renderer_version() == 1);  // decoded in order: the copy is done
    };
    auto unmap_dma = [&](uint64_t gpa, uint32_t len) {
        Packet p(OP_glUnmapBufferDMA);
        p.u32(GL_ARRAY_BUFFER).u32(0).u32(len).u32(GL_MAP_WRITE_BIT).u64(gpa).out(1);
        gl.send(p);
        return gl.bytes(1)[0];
    };
    uint8_t* mem = g_devmem.bytes.data();
    // Inside the device memory: the buffer's bytes land in place, and back.
    const uint64_t in_off = 0x3000;
    std::memset(mem + in_off, 0, kLen);
    map_dma(FakeDeviceMemory::kBase + in_off, kLen);
    REQUIRE(std::equal(data.begin(), data.end(), mem + in_off));

    // Past the end of the block: nothing written there or after it, nothing read.
    const uint64_t tail_off = FakeDeviceMemory::kSize - kLen / 2;
    std::memset(mem + tail_off, 0x33, kLen / 2);
    map_dma(FakeDeviceMemory::kBase + tail_off, kLen);
    CHECK(g_devmem.canary_intact());
    CHECK(std::all_of(mem + tail_off, mem + FakeDeviceMemory::kSize, [](uint8_t b) { return b == 0x33; }));
    CHECK(unmap_dma(FakeDeviceMemory::kBase + tail_off, kLen) == 0);  // GL_FALSE
    CHECK(unmap_dma(0x1000, kLen) == 0);                              // no memory there
    std::memset(mem + in_off, 0, kLen);
    map_dma(FakeDeviceMemory::kBase + in_off, kLen);
    CHECK(std::equal(data.begin(), data.end(), mem + in_off));  // the buffer is unchanged

    // Inside: the guest's bytes go into the buffer.
    std::memcpy(mem + in_off, next.data(), kLen);
    CHECK(unmap_dma(FakeDeviceMemory::kBase + in_off, kLen) == 1);  // GL_TRUE
    std::memset(mem + in_off + kLen, 0, kLen);
    map_dma(FakeDeviceMemory::kBase + in_off + kLen, kLen);
    CHECK(std::equal(next.begin(), next.end(), mem + in_off + kLen));
    CHECK(g_devmem.canary_intact());

    CHECK(gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
    ref.close();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(5000) == 0);
}

// ---- the fault signals of the renderer's threads ----------------------------------

namespace {

constexpr int kFaultSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP};

struct FaultProbe {
    pthread_t main_thread{};
    std::atomic<bool> ran{false};
    pthread_t thread{};  // the probe's (set before ran)
    bool fault = false;
} g_fault_probe;

void say(const char* s)
{
    if (write(2, s, std::strlen(s)) < 0) return;
}

// The probe's thread (not this program's): its blocked signals of the fault
// signals and SIGALRM, its name, on standard error; then, if asked, its
// fault: an unmapped address the optimizer cannot see
void fault_probe()
{
    g_fault_probe.thread = pthread_self();
    g_fault_probe.ran.store(true);
    sigset_t s;
    sigemptyset(&s);
    pthread_sigmask(SIG_SETMASK, nullptr, &s);
    char name[64] = {};
    pthread_getname_np(pthread_self(), name, sizeof(name));
    std::string line = std::string("fault-signals: probe on ") +
                       (pthread_equal(pthread_self(), g_fault_probe.main_thread) ? "the test's thread"
                                                                                 : "a renderer's thread") +
                       " \"" + name + "\"; blocked:";
    const std::pair<int, const char*> named[] = {{SIGSEGV, "SIGSEGV"}, {SIGBUS, "SIGBUS"}, {SIGILL, "SIGILL"},
                                                 {SIGFPE, "SIGFPE"},   {SIGTRAP, "SIGTRAP"}, {SIGALRM, "SIGALRM"}};
    for (const auto& [sig, sig_name] : named) {
        if (sigismember(&s, sig) == 1) line += std::string(" ") + sig_name;
    }
    line += "\n";
    say(line.c_str());
    if (g_fault_probe.fault) {
        static volatile uintptr_t unmapped = 8;
        *reinterpret_cast<volatile int*>(unmapped) = 1;
    }
}

// The status of a process whose fault handler ran
constexpr int kFaultReported = 70;

// As the runtime's handler, the report, then the process's end (by its
// status: the default action would make a crash report of each run)
void on_probe_fault(int sig, siginfo_t* si, void*)
{
    say(sig == SIGSEGV ? "fault-signals: fault reported: SIGSEGV" : "fault-signals: fault reported: another signal");
    say(si->si_addr == reinterpret_cast<void*>(8) ? " at address 0x8" : " at another address");
    say(g_fault_probe.ran.load() && pthread_equal(pthread_self(), g_fault_probe.thread) ? " on the probe's thread\n"
                                                                                        : " on another thread\n");
    _exit(kFaultReported);
}

// A renderer started from a thread with the host threads' mask (every
// signal blocked but, with faults_reported, the fault signals, as the
// runtime's host_thread_signal_mask() with set_host_thread_faults(true));
// the render thread runs the probe when it looks up the pixels of a DMA
// update, and with faults_reported faults there
void fault_signals_child(bool faults_reported)
{
    sigset_t mask;
    sigfillset(&mask);
    if (faults_reported) {
        for (int s : kFaultSignals) sigdelset(&mask, s);
    }
    pthread_sigmask(SIG_SETMASK, &mask, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = on_probe_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    REQUIRE(sigaction(SIGSEGV, &sa, nullptr) == 0 && sigaction(SIGBUS, &sa, nullptr) == 0);
    g_fault_probe.main_thread = pthread_self();
    g_fault_probe.fault = faults_reported;
    g_dma_probe.store(fault_probe);

    REQUIRE(start_renderer(true) == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GuestPipe pipe;
    Gl gl(pipe);
    open_gl(pipe, gl, puid);
    const uint32_t cb = gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(cb);
    GuestPipe ref;
    REQUIRE(ref.connect("refcount"));
    REQUIRE(ref.write_all(&cb, 4));
    // the render thread's lookup of the pixels: the probe (and its fault)
    CHECK(gl.color_buffer_dma(OP_rcUpdateColorBufferDMA, cb, kW, kH, kProbeGpa) == 0);
    CHECK(g_fault_probe.ran.load());
    CHECK(!faults_reported);  // not reached: the fault ended the process
    ref.close();
    pipe.close();
    proc.close();
    CHECK(g_api.teardown(5000) == 0);
}

struct ChildRun {
    bool ended = false;  // within the deadline (killed otherwise)
    int status = 0;
    std::string output;  // standard output and error
};

// This program's case `name` in a child process (spawned: the renderer's
// libraries are not safe to use after a fork), its standard output and
// error captured; killed when it has not ended after `deadline`
ChildRun run_child(const char* name, std::chrono::seconds deadline)
{
    ChildRun r;
    int fds[2];
    if (pipe(fds) != 0) return r;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
    posix_spawn_file_actions_adddup2(&actions, fds[1], 2);
    posix_spawn_file_actions_addclose(&actions, fds[1]);
    std::vector<std::string> args = {g_opt.self, "--lib", g_opt.lib, "--out", g_opt.out_dir, name};
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int spawned = posix_spawn(&pid, g_opt.self.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (spawned != 0) {
        close(fds[0]);
        r.output = std::string("posix_spawn: ") + std::strerror(spawned) + "\n";
        return r;
    }
    const auto end = std::chrono::steady_clock::now() + deadline;
    bool eof = false;
    for (;;) {
        if (!eof) {
            pollfd p{fds[0], POLLIN, 0};
            if (poll(&p, 1, 100) > 0) {
                char buf[4096];
                const ssize_t n = read(fds[0], buf, sizeof(buf));
                if (n > 0) r.output.append(buf, static_cast<size_t>(n));
                if (n == 0) eof = true;
            }
        } else {
            usleep(100000);
        }
        const pid_t w = waitpid(pid, &r.status, WNOHANG);
        if (w == pid) {
            r.ended = true;
            break;
        }
        if (std::chrono::steady_clock::now() >= end) {
            kill(pid, SIGKILL);
            waitpid(pid, &r.status, 0);
            break;
        }
    }
    // what the child (or a process it left) still wrote, without waiting
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    char buf[4096];
    for (ssize_t n; (n = read(fds[0], buf, sizeof(buf))) > 0;) r.output.append(buf, static_cast<size_t>(n));
    close(fds[0]);
    return r;
}

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

void show_child(const char* name, const ChildRun& c)
{
    std::fprintf(stderr, "---- %s: %s", name, c.ended ? "ended, " : "killed at the deadline, ");
    if (WIFSIGNALED(c.status)) {
        std::fprintf(stderr, "signal %d\n", WTERMSIG(c.status));
    } else {
        std::fprintf(stderr, "status %d\n", WEXITSTATUS(c.status));
    }
    std::fprintf(stderr, "%s---- end of %s\n", c.output.c_str(), name);
}

}  // namespace

TEST(fault_signals_child_reported)
{
    fault_signals_child(true);
}

TEST(fault_signals_child_kept)
{
    fault_signals_child(false);
}

// A thread the renderer starts keeps the fault signals (SIGSEGV, SIGBUS,
// SIGILL, SIGFPE, SIGTRAP) as the thread that started it had them, and
// blocks the other signals (SIGALRM): from a thread that leaves them
// unblocked (the runtime's host threads once their faults are reported) a
// render thread's fault runs the process's handler on that thread, which
// reports it and ends the process; from a thread that blocks them they
// stay blocked. Each in a child process (the renderer is once per
// process), killed after 60 s (without the handler a render thread on
// Darwin takes its fault again for ever).
TEST(fault_signals)
{
    REQUIRE(!g_opt.self.empty());
    {
        const ChildRun c = run_child("fault_signals_child_reported", 60s);
        const bool ok =
            c.ended && WIFEXITED(c.status) && WEXITSTATUS(c.status) == kFaultReported &&
            contains(c.output, "fault-signals: probe on a renderer's thread \"") &&
            contains(c.output, "\"; blocked: SIGALRM\n") &&
            contains(c.output, "fault-signals: fault reported: SIGSEGV at address 0x8 on the probe's thread\n");
        CHECK(ok);
        if (!ok) show_child("faults reported", c);
    }
    {
        const ChildRun c = run_child("fault_signals_child_kept", 60s);
        const bool ok = c.ended && WIFEXITED(c.status) && WEXITSTATUS(c.status) == 0 &&
                        contains(c.output, "fault-signals: probe on a renderer's thread \"") &&
                        contains(c.output, "\"; blocked: SIGSEGV SIGBUS SIGILL SIGFPE SIGTRAP SIGALRM\n");
        CHECK(ok);
        if (!ok) show_child("faults blocked", c);
    }
}

TEST(environment)
{
    // With the variables already as the renderer needs them, van_gfx_init()
    // writes nothing (setenv() races getenv() on other threads; van_gfx.h):
    // each still points into the string putenv() installed.
    static char headless[] = "ANDROID_EMU_HEADLESS=1";
    static char platform[] = "EGL_PLATFORM=surfaceless";
    REQUIRE(putenv(headless) == 0);
    REQUIRE(putenv(platform) == 0);
    REQUIRE(start_renderer() == 0);
    CHECK(std::getenv("ANDROID_EMU_HEADLESS") == headless + std::strlen("ANDROID_EMU_HEADLESS="));
    CHECK(std::getenv("EGL_PLATFORM") == platform + std::strlen("EGL_PLATFORM="));
    CHECK(info().gles_major >= 2);
    CHECK(g_api.teardown(10000) == 0);
}

TEST(teardown_racing_opens)
{
    // Guests keep connecting "opengles" while the renderer stops: each
    // connection is refused, or served and then closed from the host (its
    // channel's event callback is in place before the renderer can stop
    // it); the teardown is bounded and every pipe is gone afterwards.
    REQUIRE(start_renderer() == 0);
    std::atomic<bool> done{false};
    std::atomic<int> served{0}, served_after{0}, refused{0}, unclosed{0};
    std::atomic<bool> down{false};
    std::vector<std::thread> guests;
    for (int t = 0; t < 4; t++) {
        guests.emplace_back([&] {
            std::unique_ptr<GuestPipe> open;
            for (int n = 0; n < 2000 && !done.load(); n++) {
                auto p = std::make_unique<GuestPipe>();
                const bool was_down = down.load();
                if (p->connect("opengles")) {
                    served++;
                    if (was_down) served_after++;
                    open = std::move(p);  // closes the previous one
                } else {
                    refused++;
                }
                std::this_thread::sleep_for(1ms);
            }
            if (open && !open->wait_host_closed(5s)) unclosed++;
        });
    }
    std::this_thread::sleep_for(150ms);
    CHECK(g_api.teardown(10000) == 0);
    down.store(true);
    std::this_thread::sleep_for(20ms);
    done.store(true);
    for (std::thread& t : guests) t.join();
    std::printf("served %d, refused %d\n", served.load(), refused.load());
    CHECK(served.load() > 0);
    CHECK(refused.load() > 0);
    CHECK(served_after.load() == 0);
    CHECK(unclosed.load() == 0);
    const VanGfxInfo i = info();
    CHECK(i.opengles_pipes == 0 && i.process_pipes == 0 && i.refcount_pipes == 0);
}

// The lifetime of the renderer's fences (EmulatedEglFenceSync) against
// its sync thread (gfx/README.md, Patches): a native fence F that the guest
// destroyed at once, while guest threads wait for it queued for the
// renderer's driver lock behind the sync thread's wait for a slow fence,
// must stay alive until the last of those waits ends, although the end of
// that slow wait moves the sync thread's timeline past F. The heap's
// per-thread caches are off in this case (GLIBC_TUNABLES): a write to a
// freed fence corrupts the free list that the next allocation of its size
// on F's connection reads.
TEST(sync_lifetime)
{
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    // A: the fence F; B: the slow fence G that the sync thread waits for;
    // C: fast fences; W: the guest threads that wait for F
    constexpr int kWaiters = 4;
    std::unique_ptr<Conn> a = open_conn(puid, 64, 64);
    std::unique_ptr<Conn> b = open_conn(puid, 512, 512);
    std::unique_ptr<Conn> c = open_conn(puid, 64, 64);
    std::vector<std::unique_ptr<Conn>> w;
    for (int i = 0; i < kWaiters; i++) w.push_back(open_conn(puid, 64, 64));

    // How many iterations make slow work on B take 300 ms (its fence's wait)
    const float n = calibrate(*b, 300ms).n;

    // 1. F on A: a native fence the host destroys once signaled, which the
    //    guest destroys at once (its eglDestroySyncKHR after the fd was
    //    duplicated). The sync thread's timeline keeps F for 16 of its
    //    steps.
    uint64_t thread = 0;
    const uint64_t f = create_sync(a->gl, true, true, &thread);
    REQUIRE(f && thread);
    CHECK(destroy_sync(a->gl, f) == 0);
    // 2. Fifteen fences on C, each waited for by the sync thread: its
    //    timeline takes 15 steps
    for (uint64_t i = 1; i <= 15; i++) {
        const uint64_t fi = create_sync(c->gl, true, true);
        REQUIRE(fi);
        trigger_wait(fi, thread, 1000 + i);
        REQUIRE(timeline_signalled(1000 + i, 10s));
        CHECK(destroy_sync(c->gl, fi) == 0);
    }
    // (each step follows its signal)
    std::this_thread::sleep_for(100ms);
    // 3. G after B's slow work: the sync thread waits for it holding the
    //    driver lock; its end is the 16th step, which drops the timeline's
    //    hold on F
    slow_work(*b, n);
    const uint64_t g = create_sync(b->gl, true, true);
    REQUIRE(g);
    trigger_wait(g, thread, 2000);
    std::this_thread::sleep_for(100ms);
    // 4. Guest threads wait for F meanwhile (eglClientWaitSyncKHR): each
    //    wait uses F from its lookup to its end, queued for the driver
    //    lock behind G's
    const auto t_w = std::chrono::steady_clock::now();
    std::vector<std::thread> waiters;
    std::vector<std::atomic<int32_t>> waited(kWaiters);
    for (int i = 0; i < kWaiters; i++) {
        waited[i].store(-1);
        waiters.emplace_back([&, i] {
            try {
                waited[i].store(client_wait_sync(w[i]->gl, f, 30000000000ull));
            } catch (const gfx_test::Abort&) {
            }
        });
    }
    const bool g_signalled = timeline_signalled(2000, 30s);
    const long long g_at =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t_w).count();
    for (std::thread& t : waiters) t.join();
    CHECK(g_signalled);
    std::printf("G signalled %lld ms after the waits for F began; their results:", g_at);
    for (int i = 0; i < kWaiters; i++) std::printf(" 0x%x", static_cast<unsigned>(waited[i].load()));
    std::printf("\n");
    for (int i = 0; i < kWaiters; i++) CHECK(waited[i].load() == EGL_CONDITION_SATISFIED_KHR);
    CHECK(destroy_sync(b->gl, g) == 0);

    // 5. Allocations of a fence's size on A go on: fences on A
    for (int i = 0; i < 64; i++) {
        const uint64_t s = create_sync(a->gl, false, false);
        REQUIRE(s);
        CHECK(client_wait_sync(a->gl, s, 5000000000ull) == EGL_CONDITION_SATISFIED_KHR);
        CHECK(destroy_sync(a->gl, s) == 0);
    }
    std::printf("64 fences after F\n");

    std::vector<Conn*> conns = {a.get(), b.get(), c.get()};
    for (auto& x : w) conns.push_back(x.get());
    for (Conn* x : conns) {
        CHECK(x->gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
        x->ref.close();
        x->pipe.close();
    }
    proc.close();
}

// ---- the GPU gate (gfx/README.md, The GPU gate) ------------------------------------

VanGfxGpuState gpu_state()
{
    VanGfxGpuState st{};
    st.struct_size = sizeof(st);
    REQUIRE(g_api.get_gpu_state(&st) == 0);
    return st;
}

#ifdef __APPLE__
// The GPU context kept: the probe checked it twice more (one check began
// after the call) and found no reset, and the renderer logged no loss
void check_gpu_kept()
{
    const uint64_t checks = gpu_state().checks;
    for (const auto until = std::chrono::steady_clock::now() + 5s;
         gpu_state().checks < checks + 2 && std::chrono::steady_clock::now() < until;)
        std::this_thread::sleep_for(20ms);
    const VanGfxGpuState st = gpu_state();
    if (st.lost) std::printf("the GPU context is lost: %s\n", st.reason);
    CHECK(st.checks >= checks + 2);
    CHECK(st.lost == 0);
    CHECK(logged("the GPU context was lost") == 0);
}
#endif

// The gate on a guest connection: the probe's context once a render thread
// showed the display; while closed no render thread decodes (a round trip
// of the guest's waits, a host composition), the library's readback and
// upload are refused and counted, a close waits for a batch inside and is
// bounded, a composition in a batch inside is composed and posted before
// the close returns, a close waits for work the GPU still runs (the
// probe's drain), an open lets the guest's commands through, and the GPU
// context is kept throughout. Hosts other than Apple's have no gate:
// refused.
TEST(gpu_pause)
{
    REQUIRE(g_api.set_gpu_paused && g_api.get_gpu_state && g_api.set_gpu_lost_callback);
    REQUIRE(start_renderer() == 0);
#ifndef __APPLE__
    CHECK(g_api.set_gpu_paused(1, 100) == -1);
    CHECK(g_api.set_gpu_paused(0, 0) == -1);
    CHECK(gpu_state().gate == 0);
    CHECK(gpu_state().probe == 0);
#else
    VanGfxGpuState st = gpu_state();
    CHECK(st.gate == 1 && st.closed == 0 && st.lost == 0);
    CHECK(st.probe == 0);  // no display seen yet
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    std::unique_ptr<Conn> a = open_conn(puid, kW, kH);
    a->gl.clear(0.0f, 0.0f, 1.0f);
    CHECK(post_and_wait(a->gl, a->cb, 0));
    // the probe's context, once a render thread showed it the display
    for (const auto until = std::chrono::steady_clock::now() + 5s;
         gpu_state().probe != 1 && std::chrono::steady_clock::now() < until;)
        std::this_thread::sleep_for(20ms);
    CHECK(gpu_state().probe == 1);

    // closed: nothing inside, so at once
    auto t0 = std::chrono::steady_clock::now();
    CHECK(g_api.set_gpu_paused(1, 2000) == 0);
    std::printf("closed in %lld ms\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                                                std::chrono::steady_clock::now() - t0)
                                                                .count()));
    st = gpu_state();
    CHECK(st.closed == 1 && st.closes == 1 && st.last_close_quiet == 1);
    // the library's own GPU users are refused
    std::vector<uint8_t> rgba(size_t{kW} * kH * 4);
    uint32_t w = 0, h = 0;
    CHECK(g_api.read_screen(rgba.data(), rgba.size(), &w, &h) == -1);
    std::vector<uint8_t> i420(i420_bytes(kW, kH), 128);
    CHECK(g_api.update_color_buffer(a->cb, kW, kH, i420.data(), i420.size()) == -1);
    CHECK(gpu_state().refused == 2);
    // the guest's commands wait: a clear and a round trip on its thread
    std::atomic<bool> answered{false};
    std::thread guest([&] {
        try {
            a->gl.clear(0.0f, 1.0f, 0.0f);
            (void)a->gl.renderer_version();
            answered.store(true);
        } catch (const gfx_test::Abort&) {
        }
    });
    std::this_thread::sleep_for(500ms);
    CHECK(!answered.load());
    st = gpu_state();
    std::printf("closed: %u waiting at the gate, %u inside\n", st.held, st.busy);
    CHECK(st.held >= 1 && st.busy == 0);
    // open: the round trip ends, the clear is drawn
    CHECK(g_api.set_gpu_paused(0, 0) == 0);
    guest.join();
    CHECK(answered.load());
    CHECK(gpu_state().closed == 0 && gpu_state().held_total >= 1);
    CHECK(a->gl.call(OP_rcFlushWindowColorBuffer, {a->surf}, true) == 0);
    const std::vector<uint8_t> green = a->gl.read_color_buffer(a->cb, kW, kH);
    CHECK(near(px(green, kW, kW / 2, kH / 2), 0, 255, 0));
    CHECK(g_api.read_screen(rgba.data(), rgba.size(), &w, &h) == 0);

    // host composition (patches/0004, apple/0004): a guest's rcCompose while
    // closed waits at the gate with its render thread (nothing composed, no
    // frame); after the open the post worker composes and the composed
    // target is posted
    const uint32_t target = a->gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(target);
    GuestPipe ref_target;
    REQUIRE(ref_target.connect("refcount") && ref_target.write_all(&target, 4));
    ComposeLayerWire layer{};
    layer.cb_handle = a->cb;
    layer.compose_mode = 2;  // DEVICE
    layer.frame[2] = static_cast<int32_t>(kW);
    layer.frame[3] = static_cast<int32_t>(kH);
    layer.crop[2] = static_cast<float>(kW);
    layer.crop[3] = static_cast<float>(kH);
    layer.blend_mode = 1;  // NONE
    layer.alpha = 1.0f;
    const std::vector<uint8_t> composition = compose_v2(target, {layer}, 1);
    CHECK(g_api.set_gpu_paused(1, 2000) == 0);
    uint64_t frames0 = frame_count();
    std::atomic<int32_t> composed{-1};
    std::thread composer([&] {
        try {
            composed.store(compose(a->gl, OP_rcCompose, composition));
        } catch (const gfx_test::Abort&) {
        }
    });
    std::this_thread::sleep_for(500ms);
    st = gpu_state();
    std::printf("closed: a composition %s, %u waiting at the gate, %u inside, frames %llu -> %llu\n",
                composed.load() == -1 ? "waits" : "ANSWERED", st.held, st.busy,
                static_cast<unsigned long long>(frames0), static_cast<unsigned long long>(frame_count()));
    CHECK(composed.load() == -1);
    CHECK(st.held >= 1 && st.busy == 0);
    CHECK(frame_count() == frames0);
    CHECK(g_api.set_gpu_paused(0, 0) == 0);
    composer.join();
    CHECK(composed.load() == 1);
    CHECK(frame_after(frames0, 10s));
    const std::vector<uint8_t> composed_green = a->gl.read_color_buffer(target, kW, kH);
    CHECK(near(px(composed_green, kW, kW / 2, kH / 2), 0, 255, 0));
    CHECK(last_frame() == composed_green);

    // a batch inside (a client wait for slow work's fence) is waited for,
    // and no longer than the bound
    const SlowWork work = calibrate(*a, 250ms);
    const float n = work.n;
    slow_work(*a, n);
    const uint64_t s = create_sync(a->gl, false, false);
    REQUIRE(s);
    std::atomic<int32_t> waited{-1};
    std::thread waiter([&] {
        try {
            waited.store(client_wait_sync(a->gl, s, 20000000000ull));
        } catch (const gfx_test::Abort&) {
        }
    });
    std::this_thread::sleep_for(50ms);
    t0 = std::chrono::steady_clock::now();
    const int busy = g_api.set_gpu_paused(1, 60);
    const auto took = std::chrono::steady_clock::now() - t0;
    std::printf("close with a batch inside, bound 60 ms: %d in %lld ms\n", busy,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(took).count()));
    CHECK(busy == VAN_GFX_GPU_E_BUSY);
    CHECK(took < 1000ms);
    CHECK(gpu_state().closed == 1 && gpu_state().last_close_quiet == 0);
    // closed again with time enough: the batch ends, the close returns 0
    CHECK(g_api.set_gpu_paused(1, 10000) == 0);
    waiter.join();
    CHECK(waited.load() == EGL_CONDITION_SATISFIED_KHR);
    CHECK(g_api.set_gpu_paused(0, 0) == 0);
    CHECK(destroy_sync(a->gl, s) == 0);
    check_gpu_kept();

    // a host composition in the batch that a close finds inside (rcCompose
    // behind a client wait, in one write; the wait's fence is a clear of
    // A's that the GPU runs after slow work of another connection's, B,
    // which is no layer): the post worker composes for the render thread
    // inside the gate, and the close returns 0 once the batch, its
    // composition and the post of the composed target ended
    std::unique_ptr<Conn> b = open_conn(puid, kW, kH);
    slow_work(*b, n);
    (void)b->gl.renderer_version();  // decoded: B's draws are on the GPU
    a->gl.clear(0.0f, 0.0f, 1.0f);
    CHECK(a->gl.call(OP_rcFlushWindowColorBuffer, {a->surf}, true) == 0);
    const uint64_t s3 = create_sync(a->gl, false, false);
    REQUIRE(s3);
    {
        Packet wait(OP_rcClientWaitSyncKHR);
        wait.u64(s3).i32(EGL_SYNC_FLUSH_COMMANDS_BIT_KHR).u64(20000000000ull);
        Packet comp(OP_rcCompose);
        comp.u32(static_cast<uint32_t>(composition.size()))
            .in(composition.data(), static_cast<uint32_t>(composition.size()));
        std::vector<uint8_t> both = wait.data();
        const std::vector<uint8_t>& second = comp.data();
        both.insert(both.end(), second.begin(), second.end());
        REQUIRE(a->pipe.write_all(both.data(), both.size()));
    }
    std::this_thread::sleep_for(50ms);
    uint64_t surface0 = 0;
    {
        std::lock_guard lock(g_surfaces.mu);
        surface0 = g_surfaces.frame;
    }
    t0 = std::chrono::steady_clock::now();
    CHECK(g_api.set_gpu_paused(1, 10000) == 0);
    std::printf("close with a composition in the batch inside: %lld ms\n",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - t0)
                                           .count()));
    CHECK(gpu_state().last_close_quiet == 1);
    // both answered before the close returned (the replies wait in the pipe)
    CHECK(static_cast<int32_t>(a->gl.u32()) == EGL_CONDITION_SATISFIED_KHR);
    CHECK(static_cast<int32_t>(a->gl.u32()) == 1);
    CHECK(g_api.set_gpu_paused(0, 0) == 0);
    // the composed target's surface (blitted by the post on the render
    // thread inside; the frame loop's readback for present is refused
    // while the gate is closed, the surface is not)
    {
        std::unique_lock lock(g_surfaces.mu);
        CHECK(g_surfaces.cv.wait_for(lock, 10s, [&] { return g_surfaces.frame > surface0; }));
    }
    const std::vector<uint8_t> composed_blue = a->gl.read_color_buffer(target, kW, kH);
    CHECK(near(px(composed_blue, kW, kW / 2, kH / 2), 0, 0, 255));
    {
        std::lock_guard lock(g_surfaces.mu);
        CHECK(g_surfaces.rgba == composed_blue);
    }
    CHECK(destroy_sync(a->gl, s3) == 0);
    CHECK(b->gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
    b->ref.close();
    b->pipe.close();
    check_gpu_kept();

    // slow work committed (flushed, its fence made) and nothing inside the
    // gate: the close returns only once the GPU finished it (the probe's
    // clear and glFinish after it on the display's queue), and its fence
    // has signalled when the gate opens
    slow_work(*a, n);
    const uint64_t s2 = create_sync(a->gl, false, false);
    REQUIRE(s2);
    t0 = std::chrono::steady_clock::now();
    CHECK(g_api.set_gpu_paused(1, 5000) == 0);
    const auto drained = std::chrono::steady_clock::now() - t0;
    std::printf("close after committed slow work: %lld ms (the work: %lld ms)\n",
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(drained).count()),
                static_cast<long long>(work.took.count()));
    CHECK(gpu_state().last_close_quiet == 1);
    // a close that does not wait for the GPU returns at once; the work's
    // time varies with the GPU's clock and other processes' work (half of
    // the calibration's and less)
    CHECK(drained >= work.took / 4);
    CHECK(g_api.set_gpu_paused(0, 0) == 0);
    CHECK(client_wait_sync(a->gl, s2, 0) == EGL_CONDITION_SATISFIED_KHR);
    CHECK(destroy_sync(a->gl, s2) == 0);
    check_gpu_kept();

    CHECK(a->gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
    ref_target.close();
    a->ref.close();
    a->pipe.close();
    proc.close();
#endif
}

#ifdef __APPLE__
constexpr uint32_t OP_rcWaitSyncKHR = 10036;  // renderControl.in: (sync, flags), no reply

// A guest's GPU work as Android's: A draws, fences its draw (rcCreateSyncKHR)
// and posts, every other round through host composition (with
// `composition` set: rcCompose of its color buffer into a target, which the
// post worker composes and the renderer posts) instead of rcFBPost; B waits
// on the GPU for A's latest fence (rcWaitSyncKHR: glWaitSync, as the
// translator waits for an EGL image's fence) and draws. A command buffer of
// A's that Metal refuses loses its fence's signal, and B's next buffer then
// waits for it forever.
struct GpuLoad {
    std::unique_ptr<Conn> a, b;
    std::vector<uint8_t> composition;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> fence{0};
    std::atomic<uint64_t> a_rounds{0}, b_rounds{0}, composed{0}, compose_failed{0};
    std::atomic<bool> failed{false};
    std::thread ta, tb;

    void start()
    {
        ta = std::thread([this] {
            try {
                uint64_t last = 0;
                while (!stop.load()) {
                    slow_draw(*a, 4);
                    const uint64_t s = create_sync(a->gl, false, false);
                    fence.store(s);
                    if (!composition.empty() && a_rounds.load() % 2) {
                        if (compose(a->gl, OP_rcCompose, composition) == 1) {
                            composed.fetch_add(1);
                        } else {
                            compose_failed.fetch_add(1);
                        }
                    } else {
                        a->gl.call(OP_rcFBPost, {a->cb}, false);
                    }
                    if (last) destroy_sync(a->gl, last);
                    last = s;
                    a_rounds.fetch_add(1);
                }
                fence.store(0);
                if (last) destroy_sync(a->gl, last);
            } catch (const gfx_test::Abort&) {
                failed.store(true);
            }
        });
        tb = std::thread([this] {
            try {
                while (!stop.load()) {
                    if (const uint64_t s = fence.load()) {
                        Packet p(OP_rcWaitSyncKHR);
                        p.u64(s).i32(0);
                        b->gl.send(p);
                    }
                    slow_draw(*b, 4);
                    (void)b->gl.renderer_version();
                    b_rounds.fetch_add(1);
                }
            } catch (const gfx_test::Abort&) {
                failed.store(true);
            }
        });
    }
    void join()
    {
        stop.store(true);
        ta.join();
        tb.join();
    }
    uint64_t rounds() const { return a_rounds.load() + b_rounds.load(); }
};

bool rounds_grow(const GpuLoad& load, std::chrono::milliseconds timeout)
{
    const uint64_t r0 = load.rounds();
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (load.rounds() >= r0 + 10) return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

// What iOS does to an application in the background, on the Mac: Metal
// refuses its command buffers (MTLCommandBufferErrorNotPermitted). Without
// the gate the guest's GL work reaches Metal while refused; with the gate
// closed first nothing does, through five background stays of the guest's
// GPU load above (fences and GPU waits across connections, host
// composition's posts: no composition while closed), and afterwards no
// command buffer failed, the GPU context is not lost, compositions went on
// and none failed, fences signal and draws land.
TEST(gpu_refusal)
{
    REQUIRE(g_api.set_gpu_paused && g_api.get_gpu_state);
    REQUIRE(van_mtl_refuse_install() == 1);
    REQUIRE(start_renderer() == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    GpuLoad load;
    load.a = open_conn(puid, kW, kH);
    load.b = open_conn(puid, 64, 64);
    // A's host composition: its color buffer as one device layer of a target
    const uint32_t target = load.a->gl.call(OP_rcCreateColorBuffer, {kW, kH, GL_RGBA}, true);
    REQUIRE(target);
    GuestPipe ref_target;
    REQUIRE(ref_target.connect("refcount") && ref_target.write_all(&target, 4));
    ComposeLayerWire layer{};
    layer.cb_handle = load.a->cb;
    layer.compose_mode = 2;  // DEVICE
    layer.frame[2] = static_cast<int32_t>(kW);
    layer.frame[3] = static_cast<int32_t>(kH);
    layer.crop[2] = static_cast<float>(kW);
    layer.crop[3] = static_cast<float>(kH);
    layer.blend_mode = 1;  // NONE
    layer.alpha = 1.0f;
    load.composition = compose_v2(target, {layer}, 1);

    // the gate open: draws reach Metal while it refuses (draws and
    // flushes only: no fence of them is waited for)
    uint64_t refused0 = 0, failed0 = 0;
    van_mtl_refuse_set(VAN_MTL_ERROR_NOT_PERMITTED, 0);
    const auto until = std::chrono::steady_clock::now() + 300ms;
    while (std::chrono::steady_clock::now() < until) {
        slow_draw(*load.a, 4);
        (void)load.a->gl.renderer_version();
    }
    van_mtl_refuse_set(0, 0);
    van_mtl_refuse_counts(&refused0, &failed0);
    std::printf("the gate open, 300 ms refused: %llu command buffers refused\n",
                static_cast<unsigned long long>(refused0));
    CHECK(refused0 > 0);

    // VAN_GFX_TEST_NO_GATE=1: the stays without the gate, as before it
    // (the case then fails: what it shows is the failure the gate prevents)
    const bool gate = !std::getenv("VAN_GFX_TEST_NO_GATE");
    load.start();
    REQUIRE(rounds_grow(load, 10s));
    for (int cycle = 1; cycle <= 5; cycle++) {
        // inactive: the gate closes; the background: Metal refuses
        const auto t0 = std::chrono::steady_clock::now();
        const int rc = gate ? g_api.set_gpu_paused(1, 2000) : 0;
        const long long close_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        CHECK(rc == 0);
        uint64_t refused1 = 0, failed1 = 0;
        van_mtl_refuse_counts(&refused1, &failed1);
        van_mtl_refuse_set(VAN_MTL_ERROR_NOT_PERMITTED, 0);
        std::this_thread::sleep_for(100ms);
        const uint64_t r1 = load.rounds();
        const uint64_t c1 = load.composed.load();
        std::this_thread::sleep_for(900ms);
        const uint64_t r2 = load.rounds();
        const uint64_t c2 = load.composed.load();
        uint64_t refused2 = 0, failed2 = 0;
        van_mtl_refuse_counts(&refused2, &failed2);
        // active again: Metal takes buffers, then the gate opens
        van_mtl_refuse_set(0, 0);
        CHECK(!gate || g_api.set_gpu_paused(0, 0) == 0);
        const bool grew = rounds_grow(load, 10s);
        std::printf("cycle %d: closed in %lld ms, %llu buffers refused in the background, guest rounds %llu -> %llu "
                    "(compositions %llu -> %llu) while closed, %s after the open\n",
                    cycle, close_ms, static_cast<unsigned long long>(refused2 - refused1),
                    static_cast<unsigned long long>(r1), static_cast<unsigned long long>(r2),
                    static_cast<unsigned long long>(c1), static_cast<unsigned long long>(c2),
                    grew ? "going on" : "STALLED");
        CHECK(refused2 == refused1);
        CHECK(r2 == r1);
        CHECK(c2 == c1);
        CHECK(grew);
    }
    load.join();
    CHECK(!load.failed.load());
    // host composition went on through the stays: composed and posted,
    // none failed
    std::printf("host compositions: %llu composed and posted, %llu failed\n",
                static_cast<unsigned long long>(load.composed.load()),
                static_cast<unsigned long long>(load.compose_failed.load()));
    CHECK(load.composed.load() >= 10);
    CHECK(load.compose_failed.load() == 0);
    // the GPU after the stays: a fence signals, a clear lands
    Conn& a = *load.a;
    if (gpu_state().lost) {
        std::printf("the GPU context is lost: %s\n", gpu_state().reason);
        CHECK(!gpu_state().lost);
        return;  // (a lost device answers no wait)
    }
    a.gl.clear(1.0f, 0.0f, 0.0f);
    const uint64_t s = create_sync(a.gl, false, false);
    REQUIRE(s);
    CHECK(client_wait_sync(a.gl, s, 2000000000ull) == EGL_CONDITION_SATISFIED_KHR);
    CHECK(destroy_sync(a.gl, s) == 0);
    CHECK(a.gl.call(OP_rcFlushWindowColorBuffer, {a.surf}, true) == 0);
    const std::vector<uint8_t> red = a.gl.read_color_buffer(a.cb, kW, kH);
    CHECK(near(px(red, kW, kW / 2, kH / 2), 255, 0, 0));
    std::this_thread::sleep_for(1500ms);  // a probe's check after the last open
    uint64_t refused = 0, failed = 0;
    van_mtl_refuse_counts(&refused, &failed);
    const VanGfxGpuState st = gpu_state();
    std::printf("after 5 stays: %llu buffers failed on the GPU, GPU context %s, %llu probe checks, %d fence errors, "
                "%llu waits at the gate\n",
                static_cast<unsigned long long>(failed), st.lost ? "LOST" : "kept",
                static_cast<unsigned long long>(st.checks), g_fence_errors.load(),
                static_cast<unsigned long long>(st.held_total));
    CHECK(failed == 0);
    CHECK(st.lost == 0);
    CHECK(st.checks > 0);
    CHECK(g_fence_errors.load() == 0);
    CHECK(st.closes == 5);

    ref_target.close();
    for (Conn* c : {load.a.get(), load.b.get()}) {
        CHECK(c->gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
        c->ref.close();
        c->pipe.close();
    }
    proc.close();
}

// A guest connection and a guest process that go while the gate is closed
// and Metal refuses (a guest app that dies while the iOS app is in the
// background): the connection's render thread leaves with a draw it never
// flushed, so its end (its context unbound and destroyed) would commit it;
// the process's cleanup (its window surfaces and color buffers, the
// cleanup's own contexts bound) comes after its render threads ended. Both
// wait at the closed gate: no buffer refused while closed, the teardowns
// done after the open, no buffer failed and the GPU context kept.
// VAN_GFX_TEST_NO_GATE=1 skips the gate (the case then shows what reaches
// Metal without it).
TEST(gpu_refusal_teardown)
{
    REQUIRE(g_api.set_gpu_paused && g_api.get_gpu_state);
    REQUIRE(van_mtl_refuse_install() == 1);
    REQUIRE(start_renderer() == 0);
    const bool gate = !std::getenv("VAN_GFX_TEST_NO_GATE");
    const auto draw_unflushed = [](Conn& c) {
        Packet u(OP_glUniform1f);
        u.i32(c.loop).f32(4);
        c.gl.send(u);
        c.gl.call(OP_glDrawArrays, {GL_TRIANGLES, 0, 3}, false);
        (void)c.gl.renderer_version();  // decoded (a round trip), not flushed
    };
    const auto refused = [] {
        uint64_t r = 0, f = 0;
        van_mtl_refuse_counts(&r, &f);
        return r;
    };

    // 1. a connection's end: its thread unbinds a context with a draw in it
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    std::unique_ptr<Conn> x = open_conn(puid, kW, kH);
    std::unique_ptr<Conn> keep = open_conn(puid, 64, 64);  // the process stays
    draw_unflushed(*x);
    CHECK(!gate || g_api.set_gpu_paused(1, 2000) == 0);
    const uint64_t r0 = refused();
    van_mtl_refuse_set(VAN_MTL_ERROR_NOT_PERMITTED, 0);
    x->pipe.close();
    std::this_thread::sleep_for(700ms);
    const uint64_t r1 = refused();
    van_mtl_refuse_set(0, 0);
    CHECK(!gate || g_api.set_gpu_paused(0, 0) == 0);
    std::printf("a connection gone while closed: %llu buffers refused\n", static_cast<unsigned long long>(r1 - r0));
    CHECK(r1 == r0);
    x->ref.close();

    // 2. a process's cleanup: its connection went while open, its window
    // surface and color buffers go with it
    GuestPipe proc2;
    const uint64_t puid2 = open_process(proc2);
    std::unique_ptr<Conn> y = open_conn(puid2, kW, kH);
    y->gl.clear(0.0f, 1.0f, 0.0f);
    CHECK(post_and_wait(y->gl, y->cb, 0));
    draw_unflushed(*y);
    y->pipe.close();
    std::this_thread::sleep_for(300ms);  // its render thread ended (the gate open)
    CHECK(!gate || g_api.set_gpu_paused(1, 2000) == 0);
    const uint64_t r2 = refused();
    van_mtl_refuse_set(VAN_MTL_ERROR_NOT_PERMITTED, 0);
    y->ref.close();
    proc2.close();
    std::this_thread::sleep_for(700ms);
    const uint64_t r3 = refused();
    van_mtl_refuse_set(0, 0);
    CHECK(!gate || g_api.set_gpu_paused(0, 0) == 0);
    std::printf("a process gone while closed: %llu buffers refused\n", static_cast<unsigned long long>(r3 - r2));
    CHECK(r3 == r2);

    // afterwards the GPU answers: a draw of the connection that stayed
    std::this_thread::sleep_for(1500ms);  // the teardowns, a probe's check
    keep->gl.clear(1.0f, 0.0f, 0.0f);
    const uint64_t s = create_sync(keep->gl, false, false);
    REQUIRE(s);
    CHECK(client_wait_sync(keep->gl, s, 2000000000ull) == EGL_CONDITION_SATISFIED_KHR);
    CHECK(destroy_sync(keep->gl, s) == 0);
    uint64_t r = 0, failed = 0;
    van_mtl_refuse_counts(&r, &failed);
    const VanGfxGpuState st = gpu_state();
    std::printf("afterwards: %llu buffers failed on the GPU, GPU context %s, %llu waits at the gate\n",
                static_cast<unsigned long long>(failed), st.lost ? "LOST" : "kept",
                static_cast<unsigned long long>(st.held_total));
    CHECK(failed == 0);
    CHECK(st.lost == 0);
    CHECK(!gate || st.held_total >= 2);
    CHECK(keep->gl.call(OP_rcMakeCurrent, {0, 0, 0}, true) == 1);
    keep->ref.close();
    keep->pipe.close();
    proc.close();
}

// A command buffer that fails on the GPU (as one waiting for a lost fence
// signal times out) loses ANGLE's Metal device for the process: the probe
// finds the GPU context lost within its check period, the state says so
// with the reason, and the lost callback runs once (and at once for a
// callback set afterwards).
struct LostCalls {
    std::mutex mu;
    std::condition_variable cv;
    int calls = 0;
    std::string reason;
} g_lost;

void on_gpu_lost(void*, const char* reason)
{
    {
        std::lock_guard lock(g_lost.mu);
        g_lost.calls++;
        g_lost.reason = reason ? reason : "";
    }
    g_lost.cv.notify_all();
}

TEST(gpu_lost)
{
    REQUIRE(g_api.set_gpu_paused && g_api.get_gpu_state && g_api.set_gpu_lost_callback);
    REQUIRE(van_mtl_refuse_install() == 1);
    REQUIRE(start_renderer() == 0);
    CHECK(g_api.set_gpu_lost_callback(on_gpu_lost, nullptr) == 0);
    GuestPipe proc;
    const uint64_t puid = open_process(proc);
    std::unique_ptr<Conn> a = open_conn(puid, kW, kH);
    slow_draw(*a, 4);
    uint64_t s = create_sync(a->gl, false, false);
    CHECK(client_wait_sync(a->gl, s, 2000000000ull) == EGL_CONDITION_SATISFIED_KHR);
    CHECK(destroy_sync(a->gl, s) == 0);
    std::this_thread::sleep_for(1500ms);
    CHECK(gpu_state().lost == 0);
    CHECK(gpu_state().checks > 0);

    // the next command buffer fails: MTLCommandBufferErrorTimeout (the
    // guest then waits for nothing more: a GPU that lost its device may
    // never answer a wait)
    van_mtl_refuse_set(VAN_MTL_ERROR_TIMEOUT, 1);
    const auto t0 = std::chrono::steady_clock::now();
    slow_draw(*a, 4);
    bool called = false;
    {
        std::unique_lock lock(g_lost.mu);
        called = g_lost.cv.wait_for(lock, 5s, [] { return g_lost.calls > 0; });
    }
    const long long after =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    uint64_t refused = 0, failed = 0;
    van_mtl_refuse_counts(&refused, &failed);
    const VanGfxGpuState st = gpu_state();
    std::printf("one failed buffer (%llu refused): lost %u after %lld ms: %s\n", static_cast<unsigned long long>(refused),
                st.lost, after, st.reason);
    REQUIRE(called);
    CHECK(refused == 1);
    CHECK(st.lost == 1);
    CHECK(std::strlen(st.reason) > 0);
    {
        std::lock_guard lock(g_lost.mu);
        CHECK(g_lost.calls == 1);
        CHECK(g_lost.reason == st.reason);
    }
    // a callback set now is called at once; a close and an open still answer
    CHECK(g_api.set_gpu_lost_callback(on_gpu_lost, nullptr) == 0);
    {
        std::lock_guard lock(g_lost.mu);
        CHECK(g_lost.calls == 2);
    }
    const int closed = g_api.set_gpu_paused(1, 1000);
    CHECK(closed == 0 || closed == VAN_GFX_GPU_E_BUSY);
    CHECK(g_api.set_gpu_paused(0, 0) == 0);
    std::this_thread::sleep_for(1500ms);
    CHECK(gpu_state().lost == 1);
    {
        std::lock_guard lock(g_lost.mu);
        CHECK(g_lost.calls == 2);
    }
    a->ref.close();
    a->pipe.close();
    proc.close();
}
#endif

// This program's path (the cases that run a case in a child spawn it)
static std::string self_path()
{
    char buf[PATH_MAX + 1] = {};
#ifdef __APPLE__
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return "";
#else
    if (readlink("/proc/self/exe", buf, PATH_MAX) <= 0) return "";
#endif
    char real[PATH_MAX];
    return realpath(buf, real) ? real : buf;
}

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    g_opt.self = self_path();
    std::vector<char*> rest = {argv[0]};
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--lib" && i + 1 < argc) {
            g_opt.lib = argv[++i];
        } else if (a == "--expect-renderer" && i + 1 < argc) {
            g_opt.expect_renderer = argv[++i];
        } else if (a == "--out" && i + 1 < argc) {
            g_opt.out_dir = argv[++i];
        } else {
            rest.push_back(argv[i]);
        }
    }
    if (const char* scratch = std::getenv("VAN_TEST_SCRATCH"); scratch && g_opt.out_dir == ".") {
        g_opt.out_dir = scratch;
    }
    if (g_opt.lib.empty() || rest.size() != 2) {
        std::fprintf(stderr, "usage: %s --lib <libvan_gfx.so> [--expect-renderer s] [--out dir] <case>\n",
                     argv[0]);
        return 2;
    }
    if (!load_api()) {
        std::fprintf(stderr, "libvan_gfx: missing or extra symbols\n");
        return 1;
    }
    const int rc = gfx_test::run_all(static_cast<int>(rest.size()), rest.data());
    // A failed case may leave the renderer running: stop it (idempotent)
    // before exit() runs gfxstream's static destructors; if it cannot be
    // stopped, leave without them.
    if (g_api.teardown(10000) != 0) {
        std::fflush(nullptr);
        std::_Exit(rc ? rc : 1);
    }
    return rc;
}
