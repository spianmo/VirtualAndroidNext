// SPDX-License-Identifier: GPL-2.0-or-later
//
// gfxstream renderer setup and lifetime (renderer.h).
#include "renderer.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <string_view>
#include <thread>

#include "gfxstream/host/features.h"
#include "render-utils/render_api.h"

// gfxstream's FrameBuffer, of which the prefix installs no header: the two
// members update_color_buffer() calls, as the backend library exports them
// (patches/0001-bound-guest-dma.patch adds updateColorBufferDma; HandleType
// and GLenum are 32-bit unsigned). Linking fails against a backend without
// them.
namespace gfxstream::host {
class FrameBuffer {
public:
    static FrameBuffer* getFB();
    bool updateColorBufferDma(uint32_t colorbuffer, int x, int y, int width, int height, uint32_t format,
                              uint32_t type, const void* pixels, uint64_t pixelsSize);
};
}  // namespace gfxstream::host
#ifdef __APPLE__
#include "gpu_probe.h"
#include "present_surface.h"

// gfx/patches/apple/0003-gpu-gate.patch: gfxstream's threads call enter
// before GPU work of theirs starts (holding none of its locks) and leave
// after it
extern "C" {
typedef void (*gfxstream_gpu_gate_fn_t)(void* ctx, int user);
void gfxstream_set_gpu_gate(gfxstream_gpu_gate_fn_t enter, gfxstream_gpu_gate_fn_t leave, void* ctx);
// gfx/patches/apple/0005-vulkan-on-moltenvk.patch: the Vulkan library
// (MoltenVK) the renderer loads, and whether it has Vulkan
void gfxstream_set_vulkan_library(const char* path);
int gfxstream_get_vulkan_device(char* name, size_t size);
}
#endif

