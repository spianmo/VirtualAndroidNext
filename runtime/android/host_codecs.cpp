// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Android extension's host video decoders (host_codecs.h).
#include "host_codecs.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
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

// The log's lines until stop_uploads(): after close() returns no line
// goes out any more (a line on its way is waited for)
class HostCodecs::LogGate {
public:
    explicit LogGate(LogFn fn) : fn_(std::move(fn)) {}
    void operator()(const std::string& line)
    {
        std::lock_guard lock(mu_);
        if (fn_) fn_(line);
    }
    void close()
    {
        std::lock_guard lock(mu_);
        fn_ = nullptr;
    }

private:
    std::mutex mu_;
    LogFn fn_;
};

struct HostCodecs::Uploads {
    struct Job {
        uint32_t handle = 0, width = 0, height = 0;
        std::shared_ptr<const media::Picture> picture;
        bool done = false;
        bool ok = false;
        bool late = false;  // its request no longer waits for it
    };

    UpdateLookup update;
    std::shared_ptr<LogGate> log;
    std::mutex mu;
    std::condition_variable cv;
    std::deque<std::shared_ptr<Job>> jobs;
    bool stopping = false;
    bool exited = false;  // run() returned
    bool late = false;    // a late picture is with the renderer
    uint64_t uploads = 0, timeouts = 0, failures = 0, dropped = 0;

    bool upload(uint32_t handle, uint32_t width, uint32_t height, std::shared_ptr<const media::Picture> picture);
    void run();
};

HostCodecs::HostCodecs(const HostCodecsPlan& plan, UpdateLookup update, LogFn log)
    : plan_(plan), log_(std::make_shared<LogGate>(std::move(log))), up_(std::make_shared<Uploads>())
{
    up_->update = std::move(update);
    up_->log = log_;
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
    std::shared_ptr<Uploads> up = up_;
    std::shared_ptr<LogGate> gate = log_;
    service_ = std::make_unique<media::MediaCodecService>(
        std::make_shared<Families>(std::move(factory), plan_.h264, plan_.hevc),
        [up](uint32_t handle, uint32_t w, uint32_t h, std::shared_ptr<const media::Picture> pic) {
            return up->upload(handle, w, h, std::move(pic));
        },
        [gate](const std::string& line) { (*gate)(line); });
    thread_ = start_host_thread([up] { up->run(); });
}

HostCodecs::~HostCodecs()
{
    // no request runs any more (finish_host_codecs() keeps the object else)
    service_->close_all();
    stop_uploads(kUploadWaitMs);
}

bool HostCodecs::stop_uploads(uint32_t wait_ms)
{
    bool exited = false;
    {
        std::unique_lock lock(up_->mu);
        if (!up_->stopping) {
            up_->stopping = true;
            // never written; their requests stop waiting
            for (auto& job : up_->jobs) {
                job->done = true;
                job->picture.reset();
            }
            up_->jobs.clear();
            up_->cv.notify_all();
        }
        exited = up_->cv.wait_for(lock, std::chrono::milliseconds(wait_ms), [&] { return up_->exited; });
    }
    log_->close();
    if (thread_.joinable()) {
        if (exited) {
            thread_.join();
        } else {
            // in the renderer: it ends on its own, with the state it shares
            thread_.detach();
        }
    }
    return exited;
}

bool HostCodecs::Uploads::upload(uint32_t handle, uint32_t width, uint32_t height,
                                 std::shared_ptr<const media::Picture> picture)
{
    std::unique_lock lock(mu);
    if (stopping) return false;
    if (late || jobs.size() >= kMaxQueued) {
        // the renderer is behind: the picture goes at once (the colour
        // buffer keeps its content) instead of waiting another second
        if (dropped++ < 4) {
            (*log)("media: a picture for colour buffer " + std::to_string(handle) +
                   " dropped: the renderer has not finished an earlier one");
        }
        return false;
    }
    auto job = std::make_shared<Job>();
    job->handle = handle;
    job->width = width;
    job->height = height;
    job->picture = std::move(picture);
    jobs.push_back(job);
    cv.notify_all();
    if (!cv.wait_for(lock, std::chrono::milliseconds(kUploadWaitMs), [&] { return job->done; })) {
        auto it = std::find(jobs.begin(), jobs.end(), job);
        if (it != jobs.end()) {
            jobs.erase(it);  // never written: the colour buffer keeps its content
        } else {
            // with the renderer now: it may still land; until it has, the
            // pictures that follow are dropped
            job->late = true;
            late = true;
        }
        if (timeouts++ < 4) {
            (*log)("media: the renderer took over " + std::to_string(kUploadWaitMs) +
                   " ms for a picture of colour buffer " + std::to_string(handle));
        }
        return false;
    }
    return job->ok;
}

