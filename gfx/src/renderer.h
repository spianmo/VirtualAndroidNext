// SPDX-License-Identifier: GPL-2.0-or-later
//
// The gfxstream renderer as van_gfx uses it: RenderLib setup (features,
// goldfish_sync, DMA, logging), render channels for the opengles service,
// the process and color buffer hooks of the other two services, frame
// readback, and a bounded stop. Only this file's users see gfxstream.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "frame_pacing.h"
#include "gpu_gate.h"
#include "render-utils/RenderChannel.h"
#include "render-utils/RenderLib.h"
#include "services.h"

namespace van::gfx {

class Renderer final : public RendererHooks {
public:
    // nullptr if gfxstream could not create the renderer (no EGL display,
    // no GLES config). One per process.
    static Renderer* create(const VanGfxConfig& config);

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // A channel with its own render thread and `on_event` installed, or
    // nullptr once stopped. The callback is set under mu_ (gfxstream's
    // setEventCallback() takes no lock): stop() cannot reach the channel
    // with stopFromHost() before it is set. A new channel wants no events,
    // so `on_event` does not run under mu_.
    std::shared_ptr<gfxstream::RenderChannel> create_channel(
        gfxstream::RenderChannel::EventCallback on_event);

    void process_created(uint64_t puid) override;
    void process_destroyed(uint64_t puid) override;
    void color_buffer_unreferenced(uint32_t handle) override;

    void fill_info(VanGfxInfo& info) const;
    // The last color buffer posted on display 0, read now (any thread but a
    // render thread).
    int read_screen(uint8_t* rgba, size_t size, uint32_t* width, uint32_t* height);
    // Display 0's config (size, density), its pose and the readback's size
    // (van_gfx_set_display(): between guests); false once stopped.
    bool set_display(uint32_t width, uint32_t height, uint32_t dpi);
    // van_gfx_update_color_buffer() (any thread but a render thread): at
    // most |size| bytes of |i420| read; false if the color buffer needs more
    bool update_color_buffer(uint32_t handle, uint32_t width, uint32_t height, const uint8_t* i420, size_t size);

    // The GPU gate (van_gfx_set_gpu_paused(); gpu_gate.h): 0,
    // VAN_GFX_GPU_E_BUSY, or -1 once stopped or on a host without it
    int set_gpu_paused(bool paused, std::chrono::milliseconds timeout);
    void gpu_state(VanGfxGpuState& out);
    void set_gpu_lost_callback(VanGfxGpuLostFn fn, void* opaque);

    // Stops every channel, joins the render threads and destroys the
    // renderer on a helper thread; false if that took longer than |timeout|
    // (the helper is then left running). Afterwards every method is a no-op.
    bool stop(std::chrono::milliseconds timeout);

private:
    Renderer() = default;
    ~Renderer() = default;  // never destroyed: pipes may call the hooks after stop()
    // Reads the last posted color buffer (display size, RGBA8, row 0 = top)
    // and the size it read.
    bool read_last_posted(std::vector<uint8_t>& out, uint32_t* width, uint32_t* height);
    void frame_loop();
    // the probe found the GPU context lost (its thread)
    void gpu_lost(const std::string& reason);

    VanGfxConfig config_{};
    // Display 0's size (config_'s until set_display()): changed under
    // read_mu_ and mu_, read under either or atomically
    std::atomic<uint32_t> width_{0}, height_{0};
    // Guards renderer_, lib_ and on_last_ref_: the hooks hold it for their
    // (short, non-blocking) calls, stop() takes the objects out under it.
    mutable std::mutex mu_;
    gfxstream::RenderLibPtr lib_;
    gfxstream::RendererPtr renderer_;
    std::function<void(uint32_t)> on_last_ref_;
    // Held across each color buffer read; stop() takes it before the
    // renderer goes, so no read runs on a destroyed FrameBuffer.
    std::mutex read_mu_;

    std::string vendor_, renderer_string_, version_;
    int gles_major_ = 2, gles_minor_ = 0;
    bool read_color_buffer_dma_ = false;
    bool vulkan_ = false;
    std::string vulkan_device_;

    // Frames for config_.present_surface and config_.present: gfxstream's
    // FrameReady event (one per guest post, on the posting render thread,
    // after the post hook blitted the surface) counts posts; the frame
    // thread hands out the latest surface and reads the last posted color
    // buffer back. Posts that arrive meanwhile coalesce into the next one
    // (frame_pacing.h); without posts nothing is presented.
    gfxstream::Renderer::FrameBufferChangeEventListener listener_;
    std::thread frame_thread_;
    FramePacer pacer_;
    bool surfaces_ = false;  // the surface present path is on
    uint64_t surface_frame_ = 0;  // the frame number of the last surface handed out

    // The GPU gate: gfxstream's threads pass it (Apple hosts:
    // gfx/patches/apple/0003-gpu-gate.patch), the library's own GPU users
    // try it (read_last_posted(), update_color_buffer()); gpu_calls_ makes
    // the closes and opens one at a time
    GpuGate gate_;
    bool has_gate_ = false;
    std::mutex gpu_calls_;
    std::atomic<uint32_t> last_close_ms_{0};
    std::atomic<uint32_t> last_close_quiet_{1};
    // a lost GPU context (for the process) and who is told
    std::mutex lost_mu_;
    bool lost_ = false;
    std::string lost_reason_;
    VanGfxGpuLostFn lost_fn_ = nullptr;
    void* lost_opaque_ = nullptr;
};

// The "opengles" service: one RenderChannel per guest connection.
struct OpenglesService {
    ServiceContext* ctx = nullptr;
    Renderer* renderer = nullptr;
};
const AndroidPipeFuncs& opengles_pipe_funcs();

}  // namespace van::gfx