namespace van::gfx {

namespace {

constexpr uint32_t kGlRgba = 0x1908;
constexpr uint32_t kGlUnsignedByte = 0x1401;

// gfxstream takes plain function pointers, so the board's callbacks live in
// globals (one renderer per process). They are cleared before the renderer
// stops, so a late call from a renderer thread does nothing.
VanGfxSyncHost g_sync{};
void* (*g_dma)(void*, uint64_t, uint64_t) = nullptr;
void* g_dma_opaque = nullptr;
int (*g_map_user)(void*, uint64_t, void*, uint64_t) = nullptr;
void (*g_unmap_user)(void*, uint64_t, uint64_t) = nullptr;
void* g_memory_opaque = nullptr;
std::atomic<bool> g_callbacks{false};

bool sync_device_exists()
{
    return g_sync.create_timeline && g_sync.create_fence && g_sync.timeline_inc &&
           g_sync.destroy_timeline && g_sync.register_trigger_wait;
}

uint64_t sync_create_timeline()
{
    return g_callbacks.load() && sync_device_exists() ? g_sync.create_timeline(g_sync.opaque) : 0;
}

int sync_create_fence(uint64_t timeline, uint32_t point)
{
    return g_callbacks.load() && sync_device_exists()
               ? g_sync.create_fence(g_sync.opaque, timeline, point)
               : -1;
}

void sync_timeline_inc(uint64_t timeline, uint32_t count)
{
    if (g_callbacks.load() && sync_device_exists()) g_sync.timeline_inc(g_sync.opaque, timeline, count);
}

void sync_destroy_timeline(uint64_t timeline)
{
    if (g_callbacks.load() && sync_device_exists()) g_sync.destroy_timeline(g_sync.opaque, timeline);
}

void sync_register_trigger_wait(gfxstream_sync_trigger_wait_t fn)
{
    if (g_callbacks.load() && sync_device_exists()) g_sync.register_trigger_wait(g_sync.opaque, fn);
}

// gfx/patches/0001-bound-guest-dma.patch: every DMA access asks for its size.
void* dma_host_addr(uint64_t gpa, uint64_t size)
{
    return g_callbacks.load() && g_dma && size ? g_dma(g_dma_opaque, gpa, size) : nullptr;
}

void dma_unlock(uint64_t) {}

// gfxstream's VM operations: only the guest-memory ones have a board side.
void vm_map_user_memory(uint64_t gpa, void* hva, uint64_t size)
{
    if (!g_callbacks.load() || !g_map_user) {
        gfx_log(VAN_GFX_LOG_ERROR, "renderer memory 0x%llx+0x%llx: no device memory to show it in",
            static_cast<unsigned long long>(gpa), static_cast<unsigned long long>(size));
        return;
    }
    if (g_map_user(g_memory_opaque, gpa, hva, size) != 0) {
        gfx_log(VAN_GFX_LOG_ERROR, "renderer memory 0x%llx+0x%llx: refused by the board",
            static_cast<unsigned long long>(gpa), static_cast<unsigned long long>(size));
    }
}

void vm_unmap_user_memory(uint64_t gpa, uint64_t size)
{
    if (g_callbacks.load() && g_unmap_user) g_unmap_user(g_memory_opaque, gpa, size);
}

// Unbounded (no size) and called by nothing at the pinned revision: none.
void* vm_lookup_user_memory(uint64_t) { return nullptr; }
void vm_register_vulkan_instance(uint64_t, const char*) {}
void vm_unregister_vulkan_instance(uint64_t) {}
void vm_set_skip_snapshot_save(bool) {}
void vm_set_skip_snapshot_save_reason(uint32_t) {}
void vm_set_snapshot_uses_vulkan() {}
void vm_add_crash_reporter_log(const char* message) { gfx_log(VAN_GFX_LOG_ERROR, "gfxstream: %s", message); }

bool shared_slots_on(const VanGfxConfig& cfg) { return cfg.shared_slots && cfg.dma_host_addr; }

#ifdef __APPLE__
GateUser gate_user(int user)
{
    // the patch's kinds; another (a newer patch's) waits as a batch would
    return user >= 0 && user < static_cast<int>(GateUser::Host) ? static_cast<GateUser>(user) : GateUser::RenderBatch;
}
#endif

// The library's own GPU user inside the gate (gpu_gate.h), or refused
class HostGpuUse {
public:
    explicit HostGpuUse(GpuGate& gate) : gate_(gate), in_(gate.try_enter()) {}
    ~HostGpuUse()
    {
        if (in_) gate_.leave(GateUser::Host);
    }
    HostGpuUse(const HostGpuUse&) = delete;
    HostGpuUse& operator=(const HostGpuUse&) = delete;
    explicit operator bool() const { return in_; }

private:
    GpuGate& gate_;
    bool in_;
};

void gfxstream_log(gfxstream_logging_level level, const char* file, int line, const char*,
                   const char* message)
{
    int ours = VAN_GFX_LOG_DEBUG;
    if (level <= GFXSTREAM_LOGGING_LEVEL_ERROR) {
        ours = VAN_GFX_LOG_ERROR;
    } else if (level == GFXSTREAM_LOGGING_LEVEL_WARNING) {
        ours = VAN_GFX_LOG_WARNING;
    } else if (level == GFXSTREAM_LOGGING_LEVEL_INFO) {
        ours = VAN_GFX_LOG_INFO;
    }
    const char* base = file ? std::strrchr(file, '/') : nullptr;
    gfx_log(ours, "gfxstream %s:%d: %s", base ? base + 1 : (file ? file : "?"), line,
        message ? message : "");
}

gfxstream_logging_level gfxstream_level(int ours)
{
    switch (ours) {
    case VAN_GFX_LOG_ERROR:
        return GFXSTREAM_LOGGING_LEVEL_ERROR;
    case VAN_GFX_LOG_INFO:
        return GFXSTREAM_LOGGING_LEVEL_INFO;
    case VAN_GFX_LOG_DEBUG:
        return GFXSTREAM_LOGGING_LEVEL_VERBOSE;
    default:
        return GFXSTREAM_LOGGING_LEVEL_WARNING;
    }
}

#ifdef __APPLE__
// cfg.vulkan_library as the renderer loads it: a path as it is, a file name
// in the directory of the image that holds gfxstream (the prefix's lib/, the
// app's renderer directory), as ANGLE beside it (apple/0001)
std::string vulkan_library_path(const char* library)
{
    std::string path = library;
    if (path.find('/') != std::string::npos) return path;
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&gfxstream_set_vulkan_library), &info) && info.dli_fname) {
        const std::string self = info.dli_fname;
        const size_t slash = self.rfind('/');
        if (slash != std::string::npos) path = self.substr(0, slash + 1) + path;
    }
    return path;
}
#endif

