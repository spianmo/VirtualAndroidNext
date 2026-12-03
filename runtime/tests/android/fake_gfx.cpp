// SPDX-License-Identifier: GPL-2.0-or-later
//
// The stand-in renderer of fake_gfx.h, loaded by the Android extension with
// dlopen() in the runtime-android test.
#include "fake_gfx.h"

#include <pthread.h>
#include <signal.h>

#include <cstdio>
#include <cstring>
#include <thread>

namespace {

FakeGfxState g_state;

FakeGfxMask current_mask()
{
    sigset_t s;
    sigemptyset(&s);
    pthread_sigmask(SIG_SETMASK, nullptr, &s);
    FakeGfxMask m;
    m.recorded = true;
    m.sigalrm_blocked = sigismember(&s, SIGALRM) == 1;
    m.sigio_blocked = sigismember(&s, SIGIO) == 1;
    m.sigsegv_blocked = sigismember(&s, SIGSEGV) == 1;
    return m;
}

// The caller's mask and that of a thread started from it.
void record(FakeGfxMask& caller, FakeGfxMask& thread)
{
    caller = current_mask();
    std::thread t([&thread] { thread = current_mask(); });
    t.join();
}

}  // namespace

extern "C" {

__attribute__((visibility("default"))) FakeGfxState* van_fake_gfx_state(void) { return &g_state; }

__attribute__((visibility("default"))) int van_gfx_init(const VanGfxConfig* config)
{
    if (!config || config->struct_size < sizeof(VanGfxConfig) || config->abi_version != VAN_GFX_ABI_VERSION) {
        return -1;
    }
    g_state.config = *config;
    g_state.inits++;
    record(g_state.init_caller, g_state.init_thread);
    return 0;
}

__attribute__((visibility("default"))) int van_gfx_register_pipe_services(void) { return 0; }

__attribute__((visibility("default"))) int van_gfx_get_info(VanGfxInfo* info)
{
    if (!info || info->struct_size < sizeof(VanGfxInfo)) return -1;
    const uint32_t size = info->struct_size;
    std::memset(info, 0, sizeof(*info));
    info->struct_size = size;
    info->gles_major = 3;
    info->gles_minor = 1;
    std::snprintf(info->vendor, sizeof(info->vendor), "fake");
    std::snprintf(info->renderer, sizeof(info->renderer), "fake");
    std::snprintf(info->version, sizeof(info->version), "fake");
    info->read_color_buffer_dma = g_state.config.shared_slots && g_state.config.dma_host_addr ? 1 : 0;
    if (g_state.config.vulkan_library && *g_state.config.vulkan_library && !g_state.vulkan_fails) {
        info->vulkan = 1;
        std::snprintf(info->vulkan_device, sizeof(info->vulkan_device), "fake vulkan");
    }
    info->opengles_pipes = g_state.open_pipes;
    return 0;
}

__attribute__((visibility("default"))) int van_gfx_read_screen(uint8_t*, size_t, uint32_t*, uint32_t*)
{
    return -1;
}

__attribute__((visibility("default"))) int van_gfx_teardown(uint32_t)
{
    g_state.teardowns++;
    record(g_state.teardown_caller, g_state.teardown_thread);
    return 0;
}

__attribute__((visibility("default"))) int van_gfx_write_png(const char*, const uint8_t*, uint32_t, uint32_t,
                                                             uint32_t)
{
    return -1;
}

__attribute__((visibility("default"))) int van_gfx_set_display(uint32_t width, uint32_t height, uint32_t dpi)
{
    if (g_state.refuse_set_display || g_state.open_pipes || !g_state.inits || g_state.teardowns) return -1;
    g_state.set_displays++;
    g_state.display_width = width;
    g_state.display_height = height;
    g_state.display_dpi = dpi;
    return 0;
}

__attribute__((visibility("default"))) int van_gfx_update_color_buffer(uint32_t handle, uint32_t width,
                                                                       uint32_t height, const uint8_t* i420,
                                                                       size_t size)
{
    if (!handle || !i420 || size < size_t{width} * height + 2 * (size_t{width / 2} * (height / 2))) return -1;
    uint64_t sum = 1469598103934665603ull;
    for (size_t i = 0; i < size; i++) sum = (sum ^ i420[i]) * 1099511628211ull;
    g_state.update_handle = handle;
    g_state.update_width = width;
    g_state.update_height = height;
    g_state.update_sum = sum;
    g_state.update_caller = current_mask();
    g_state.updates++;
    return 0;
}

__attribute__((visibility("default"))) int van_gfx_set_gpu_paused(int paused, uint32_t timeout_ms)
{
    if (!g_state.inits || g_state.teardowns) return -1;
    g_state.gpu_calls++;
    if (g_state.no_gate) return -1;
    g_state.gpu_timeout_ms = timeout_ms;
    if (paused && !g_state.gpu_closed) g_state.gpu_closes++;
    g_state.gpu_closed = paused != 0;
    return paused && g_state.gpu_busy ? VAN_GFX_GPU_E_BUSY : 0;
}

__attribute__((visibility("default"))) int van_gfx_get_gpu_state(VanGfxGpuState* state)
{
    if (!state || state->struct_size < sizeof(VanGfxGpuState) || !g_state.inits) return -1;
    const uint32_t size = state->struct_size;
    std::memset(state, 0, sizeof(*state));
    state->struct_size = size;
    state->gate = g_state.no_gate ? 0 : 1;
    state->probe = g_state.no_gate ? 0 : 1;
    state->closed = g_state.gpu_closed ? 1 : 0;
    state->closes = g_state.gpu_closes;
    state->last_close_ms = 7;
    state->refused = 3;
    return 0;
}

__attribute__((visibility("default"))) int van_gfx_set_gpu_lost_callback(VanGfxGpuLostFn fn, void* opaque)
{
    if (!g_state.inits) return -1;
    g_state.gpu_lost = fn;
    g_state.gpu_lost_opaque = opaque;
    return 0;
}

}  // extern "C"