void HostCodecs::Uploads::run()
{
    std::vector<uint8_t> pixels;
    std::unique_lock lock(mu);
    while (true) {
        cv.wait(lock, [&] { return stopping || !jobs.empty(); });
        if (stopping) break;  // the stop dropped what was queued
        std::shared_ptr<Job> job = jobs.front();
        jobs.pop_front();
        lock.unlock();
        bool ok = false;
        const size_t size = media::i420_size(job->width, job->height);
        pixels.resize(size);
        const VanGfxUpdateColorBufferFn fn = update ? update() : nullptr;
        if (fn && job->picture->write_i420(pixels.data(), job->width, job->height)) {
            ok = fn(job->handle, job->width, job->height, pixels.data(), size) == 0;
        }
        job->picture.reset();
        lock.lock();
        job->done = true;
        job->ok = ok;
        if (job->late) late = false;
        if (ok) {
            uploads++;
        } else if (failures++ < 4) {
            (*log)("media: colour buffer " + std::to_string(job->handle) + " not updated (" +
                   (fn ? "the renderer refused it" : "no renderer with van_gfx_update_color_buffer") + ")");
        }
        cv.notify_all();
    }
    exited = true;
    cv.notify_all();
}

void HostCodecs::suspend() { service_->suspend(); }

uint64_t HostCodecs::uploads() const
{
    std::lock_guard lock(up_->mu);
    return up_->uploads;
}

uint64_t HostCodecs::upload_timeouts() const
{
    std::lock_guard lock(up_->mu);
    return up_->timeouts;
}

uint64_t HostCodecs::uploads_dropped() const
{
    std::lock_guard lock(up_->mu);
    return up_->dropped;
}

std::string HostCodecs::report() const
{
    const media::ServiceStats s = service_->stats();
    uint64_t up = 0, late = 0, dropped = 0, failed = 0;
    {
        std::lock_guard lock(up_->mu);
        up = up_->uploads;
        late = up_->timeouts;
        dropped = up_->dropped;
        failed = up_->failures;
    }
    char line[640];
    std::snprintf(line, sizeof line,
                  "android: host video decoding (%s): %" PRIu64 " decoders (%" PRIu64 " refused), %" PRIu64
                  " pictures, %" PRIu64 " black, %" PRIu64 " errors, %" PRIu64 " session resets, %" PRIu64
                  " pauses (%" PRIu64 " decoder suspends); %" PRIu64 " to colour buffers (%" PRIu64 " late, %" PRIu64
                  " dropped, %" PRIu64 " failed), %" PRIu64 " to guest memory; %" PRIu64 " requests, %" PRIu64
                  " bad",
                  service_->factory().name(), s.contexts_created, s.contexts_refused, s.decoders.pictures,
                  s.decoders.blanks, s.decoders.errors, s.decoders.session_resets, s.suspends, s.decoders.suspends,
                  up, late, dropped, failed, s.images_to_guest, s.requests, s.bad_requests);
    return line;
}

namespace {

// finish_host_codecs()'s kept objects: never destroyed (a request may
// still use one), reachable
std::mutex& kept_mu()
{
    static std::mutex mu;
    return mu;
}

std::vector<std::unique_ptr<HostCodecs>>& kept()
{
    static auto* v = new std::vector<std::unique_ptr<HostCodecs>>;
    return *v;
}

}  // namespace

void finish_host_codecs(std::unique_ptr<HostCodecs> codecs, bool detached, const HostCodecs::LogFn& log)
{
    if (!codecs) return;
    if (log) log(codecs->report());
    if (detached) {
        codecs.reset();
        return;
    }
    codecs->stop_uploads(HostCodecs::kUploadWaitMs);
    if (log) {
        log("android: host video decoding: a request still runs after the device's 2 s; the decoders stay until "
            "the process ends");
    }
    std::lock_guard lock(kept_mu());
    kept().push_back(std::move(codecs));
}

size_t host_codecs_kept()
{
    std::lock_guard lock(kept_mu());
    return kept().size();
}

}  // namespace van::runtime::android