// Whether the renderer runs Vulkan on cfg.vulkan_library: an Apple host,
// and the board's memory hooks the guest's host-visible Vulkan memory needs
// (logged when refused)
bool vulkan_wanted(const VanGfxConfig& cfg)
{
    if (!cfg.vulkan_library || !*cfg.vulkan_library) return false;
#ifdef __APPLE__
    if (!shared_slots_on(cfg) || !cfg.map_user_memory || !cfg.unmap_user_memory) {
        gfx_log(VAN_GFX_LOG_ERROR,
            "Vulkan is off: %s needs shared slots, DMA and the renderer-memory hooks of the board",
            cfg.vulkan_library);
        return false;
    }
    return true;
#else
    gfx_log(VAN_GFX_LOG_WARNING, "Vulkan is off: no Vulkan library on this host (%s)", cfg.vulkan_library);
    return false;
#endif
}

// The feature set of a goldfish-pipe guest (gltransport=pipe) on a host
// without goldfish DMA or address-space graphics: what the stock emulator
// negotiates with API 33-37, minus those. Direct memory and the
// shared-slots allocator (which make ANDROID_EMU_read_color_buffer_dma)
// need goldfish_address_space's shared slots and DMA; Vulkan (with what
// the stock image's vulkan.ranchu negotiates: its advancedFeatures.ini)
// needs vulkan_wanted().
bool build_features(gfxstream::host::FeatureSet& f, const VanGfxConfig& cfg, bool vulkan)
{
#define VAN_FEATURE(name, value) GFXSTREAM_SET_BOOL_FEATURE_ON_CONDITION(&f, name, value)
    VAN_FEATURE(EglOnEgl, true);
#ifdef __linux__
    VAN_FEATURE(Surfaceless, true);
#endif
    VAN_FEATURE(AsyncComposeSupport, false);
    VAN_FEATURE(ExternalBlob, false);
    VAN_FEATURE(GlAsyncSwap, sync_device_exists());
    VAN_FEATURE(GlDirectMem, shared_slots_on(cfg));
    VAN_FEATURE(GlDma, false);
    VAN_FEATURE(GlDma2, false);
    VAN_FEATURE(GlPipeChecksum, false);
    VAN_FEATURE(GlProgramBinaryLinkStatus, false);
    VAN_FEATURE(GlesDynamicVersion, true);
    VAN_FEATURE(GrallocSync, false);
    VAN_FEATURE(GuestVulkanOnly, false);
    VAN_FEATURE(HasSharedSlotsHostMemoryAllocator, shared_slots_on(cfg));
    VAN_FEATURE(HostComposition, true);
    VAN_FEATURE(HwcMultiConfigs, true);
    VAN_FEATURE(Minigbm, false);
    VAN_FEATURE(NativeTextureDecompression, false);
    VAN_FEATURE(NoDelayCloseColorBuffer, false);
    VAN_FEATURE(RefCountPipe, true);
    VAN_FEATURE(SystemBlob, false);
    VAN_FEATURE(VirtioGpuFenceContexts, false);
    VAN_FEATURE(VirtioGpuNativeSync, false);
    VAN_FEATURE(VirtioGpuNext, false);
    VAN_FEATURE(Vulkan, vulkan);
    VAN_FEATURE(VulkanNullOptionalStrings, vulkan);
    VAN_FEATURE(VulkanIgnoredHandles, vulkan);
    VAN_FEATURE(VulkanQueueSubmitWithCommands, vulkan);
    VAN_FEATURE(VulkanBatchedDescriptorSetUpdate, vulkan);
    VAN_FEATURE(VulkanVirtualQueue, vulkan);
    VAN_FEATURE(Yuv420888ToNv21, false);
    VAN_FEATURE(YuvCache, true);
#undef VAN_FEATURE

    auto apply = [&f](const char* list, const char* reason) {
        if (!list) return true;
        std::string_view rest(list);
        while (!rest.empty()) {
            const size_t comma = rest.find(',');
            const std::string_view item = rest.substr(0, comma);
            if (!item.empty() && !f.processFeatureString(std::string(item), reason)) {
                gfx_log(VAN_GFX_LOG_ERROR, "bad feature override '%.*s' (%s)",
                    static_cast<int>(item.size()), item.data(), reason);
                return false;
            }
            rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        }
        return true;
    };
    return apply(cfg.feature_overrides, "VanGfxConfig.feature_overrides") &&
           apply(std::getenv("VAN_GFX_FEATURES"), "VAN_GFX_FEATURES");
}

}  // namespace

