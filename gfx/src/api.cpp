// SPDX-License-Identifier: GPL-2.0-or-later
//
// The C API of libvan_gfx (van/gfx/van_gfx.h). Global state is created once
// and never destroyed: guest pipes may outlive van_gfx_teardown() and still
// call into the services, and nothing may run from static destructors while
// renderer threads exist.
#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>

#include "renderer.h"
#include "services.h"

#define VAN_GFX_EXPORT extern "C" __attribute__((visibility("default")))

namespace van::gfx {
namespace {

enum class Phase { Fresh, Running, Down };

struct Global {
    std::mutex mu;  // serializes the API calls
    Phase phase = Phase::Fresh;
    bool registered = false;
    ServiceContext ctx;
    Waker* waker = nullptr;
    Renderer* renderer = nullptr;
    OpenglesService opengles;
};

Global& global()
{
    static Global* g = new Global;
    return *g;
}

bool display_ok(uint32_t width, uint32_t height)
{
    return width && height && width <= VAN_GFX_MAX_DISPLAY && height <= VAN_GFX_MAX_DISPLAY;
}

bool check_config(const VanGfxConfig* c)
{
    if (!c || c->struct_size < sizeof(VanGfxConfig) || c->abi_version != VAN_GFX_ABI_VERSION) {
        gfx_log(VAN_GFX_LOG_ERROR, "van_gfx_init: config of a different ABI");
        return false;
    }
    if (!PipeHost(c->pipe).valid()) {
        gfx_log(VAN_GFX_LOG_ERROR, "van_gfx_init: pipe host incomplete");
        return false;
    }
    if (!display_ok(c->display_width, c->display_height)) {
        gfx_log(VAN_GFX_LOG_ERROR, "van_gfx_init: display %ux%u", c->display_width,
            c->display_height);
        return false;
    }
    return true;
}

}  // namespace
}  // namespace van::gfx

using namespace van::gfx;

VAN_GFX_EXPORT int van_gfx_init(const VanGfxConfig* config)
{
    Global& g = global();
    std::lock_guard lock(g.mu);
    if (g.phase != Phase::Fresh) {
        gfx_log(VAN_GFX_LOG_ERROR, "van_gfx_init: %s", g.phase == Phase::Running
                                                     ? "already initialized"
                                                     : "the renderer cannot be created again");
        return -1;
    }
    if (config && config->struct_size >= sizeof(VanGfxConfig)) {
        set_log_sink(config->log, config->log_opaque, config->min_log_level);
    }
    if (!check_config(config)) return -1;
    VanGfxConfig cfg = *config;
    if (!cfg.display_dpi) cfg.display_dpi = 320;
    if (!cfg.refresh_hz) cfg.refresh_hz = 60;
    if (!cfg.guest_api_level) cfg.guest_api_level = 37;

    g.renderer = Renderer::create(cfg);
    if (!g.renderer) {
        g.phase = Phase::Down;  // gfxstream's globals are half set up
        return -1;
    }
    g.ctx.host = PipeHost(cfg.pipe);
    g.waker = new Waker(g.ctx.host);
    g.waker->start();
    g.ctx.waker = g.waker;
    g.ctx.hooks = g.renderer;
    g.opengles.ctx = &g.ctx;
    g.opengles.renderer = g.renderer;
    g.phase = Phase::Running;
    return 0;
}

VAN_GFX_EXPORT int van_gfx_register_pipe_services(void)
{
    Global& g = global();
    std::lock_guard lock(g.mu);
    if (g.phase != Phase::Running) return -1;
    if (g.registered) return 0;
    g.ctx.host.add_type("opengles", &g.opengles, &opengles_pipe_funcs());
    g.ctx.host.add_type("GLProcessPipe", &g.ctx, &process_pipe_funcs());
    g.ctx.host.add_type("refcount", &g.ctx, &refcount_pipe_funcs());
    g.registered = true;
    return 0;
}

VAN_GFX_EXPORT int van_gfx_get_info(VanGfxInfo* info)
{
    if (!info || info->struct_size < sizeof(VanGfxInfo)) return -1;
    Global& g = global();
    std::lock_guard lock(g.mu);
    const uint32_t size = info->struct_size;
    std::memset(info, 0, sizeof(*info));
    info->struct_size = size;
    if (g.renderer) g.renderer->fill_info(*info);
    info->opengles_pipes = g.ctx.opengles_pipes.load();
    info->process_pipes = g.ctx.process_pipes.load();
    info->refcount_pipes = g.ctx.refcount_pipes.load();
    return g.renderer ? 0 : -1;
}

