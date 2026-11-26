// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android extension's host video decoders (runtime/README.md, Host
// video decoding): when boot.json's androidboot properties switch on the
// image's c2.goldfish decoders (androidboot.qemu.hwcodec.avcdec /
// hevcdec = 2), the run's goldfish_address_space gets the media
// sub-device's host, a services::media::MediaCodecService with the host's
// decoders (VideoToolbox on Apple hosts), whose pictures for host colour
// buffers go to the renderer (van_gfx_update_color_buffer()) on a thread
// of its own, never on a vCPU.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "van/gfx/van_gfx.h"
#include "van/services/media_codecs.h"

namespace van::runtime::android {

struct HostCodecsPlan {
    bool h264 = false;
    bool hevc = false;
    // "videotoolbox", "synthetic" or "none" (no decoder: black pictures)
    std::string decoder;
    bool wanted() const { return h264 || hevc; }
};

// What a run serves: the families the androidboot properties switch on
// (a property "2"), with the decoder the option names (null: the host's,
// "videotoolbox" on Apple hosts, else "none"). False with the reason for
// a request the host cannot serve: host VP8/VP9 (vpxdec), an option value
// that is not auto, videotoolbox (Apple hosts) or synthetic.
bool plan_host_codecs(const std::map<std::string, std::string>& androidboot, const std::string* option,
                      HostCodecsPlan& out, std::string* error);

class HostCodecs {
public:
    // The renderer's entry, looked up at each picture (null: no renderer)
    using UpdateLookup = std::function<VanGfxUpdateColorBufferFn()>;
    using LogFn = std::function<void(const std::string& line)>;

    // A colour buffer's picture waits at most this long for the renderer
    static constexpr uint32_t kUploadWaitMs = 1000;

    HostCodecs(const HostCodecsPlan& plan, UpdateLookup update, LogFn log);
    // Stops the upload thread (after the picture it renders)
    ~HostCodecs();
    HostCodecs(const HostCodecs&) = delete;
    HostCodecs& operator=(const HostCodecs&) = delete;

    services::media::MediaCodecService& service() { return *service_; }
    const HostCodecsPlan& plan() const { return plan_; }
    // The guest paused: the decoders release their host sessions
    void suspend();
    // One line of counts for the run's log
    std::string report() const;

    uint64_t uploads() const;
    uint64_t upload_timeouts() const;

private:
    struct Job {
        uint32_t handle = 0, width = 0, height = 0;
        std::shared_ptr<const services::media::Picture> picture;
        bool done = false;
        bool ok = false;
    };

    bool upload(uint32_t handle, uint32_t width, uint32_t height,
                std::shared_ptr<const services::media::Picture> picture);
    void run();

    HostCodecsPlan plan_;
    UpdateLookup update_;
    LogFn log_;
    std::unique_ptr<services::media::MediaCodecService> service_;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Job>> jobs_;
    bool stopping_ = false;
    uint64_t uploads_ = 0, timeouts_ = 0, failures_ = 0;
    std::thread thread_;
};

}  // namespace van::runtime::android