Renderer* Renderer::create(const VanGfxConfig& cfg)
{
    g_sync = cfg.sync;
    g_dma = cfg.dma_host_addr;
    g_dma_opaque = cfg.dma_opaque;
    g_map_user = cfg.map_user_memory;
    g_unmap_user = cfg.unmap_user_memory;
    g_memory_opaque = cfg.memory_opaque;
    g_callbacks.store(true);

#ifdef __linux__
    // Headless: gfxstream opens no X display (it reads ANDROID_EMU_HEADLESS
    // on Linux only), and Mesa's EGL needs the surfaceless platform to find
    // a GLES config without a display server; an explicit EGL_PLATFORM wins.
    // setenv() races getenv() on other threads, so the environment is
    // written only when it is not already so (van_gfx.h); Apple hosts never
    // write it.
    if (const char* v = std::getenv("ANDROID_EMU_HEADLESS"); !v || std::strcmp(v, "1") != 0) {
        setenv("ANDROID_EMU_HEADLESS", "1", 1);
    }
    if (!std::getenv("EGL_PLATFORM")) setenv("EGL_PLATFORM", "surfaceless", 0);
#endif

    gfxstream::host::FeatureSet features;
    const bool vulkan = vulkan_wanted(cfg);
    if (!build_features(features, cfg, vulkan)) {
        g_callbacks.store(false);
        return nullptr;
    }
#ifdef __APPLE__
    // MoltenVK as it is (no loader, no environment), or gfxstream's own
    // search when an override turns Vulkan on without a library
    const std::string vulkan_path = vulkan ? vulkan_library_path(cfg.vulkan_library) : std::string();
    gfxstream_set_vulkan_library(vulkan ? vulkan_path.c_str() : nullptr);
#endif

    auto* self = new Renderer;
    self->config_ = cfg;
    self->width_.store(cfg.display_width);
    self->height_.store(cfg.display_height);
    self->lib_ = gfxstream::initLibrary();
    gfxstream::RenderLib& lib = *self->lib_;
    lib.setLogger(gfxstream_log);
    lib.setLogLevel(gfxstream_level(cfg.min_log_level));
    // EGL on EGL with a GLES driver underneath (Mesa, NVIDIA EGL; ANGLE in
    // G1): gfxstream's "indirect" renderer. HOST means desktop GL and turns
    // on core-profile contexts and desktop-only readback formats.
    lib.setRenderer(SELECTED_RENDERER_ANGLE_INDIRECT);
    lib.setGuestAndroidApiLevel(static_cast<int>(cfg.guest_api_level));
    lib.setGrallocImplementation(GOLDFISH_GRALLOC);
    lib.setSyncDevice(sync_create_timeline, sync_create_fence, sync_timeline_inc,
                      sync_destroy_timeline, sync_register_trigger_wait, sync_device_exists);
    lib.setDmaOps(gfxstream_dma_ops{dma_host_addr, dma_unlock});
    gfxstream_vm_ops vm{};
    vm.map_user_memory = vm_map_user_memory;
    vm.unmap_user_memory = vm_unmap_user_memory;
    vm.unmap_user_memory_async = vm_unmap_user_memory;
    vm.lookup_user_memory = vm_lookup_user_memory;
    vm.register_vulkan_instance = vm_register_vulkan_instance;
    vm.unregister_vulkan_instance = vm_unregister_vulkan_instance;
    vm.set_skip_snapshot_save = vm_set_skip_snapshot_save;
    vm.set_skip_snapshot_save_reason = vm_set_skip_snapshot_save_reason;
    vm.set_snapshot_uses_vulkan = vm_set_snapshot_uses_vulkan;
    vm.add_crash_reporter_log = vm_add_crash_reporter_log;
    lib.setVmOps(vm);

    const int w = static_cast<int>(cfg.display_width);
    const int h = static_cast<int>(cfg.display_height);
    const int dpi = static_cast<int>(cfg.display_dpi);
    self->renderer_ = lib.initRenderer(w, h, features, false /* no subwindow */);
    if (!self->renderer_) {
        gfx_log(VAN_GFX_LOG_ERROR, "gfxstream could not create the renderer (%dx%d)", w, h);
        // The half-made RenderLib stays (gfxstream globals); the process
        // cannot try again.
        g_callbacks.store(false);
        return nullptr;
    }
    self->on_last_ref_ = lib.getOnLastColorBufferRef();
    lib.getGlesVersion(&self->gles_major_, &self->gles_minor_);
    const auto strings = self->renderer_->getHardwareStrings();
    self->vendor_ = strings.vendor;
    self->renderer_string_ = strings.renderer;
    self->version_ = strings.version;
    // render_control.cpp: read_color_buffer_dma = GlDirectMem && HasSharedSlotsHostMemoryAllocator
    self->read_color_buffer_dma_ =
        features.GlDirectMem.enabled() && features.HasSharedSlotsHostMemoryAllocator.enabled();
#ifdef __APPLE__
    // after a failed Vulkan start the renderer went on without it (0005)
    char device[128];
    self->vulkan_ = gfxstream_get_vulkan_device(device, sizeof device) != 0;
    if (self->vulkan_) self->vulkan_device_ = device;
    if (features.Vulkan.enabled() && !self->vulkan_)
        gfx_log(VAN_GFX_LOG_ERROR, "Vulkan is off: %s did not start (see above)",
            vulkan ? vulkan_path.c_str() : "gfxstream's Vulkan library");
#else
    // without the Apple patches a Vulkan that did not start fails the renderer
    self->vulkan_ = features.Vulkan.enabled();
#endif

    gfxstream::Renderer& r = *self->renderer_;
    r.setDisplayConfigs(0, w, h, dpi, dpi);
    r.setDisplayActiveConfig(0);
    r.setVsyncHz(static_cast<int>(cfg.refresh_hz));
    r.setMultiDisplay(0, 0, 0, cfg.display_width, cfg.display_height, cfg.display_dpi, true);
#ifdef __APPLE__
    // the post hook blits every post into a surface (present_surface.h)
    if (cfg.present_surface) self->surfaces_ = surfaces::start();
    if (cfg.present_surface && !self->surfaces_)
        gfx_log(VAN_GFX_LOG_ERROR, "the surface present path is off (see above)");
#else
    if (cfg.present_surface) gfx_log(VAN_GFX_LOG_WARNING, "present_surface: no host surfaces on this host");
#endif
#ifdef __APPLE__
    // The GPU gate and its probe (van_gfx_set_gpu_paused(); gpu_probe.h):
    // before any guest connection exists
    if (probe::start([self](const std::string& why) { self->gpu_lost(why); })) {
        gfxstream_set_gpu_gate(
            [](void* ctx, int user) {
                // a render thread has the renderer's display current: the probe's
                if (user == static_cast<int>(GateUser::RenderBatch)) probe::see_current_display();
                static_cast<Renderer*>(ctx)->gate_.enter(gate_user(user));
            },
            [](void* ctx, int user) { static_cast<Renderer*>(ctx)->gate_.leave(gate_user(user)); }, self);
        self->has_gate_ = true;
    } else {
        gfx_log(VAN_GFX_LOG_ERROR, "the GPU gate is off (see above)");
    }
#endif
    if (cfg.present || self->surfaces_) {
        self->listener_ = [self](const gfxstream::FrameBufferChangeEvent event) {
            if (event.change == gfxstream::FrameBufferChange::FrameReady) self->pacer_.post();
        };
        self->frame_thread_ = std::thread([self] { self->frame_loop(); });
        r.addListener(&self->listener_);
    }

    gfx_log(VAN_GFX_LOG_INFO,
        "renderer %dx%d dpi %d @%u Hz: %s / %s / %s, guest GLES %d.%d, sync %s, read color buffer DMA %s, "
        "Vulkan %s",
        w, h, dpi, cfg.refresh_hz, self->vendor_.c_str(), self->renderer_string_.c_str(),
        self->version_.c_str(), self->gles_major_, self->gles_minor_,
        sync_device_exists() ? "on" : "off", self->read_color_buffer_dma_ ? "on" : "off",
        self->vulkan_ ? (self->vulkan_device_.empty() ? "on" : self->vulkan_device_.c_str()) : "off");
    return self;
}