VAN_GFX_EXPORT int van_gfx_read_screen(uint8_t* rgba, size_t size, uint32_t* width,
                                       uint32_t* height)
{
    Global& g = global();
    Renderer* r;
    {
        std::lock_guard lock(g.mu);
        if (g.phase != Phase::Running) return -1;
        r = g.renderer;
    }
    return r->read_screen(rgba, size, width, height);
}

VAN_GFX_EXPORT int van_gfx_set_display(uint32_t width, uint32_t height, uint32_t dpi)
{
    Global& g = global();
    std::lock_guard lock(g.mu);
    if (g.phase != Phase::Running) return -1;
    if (!display_ok(width, height)) {
        gfx_log(VAN_GFX_LOG_ERROR, "van_gfx_set_display: display %ux%u", width, height);
        return -1;
    }
    // between guests: a connection of the last one would see the change
    const uint32_t open = g.ctx.opengles_pipes.load() + g.ctx.process_pipes.load() + g.ctx.refcount_pipes.load();
    if (open) {
        gfx_log(VAN_GFX_LOG_ERROR, "van_gfx_set_display: %u guest connections are open", open);
        return -1;
    }
    return g.renderer->set_display(width, height, dpi ? dpi : 320) ? 0 : -1;
}

VAN_GFX_EXPORT int van_gfx_update_color_buffer(uint32_t handle, uint32_t width, uint32_t height,
                                               const uint8_t* i420, size_t size)
{
    if (!handle || !i420 || !width || !height || width > VAN_GFX_MAX_DISPLAY || height > VAN_GFX_MAX_DISPLAY ||
        size < size_t{width} * height + 2 * (size_t{width / 2} * (height / 2))) {
        return -1;
    }
    Global& g = global();
    Renderer* r;
    {
        std::lock_guard lock(g.mu);
        if (g.phase != Phase::Running) return -1;
        r = g.renderer;
    }
    return r->update_color_buffer(handle, width, height, i420, size) ? 0 : -1;
}

VAN_GFX_EXPORT int van_gfx_teardown(uint32_t timeout_ms)
{
    Global& g = global();
    std::lock_guard lock(g.mu);
    if (g.phase != Phase::Running) return 0;
    g.phase = Phase::Down;
    const auto start = std::chrono::steady_clock::now();
    const auto budget = std::chrono::milliseconds(timeout_ms ? timeout_ms : 5000);
    g.ctx.accepting.store(false);
    // The renderer first: its channels stop and the waker still closes their
    // pipes for the guest. Then the waker; later wakes are dropped.
    const bool renderer_ok = g.renderer->stop(budget);
    const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    const auto left = budget > spent ? budget - spent : std::chrono::milliseconds(1);
    const bool waker_ok = g.waker->stop(std::max(left, std::chrono::milliseconds(100)));
    if (!waker_ok) gfx_log(VAN_GFX_LOG_ERROR, "waker did not stop (pipe lock held?)");
    return renderer_ok && waker_ok ? 0 : -1;
}

VAN_GFX_EXPORT int van_gfx_set_gpu_paused(int paused, uint32_t timeout_ms)
{
    Global& g = global();
    Renderer* r;
    {
        std::lock_guard lock(g.mu);
        if (g.phase != Phase::Running) return -1;
        r = g.renderer;
    }
    return r->set_gpu_paused(paused != 0, std::chrono::milliseconds(timeout_ms ? timeout_ms : 2000));
}

VAN_GFX_EXPORT int van_gfx_get_gpu_state(VanGfxGpuState* state)
{
    if (!state || state->struct_size < sizeof(VanGfxGpuState)) return -1;
    Global& g = global();
    Renderer* r;
    {
        std::lock_guard lock(g.mu);
        r = g.renderer;
    }
    const uint32_t size = state->struct_size;
    std::memset(state, 0, sizeof(*state));
    state->struct_size = size;
    if (!r) return -1;
    r->gpu_state(*state);
    return 0;
}

VAN_GFX_EXPORT int van_gfx_set_gpu_lost_callback(VanGfxGpuLostFn fn, void* opaque)
{
    Global& g = global();
    Renderer* r;
    {
        std::lock_guard lock(g.mu);
        if (g.phase != Phase::Running) return -1;
        r = g.renderer;
    }
    r->set_gpu_lost_callback(fn, opaque);
    return 0;
}
