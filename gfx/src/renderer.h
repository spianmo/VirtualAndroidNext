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

    // Stops every channel, joins the render threads and destroys the
    // renderer on a helper thread; false if that took longer than |timeout|
    // (the helper is then left running). Afterwards every method is a no-op.
    bool stop(std::chrono::milliseconds timeout);

private:
    Renderer() = default;
    ~Renderer() = default;  // never destroyed: pipes may call the hooks after stop()
    // Reads the last posted color buffer (display size, RGBA8, row 0 = top).
    bool read_last_posted(std::vector<uint8_t>& out);
    void frame_loop();

    VanGfxConfig config_{};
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

    // Frames for config_.present: gfxstream's FrameReady event (one per
    // guest post, on the posting render thread) counts posts; the frame
    // thread reads the last posted color buffer and calls present. Posts
    // that arrive during a read coalesce into the next one.
    gfxstream::Renderer::FrameBufferChangeEventListener listener_;
    std::thread frame_thread_;
    std::mutex frame_mu_;
    std::condition_variable frame_cv_;
    uint64_t posted_ = 0;
    uint64_t delivered_ = 0;
    bool frame_quit_ = false;
};

// The "opengles" service: one RenderChannel per guest connection.
struct OpenglesService {
    ServiceContext* ctx = nullptr;
    Renderer* renderer = nullptr;
};
const AndroidPipeFuncs& opengles_pipe_funcs();

}  // namespace van::gfx