std::shared_ptr<gfxstream::RenderChannel> Renderer::create_channel(
    gfxstream::RenderChannel::EventCallback on_event)
{
    std::lock_guard lock(mu_);
    if (!renderer_) return nullptr;
    std::shared_ptr<gfxstream::RenderChannel> channel = renderer_->createRenderChannel();
    if (channel) channel->setEventCallback(std::move(on_event));
    return channel;
}

void Renderer::process_created(uint64_t puid)
{
    std::lock_guard lock(mu_);
    if (renderer_) renderer_->onGuestGraphicsProcessCreate(puid);
}

void Renderer::process_destroyed(uint64_t puid)
{
    std::lock_guard lock(mu_);
    if (renderer_) renderer_->cleanupProcGLObjects(puid);
}

void Renderer::color_buffer_unreferenced(uint32_t handle)
{
    std::lock_guard lock(mu_);
    if (renderer_ && on_last_ref_) on_last_ref_(handle);
}

void Renderer::fill_info(VanGfxInfo& info) const
{
    info.gles_major = gles_major_;
    info.gles_minor = gles_minor_;
    info.opengles_version =
        (static_cast<uint32_t>(gles_major_) << 16) | static_cast<uint32_t>(gles_minor_);
    std::snprintf(info.vendor, sizeof(info.vendor), "%s", vendor_.c_str());
    std::snprintf(info.renderer, sizeof(info.renderer), "%s", renderer_string_.c_str());
    std::snprintf(info.version, sizeof(info.version), "%s", version_.c_str());
    info.read_color_buffer_dma = read_color_buffer_dma_ ? 1 : 0;
    info.vulkan = vulkan_ ? 1 : 0;
    std::snprintf(info.vulkan_device, sizeof(info.vulkan_device), "%s", vulkan_device_.c_str());
}

