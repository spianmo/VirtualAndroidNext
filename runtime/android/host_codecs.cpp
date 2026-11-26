// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android extension's host video decoders (host_codecs.h).
#include "host_codecs.h"

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <vector>

#include "van/runtime/runtime.h"

namespace van::runtime::android {

namespace media = van::services::media;

namespace {

bool on(const std::map<std::string, std::string>& boot, const char* key)
{
    auto it = boot.find(key);
    return it != boot.end() && it->second == "2";
}

}  // namespace

bool plan_host_codecs(const std::map<std::string, std::string>& androidboot, const std::string* option,
                      HostCodecsPlan& out, std::string* error)
{
    HostCodecsPlan p;
    p.h264 = on(androidboot, "androidboot.qemu.hwcodec.avcdec");
    p.hevc = on(androidboot, "androidboot.qemu.hwcodec.hevcdec");
    if (on(androidboot, "androidboot.qemu.hwcodec.vpxdec")) {
        if (error) *error = "android: androidboot.qemu.hwcodec.vpxdec=2 asks for host VP8/VP9 decoding, which "
                            "this host does not serve";
        return false;
    }
    const std::string choice = option ? *option : "auto";
    if (choice == "auto") {
#ifdef __APPLE__
        p.decoder = "videotoolbox";
#else
        p.decoder = "none";
#endif
    } else if (choice == "synthetic") {
        p.decoder = "synthetic";
#ifdef __APPLE__
    } else if (choice == "videotoolbox") {
        p.decoder = "videotoolbox";
#endif
    } else {
        if (error) *error = "android: host_codecs is auto, synthetic or (Apple hosts) videotoolbox";
        return false;
    }
    out = p;
    return true;
}

HostCodecs::HostCodecs(const HostCodecsPlan& plan, UpdateLookup update, LogFn log)
    : plan_(plan), update_(std::move(update)), log_(std::move(log))
{
    std::shared_ptr<media::DecoderFactory> factory;
#ifdef __APPLE__
    if (plan_.decoder == "videotoolbox") factory = media::make_videotoolbox_factory();
#endif
    if (plan_.decoder == "synthetic") factory = media::make_synthetic_factory();
    if (!factory) {
        // the guest's decoders still work, with black pictures
        class None final : public media::DecoderFactory {
        public:
            bool supports(media::Codec) const override { return false; }
            std::unique_ptr<media::Decoder> create(media::Codec, uint32_t, uint32_t) override { return nullptr; }
            const char* name() const override { return "none"; }
        };
        factory = std::make_shared<None>();
    }
    // only the families the guest was told of
    class Families final : public media::DecoderFactory {
    public:
        Families(std::shared_ptr<media::DecoderFactory> f, bool h264, bool hevc)
            : f_(std::move(f)), h264_(h264), hevc_(hevc)
        {
        }
        bool supports(media::Codec c) const override
        {
            return ((c == media::Codec::H264 && h264_) || (c == media::Codec::Hevc && hevc_)) && f_->supports(c);
        }
        std::unique_ptr<media::Decoder> create(media::Codec c, uint32_t w, uint32_t h) override
        {
            return supports(c) ? f_->create(c, w, h) : nullptr;
        }
        const char* name() const override { return f_->name(); }

    private:
        std::shared_ptr<media::DecoderFactory> f_;
        bool h264_, hevc_;
    };
    service_ = std::make_unique<media::MediaCodecService>(
        std::make_shared<Families>(std::move(factory), plan_.h264, plan_.hevc),
        [this](uint32_t handle, uint32_t w, uint32_t h, std::shared_ptr<const media::Picture> pic) {
            return upload(handle, w, h, std::move(pic));
        },
        log_);
    thread_ = start_host_thread([this] { run(); });
}

HostCodecs::~HostCodecs()
{
    // no request runs any more (the device's host was detached first)
    service_->close_all();
    {
        std::lock_guard lock(mu_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

bool HostCodecs::upload(uint32_t handle, uint32_t width, uint32_t height,
                        std::shared_ptr<const media::Picture> picture)
{
    auto job = std::make_shared<Job>();
    job->handle = handle;
    job->width = width;
    job->height = height;
    job->picture = std::move(picture);
    std::unique_lock lock(mu_);
    if (stopping_) return false;
    jobs_.push_back(job);
    cv_.notify_all();
    if (!cv_.wait_for(lock, std::chrono::milliseconds(kUploadWaitMs), [&] { return job->done; })) {
        // the picture stays with the job until the renderer is done with it
        if (timeouts_++ < 4 && log_) {
            log_("media: the renderer took over " + std::to_string(kUploadWaitMs) + " ms for a picture of colour "
                 "buffer " + std::to_string(handle));
        }
        return false;
    }
    return job->ok;
}

void HostCodecs::run()
{
    std::vector<uint8_t> pixels;
    std::unique_lock lock(mu_);
    while (true) {
        cv_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
        if (jobs_.empty()) break;  // stopping, nothing left
        std::shared_ptr<Job> job = jobs_.front();
        jobs_.pop_front();
        lock.unlock();
        bool ok = false;
        const size_t size = media::i420_size(job->width, job->height);
        pixels.resize(size);
        if (job->picture->write_i420(pixels.data(), job->width, job->height)) {
            const VanGfxUpdateColorBufferFn fn = update_ ? update_() : nullptr;
            ok = fn && fn(job->handle, job->width, job->height, pixels.data(), size) == 0;
        }
        job->picture.reset();
        lock.lock();
        job->done = true;
        job->ok = ok;
        if (ok) {
            uploads_++;
        } else if (failures_++ < 4 && log_) {
            log_("media: colour buffer " + std::to_string(job->handle) + " not updated (" +
                 (update_ && update_() ? "the renderer refused it" : "no renderer with van_gfx_update_color_buffer") +
                 ")");
        }
        cv_.notify_all();
    }
}

void HostCodecs::suspend() { service_->suspend(); }

uint64_t HostCodecs::uploads() const
{
    std::lock_guard lock(mu_);
    return uploads_;
}

uint64_t HostCodecs::upload_timeouts() const
{
    std::lock_guard lock(mu_);
    return timeouts_;
}

std::string HostCodecs::report() const
{
    const media::ServiceStats s = service_->stats();
    uint64_t up = 0, late = 0, failed = 0;
    {
        std::lock_guard lock(mu_);
        up = uploads_;
        late = timeouts_;
        failed = failures_;
    }
    char line[512];
    std::snprintf(line, sizeof line,
                  "android: host video decoding (%s): %" PRIu64 " decoders (%" PRIu64 " refused), %" PRIu64
                  " pictures, %" PRIu64 " black, %" PRIu64 " errors, %" PRIu64 " session resets, %" PRIu64
                  " pauses; %" PRIu64 " to colour buffers (%" PRIu64 " late, %" PRIu64 " failed), %" PRIu64
                  " to guest memory; %" PRIu64 " requests, %" PRIu64 " bad",
                  service_->factory().name(), s.contexts_created, s.contexts_refused, s.decoders.pictures,
                  s.decoders.blanks, s.decoders.errors, s.decoders.session_resets, s.suspends, up, late, failed,
                  s.images_to_guest, s.requests, s.bad_requests);
    return line;
}

}  // namespace van::runtime::android
