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

#include <cstdint>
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
    // (the request waits with it, and the stock guest driver's PING holds
    // its device-wide lock meanwhile); the destructor waits as long for
    // the picture the renderer is writing
    static constexpr uint32_t kUploadWaitMs = 1000;
    // Pictures queued for the renderer at most (one per pinging thread)
    static constexpr size_t kMaxQueued = 4;

    HostCodecs(const HostCodecsPlan& plan, UpdateLookup update, LogFn log);
    // Only once no request of the service runs (finish_host_codecs()):
    // the decoders go, then the uploads end (stop_uploads()); the upload
    // thread is joined if it ends within kUploadWaitMs, else it is left
    // to end on its own (then it uses only state it shares, and logs and
    // renders nothing more)
    ~HostCodecs();
    HostCodecs(const HostCodecs&) = delete;
    HostCodecs& operator=(const HostCodecs&) = delete;

    services::media::MediaCodecService& service() { return *service_; }
    const HostCodecsPlan& plan() const { return plan_; }
    // The guest paused: the decoders release their host sessions
    void suspend();
    // One line of counts for the run's log
    std::string report() const;
    // The uploads end: pictures queued are dropped (never written), later
    // ones refused, and nothing more is logged (the service's lines
    // neither). Waits at most wait_ms for the upload thread to end; false
    // if it still runs then (in the renderer). Any thread, more than once.
    bool stop_uploads(uint32_t wait_ms);

    uint64_t uploads() const;
    uint64_t upload_timeouts() const;
    // Pictures refused while the renderer was behind (one of them late,
    // or kMaxQueued queued)
    uint64_t uploads_dropped() const;

private:
    struct Uploads;  // shared with the upload thread
    class LogGate;

    HostCodecsPlan plan_;
    std::shared_ptr<LogGate> log_;
    std::shared_ptr<Uploads> up_;
    std::unique_ptr<services::media::MediaCodecService> service_;
    std::thread thread_;
};

// A run's end, after the device's set_media_host(nullptr) answered
// `detached`: the report goes to `log`, then the decoders and the object
// go. If a request still runs in the service (not detached), the object
// stays for the process's life instead, on purpose (the request uses it;
// destroying it would wait for that request without bound): its uploads
// end and it logs nothing more.
void finish_host_codecs(std::unique_ptr<HostCodecs> codecs, bool detached, const HostCodecs::LogFn& log);
// Objects finish_host_codecs() kept (tests)
size_t host_codecs_kept();

}  // namespace van::runtime::android