bool Renderer::set_display(uint32_t width, uint32_t height, uint32_t dpi)
{
    // no readback of the old size meanwhile (read_mu_ before mu_, as there)
    std::lock_guard read_lock(read_mu_);
    std::lock_guard lock(mu_);
    if (!renderer_) return false;
    const int w = static_cast<int>(width);
    const int h = static_cast<int>(height);
    const int d = static_cast<int>(dpi);
    // config 0 is the one rcGetFBParam reads; the active config sets the
    // framebuffer's size and display 0's pose
    renderer_->setDisplayConfigs(0, w, h, d, d);
    renderer_->setDisplayActiveConfig(0);
    renderer_->setMultiDisplay(0, 0, 0, width, height, dpi, true);
    width_.store(width);
    height_.store(height);
    gfx_log(VAN_GFX_LOG_INFO, "display %ux%u dpi %u", width, height, dpi);
    return true;
}

bool Renderer::read_last_posted(std::vector<uint8_t>& out, uint32_t* width, uint32_t* height)
{
    // GPU work of the library's own: refused while the gate is closed
    const HostGpuUse gpu(gate_);
    if (!gpu) return false;
    std::lock_guard read_lock(read_mu_);
    gfxstream::RendererPtr renderer;
    {
        std::lock_guard lock(mu_);
        renderer = renderer_;
    }
    if (!renderer) return false;
    const AndroidVirtioGpuOps* ops = renderer->getVirtioGpuOps();
    const uint32_t handle = ops->get_last_posted_color_buffer();
    if (!handle) return false;
    // Display-sized: HWC posts (and composes into) display-sized buffers.
    const uint32_t w = width_.load();
    const uint32_t h = height_.load();
    out.assign(size_t{w} * h * 4, 0);
    ops->read_color_buffer(handle, 0, 0, static_cast<int>(w), static_cast<int>(h), kGlRgba,
                           kGlUnsignedByte, out.data());
    *width = w;
    *height = h;
    return true;
}

bool Renderer::update_color_buffer(uint32_t handle, uint32_t width, uint32_t height, const uint8_t* i420,
                                   size_t size)
{
    // GPU work of the library's own: refused while the gate is closed
    const HostGpuUse gpu(gate_);
    if (!gpu) return false;
    // under the read lock, as a read: stop() waits for it before the
    // renderer goes
    std::lock_guard read_lock(read_mu_);
    gfxstream::RendererPtr renderer;
    {
        std::lock_guard lock(mu_);
        renderer = renderer_;
    }
    if (!renderer) return false;
    // The bounded update of the guest's rcUpdateColorBufferDMA
    // (patches/0001-bound-guest-dma.patch): gfxstream sizes the read from
    // the color buffer's own format (a YUV color buffer's planes as its
    // converter uploads them, any other format width x height x 4 for the
    // RGBA passed) and refuses it, reading nothing, if that is more than
    // |size|; the virtio ops' update_color_buffer has no such bound. A YUV
    // color buffer takes its framework format's bytes whatever the GL format
    // says (the emulator's MediaHostRenderer passes RGBA too).
    gfxstream::host::FrameBuffer* fb = gfxstream::host::FrameBuffer::getFB();
    return fb && fb->updateColorBufferDma(handle, 0, 0, static_cast<int>(width), static_cast<int>(height), kGlRgba,
                                          kGlUnsignedByte, i420, uint64_t{size});
}

int Renderer::read_screen(uint8_t* rgba, size_t size, uint32_t* width, uint32_t* height)
{
    uint32_t w = width_.load(), h = height_.load();
    if (width) *width = w;
    if (height) *height = h;
    if (!rgba || size < size_t{w} * h * 4) return -1;
    std::vector<uint8_t> frame;
    if (!read_last_posted(frame, &w, &h)) return -1;
    // the display changed since the size above
    if (width) *width = w;
    if (height) *height = h;
    if (frame.size() > size) return -1;
    std::memcpy(rgba, frame.data(), frame.size());
    return 0;
}

void Renderer::frame_loop()
{
    std::vector<uint8_t> frame;
    for (;;) {
        const std::optional<uint64_t> number = pacer_.wait();
        if (!number) return;
#ifdef __APPLE__
        // the surface of the latest post, blitted before its FrameReady
        VanGfxSurfaceFrame sf{};
        if (surfaces_ && surfaces::latest(surface_frame_, &sf)) {
            surface_frame_ = sf.frame_number;
            config_.present_surface(config_.present_surface_opaque, &sf);
            surfaces::release(sf);
        }
#endif
        // Color buffers keep Android's layout: row 0 is the top of the screen.
        uint32_t w = 0, h = 0;
        if (config_.present && read_last_posted(frame, &w, &h)) {
            const VanGfxFrame f{0, w, h, w * 4, frame.data(), *number};
            config_.present(config_.present_opaque, &f);
        }
        pacer_.presented(*number);
    }
}

int Renderer::set_gpu_paused(bool paused, std::chrono::milliseconds timeout)
{
    std::lock_guard calls(gpu_calls_);
    {
        std::lock_guard lock(mu_);
        if (!renderer_) return -1;
    }
    if (!has_gate_) return -1;
#ifdef __APPLE__
    if (!paused) {
        const bool was = gate_.closed();
        gate_.open();
        // the GPU context after the stay (a probe's clear and glFinish)
        probe::check();
        if (was) gfx_log(VAN_GFX_LOG_INFO, "gpu: the gate is open");
        return 0;
    }
    const auto start = GpuGate::Clock::now();
    const auto deadline = start + timeout;
    const GpuGate::Closed closed = gate_.close(deadline);
    // what was committed before the gate closed finishes on the GPU: the
    // probe's buffer completes after it (one Metal queue per display)
    const probe::Drain drain = closed.quiet ? probe::drain(deadline) : probe::Drain::Timeout;
    const bool drained = closed.quiet && drain != probe::Drain::Timeout;
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(GpuGate::Clock::now() - start);
    last_close_ms_.store(static_cast<uint32_t>(std::min<int64_t>(took.count(), UINT32_MAX)));
    last_close_quiet_.store(drained ? 1 : 0);
    if (drain == probe::Drain::Done) {
        gfx_log(VAN_GFX_LOG_INFO, "gpu: the gate is closed, the GPU idle, in %lld ms (%u waiting at it)",
                static_cast<long long>(took.count()), closed.held);
        return 0;
    }
    if (drain == probe::Drain::Nothing) {
        gfx_log(VAN_GFX_LOG_INFO, "gpu: the gate is closed in %lld ms (%u waiting at it), nothing rendered yet",
                static_cast<long long>(took.count()), closed.held);
        return 0;
    }
    if (drain == probe::Drain::NoContext) {
        // (the state's probe 0)
        gfx_log(VAN_GFX_LOG_ERROR,
                "gpu: the gate is closed in %lld ms (%u waiting at it), but the probe has no context: the GPU was "
                "not waited for",
                static_cast<long long>(took.count()), closed.held);
        return 0;
    }
    if (!closed.quiet) {
        gfx_log(VAN_GFX_LOG_ERROR,
                "gpu: the gate is closed but %u renderer threads were still inside after %lld ms: their GPU work "
                "may come in the background",
                closed.busy, static_cast<long long>(took.count()));
    } else {
        gfx_log(VAN_GFX_LOG_ERROR, "gpu: the gate is closed but the GPU did not finish within %lld ms",
                static_cast<long long>(took.count()));
    }
    return VAN_GFX_GPU_E_BUSY;
#else
    (void)paused;
    (void)timeout;
    return -1;
#endif
}

void Renderer::gpu_state(VanGfxGpuState& out)
{
    const GpuGate::Stats st = gate_.stats();
    out.gate = has_gate_ ? 1 : 0;
    out.closed = st.closed ? 1 : 0;
    out.busy = st.busy;
    out.held = st.held;
    out.closes = st.closes;
    out.held_total = st.held_total;
    out.refused = st.refused;
    out.last_close_ms = last_close_ms_.load();
    out.last_close_quiet = last_close_quiet_.load();
#ifdef __APPLE__
    out.checks = probe::checks();
    out.probe = has_gate_ && probe::has_context() ? 1 : 0;
#endif
    std::lock_guard lock(lost_mu_);
    out.lost = lost_ ? 1 : 0;
    std::snprintf(out.reason, sizeof(out.reason), "%s", lost_reason_.c_str());
}

void Renderer::set_gpu_lost_callback(VanGfxGpuLostFn fn, void* opaque)
{
    std::string reason;
    {
        std::lock_guard lock(lost_mu_);
        lost_fn_ = fn;
        lost_opaque_ = opaque;
        if (!lost_ || !fn) return;
        reason = lost_reason_;
    }
    fn(opaque, reason.c_str());
}

void Renderer::gpu_lost(const std::string& reason)
{
    VanGfxGpuLostFn fn;
    void* opaque;
    {
        std::lock_guard lock(lost_mu_);
        if (lost_) return;
        lost_ = true;
        lost_reason_ = reason;
        fn = lost_fn_;
        opaque = lost_opaque_;
    }
    gfx_log(VAN_GFX_LOG_ERROR, "gpu: the GPU context was lost (%s): the renderer cannot draw again in this process",
            reason.c_str());
    if (fn) fn(opaque, reason.c_str());
}

bool Renderer::stop(std::chrono::milliseconds timeout)
{
    // the renderer's threads must reach their end: open for good
    gate_.retire();
#ifdef __APPLE__
    if (has_gate_) probe::stop(std::min(timeout, std::chrono::milliseconds(1000)));
#endif
    // Late calls from renderer threads (sync, DMA) do nothing from here on,
    // and the device stops calling the trigger-wait handler.
    const bool had_sync = g_callbacks.exchange(false) && sync_device_exists();
    if (had_sync) g_sync.register_trigger_wait(g_sync.opaque, nullptr);

    gfxstream::RendererPtr renderer;
    gfxstream::RenderLibPtr lib;
    {
        std::lock_guard lock(mu_);
        renderer = std::move(renderer_);
        lib = std::move(lib_);
        on_last_ref_ = nullptr;
    }
    if (!renderer) return true;
#ifdef __APPLE__
    if (surfaces_) surfaces::stop();
#endif
    pacer_.stop();

    // On a helper thread, so a wedged render thread cannot hang the caller.
    // stop(true): stopFromHost() on every channel (their pipes see Stopped
    // and are closed from the host), join every render thread, wait for the
    // process cleanups; then the renderer and the FrameBuffer go.
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> finished = done->get_future();
    std::thread helper([this, renderer = std::move(renderer), lib = std::move(lib), done]() mutable {
        if (frame_thread_.joinable()) frame_thread_.join();
        {
            // No read in flight, and none can start (renderer_ is empty).
            std::lock_guard read_lock(read_mu_);
        }
        if (config_.present || surfaces_) renderer->removeListener(&listener_);
        renderer->stop(true);
        renderer.reset();
        lib.reset();
        done->set_value();
    });
    if (finished.wait_for(timeout) != std::future_status::ready) {
        gfx_log(VAN_GFX_LOG_ERROR, "renderer did not stop within %lld ms; leaving it running",
                static_cast<long long>(timeout.count()));
        helper.detach();
        return false;
    }
    helper.join();
    return true;
}

}  // namespace van::gfx
