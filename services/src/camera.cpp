// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:camera, ported from the previous VirtualAndroid project's camera.c,
// with protocol 1 added. Unframed: the guest writes NUL-terminated queries
// "<name>[ <params>]" and reads replies of protocol::camera_reply().
//
//   factory client "pipe:qemud:camera":
//     list    one line per camera, "name=webcam<i> channel=0 pix=<fourcc>
//             dir=<front|back> sensor_orientation=<deg> framedims=WxH,...\n",
//             or "\n" for none (the stock reply is the 4-byte "ok:\n")
//   camera client "pipe:qemud:camera:name=webcam<i>":
//     connect | disconnect | stop
//     start [dim=WxH pix=<fourcc>]   without parameters: the largest size
//     frame video=<n> preview=<n> [whiteb=.. expcomp=.. time=<0|1>]
//             protocol 0: "ok:" + the video frame in the start format +
//             the preview frame (RGB32) [+ int64 guest time in ns]
//     frame dim=WxH pix=<fourcc> offset=<n> [expcomp=.. time=<0|1>]
//             protocol 1 (the API 37 HAL, GasQemuCamera): the frame, scaled
//             to dim, written at offset of the goldfish_address_space area
//             through the host's address_space_write(); reply "ok", or
//             "ok:" + int64 guest time. A frame that does not fit in
//             [0, Config::address_space_size) is refused before the host
//             sees it.
//
// Sizes (start, frame) are at most kMaxDim in both dimensions, as listed.
//
// Cameras come from the host's camera_* callbacks (NV21 frames); with none,
// or with protocol 1 and no address_space_write, the list is empty and the
// guest shows only its own fake camera.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "camera_convert.h"
#include "internal.h"

namespace van::services {

namespace {

constexpr size_t kMaxQuery = 8192;
constexpr int kMaxDim = 1280;  // what the guest HAL allocates at most
constexpr int kMaxCameras = 8;
constexpr size_t kMaxPending = 32u << 20;  // a few protocol-0 frames

bool camera_info(Context& ctx, int index, VanCameraInfo& info)
{
    info = VanCameraInfo{};
    return ctx.host.camera_info && ctx.host.camera_info(ctx.host.opaque, index, &info);
}

// "WxH" within the sizes the list offers (1..kMaxDim).
bool parse_dim(std::string_view s, int& w, int& h)
{
    const std::string t(s);
    return std::sscanf(t.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0 && w <= kMaxDim && h <= kMaxDim;
}

// A decimal uint64 and nothing else.
bool parse_u64(std::string_view s, uint64_t& v)
{
    if (s.empty() || s.size() > 20) return false;
    v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const uint64_t d = static_cast<uint64_t>(c - '0');
        if (v > (UINT64_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    return true;
}

// The supported size with the largest area, and whether w x h is supported.
bool size_supported(Context& ctx, int index, int w, int h, int& max_w, int& max_h)
{
    max_w = max_h = 0;
    VanCameraInfo info;
    if (!camera_info(ctx, index, info)) return false;
    bool found = false;
    for (const VanCameraSize& s : info.sizes) {
        if (s.width <= 0 || s.height <= 0) break;
        if (s.width > kMaxDim || s.height > kMaxDim) continue;
        if (s.width * s.height > max_w * max_h) {
            max_w = s.width;
            max_h = s.height;
        }
        found |= s.width == w && s.height == h;
    }
    return found;
}

class CameraClient final : public QemudHandler {
public:
    CameraClient(CameraService& service, QemudClient& client, Context& ctx, bool factory, int index)
        : service_(service), client_(client), ctx_(ctx), factory_(factory), index_(index)
    {
    }
    ~CameraClient() override { stop(); }

    void on_message(std::string_view bytes) override
    {
        for (char c : bytes) {
            if (query_.size() >= kMaxQuery) {
                query_.clear();
                reply(false, "Query is too long");
                continue;
            }
            if (c) {
                query_.push_back(c);
                continue;
            }
            std::string q = std::move(query_);
            query_.clear();
            handle(q);
        }
    }

private:
    void reply(bool ok, std::string_view text = {})
    {
        // Text replies carry their NUL, as camera-service's reply_ok/ko().
        client_.send_message(protocol::camera_reply(ok, text.empty() ? text : std::string(text) + '\0'));
    }

    void handle(const std::string& q)
    {
        const size_t space = q.find(' ');
        const std::string name = q.substr(0, space);
        std::string_view params;
        if (space != std::string::npos) params = std::string_view(q).substr(space + 1);
        log(LogLevel::Debug, "qemud:camera", "query '%s'", q.c_str());
        if (factory_) {
            if (name == "list") {
                const std::string lines = service_.list_lines();
                client_.send_message(protocol::camera_reply(true, lines.empty() ? std::string("\n") : lines));
            } else {
                reply(false, "Unknown query name");
            }
            return;
        }
        if (name == "connect") {
            if (connected_) {
                reply(true, "Camera is already connected");
            } else {
                connected_ = true;
                reply(true);
            }
        } else if (name == "disconnect") {
            if (started_) {
                reply(false, "Camera is not stopped");
            } else if (!connected_) {
                reply(true, "Camera is not connected");
            } else {
                connected_ = false;
                reply(true);
            }
        } else if (name == "start") {
            start(params);
        } else if (name == "stop") {
            if (!started_) {
                reply(true, "Camera is not started");
            } else {
                stop();
                reply(true);
            }
        } else if (name == "frame") {
            frame(params);
        } else {
            reply(false, "Unknown query");
        }
    }

    void start(std::string_view params)
    {
        if (!connected_) {
            reply(false, "Camera is not connected");
            return;
        }
        int max_w = 0, max_h = 0;
        size_supported(ctx_, index_, 0, 0, max_w, max_h);
        int w = max_w, h = max_h;
        uint32_t pix = camera::kRgb32;
        std::string_view v;
        if (protocol::camera_param(params, "dim", v) && !parse_dim(v, w, h)) {
            reply(false, "Invalid 'dim' parameter");
            return;
        }
        if (protocol::camera_param(params, "pix", v)) {
            pix = static_cast<uint32_t>(std::strtoul(std::string(v).c_str(), nullptr, 10));
        }
        if (!camera::format_supported(pix)) {
            reply(false, "Pixel format is unknown");
            return;
        }
        if (started_) {
            if (w == width_ && h == height_ && pix == pix_) {
                reply(true, "Camera is already started");
            } else {
                reply(false, "Camera is already started with different capturing parameters");
            }
            return;
        }
        if (w <= 0 || h <= 0 || (w & 1) || (h & 1)) {
            reply(false, "Invalid 'dim' parameter");
            return;
        }
        const VanServicesHost& hc = ctx_.host;
        if (!hc.camera_start || !hc.camera_start(hc.opaque, index_, w, h)) {
            reply(false, "Cannot start the camera");
            return;
        }
        nv21_.assign(size_t(w) * size_t(h) * 3 / 2, 0);
        camera::fill_black_nv21(nv21_.data(), w, h);
        width_ = w;
        height_ = h;
        pix_ = pix;
        started_ = true;
        log(LogLevel::Info, "qemud:camera", "webcam%d started %dx%d", index_, w, h);
        reply(true);
    }

    void stop()
    {
        if (!started_) return;
        if (ctx_.host.camera_stop) ctx_.host.camera_stop(ctx_.host.opaque, index_);
        started_ = false;
        nv21_.clear();
    }

    // The host's latest frame into nv21_ (the last one, or black, if none).
    void grab()
    {
        const VanServicesHost& h = ctx_.host;
        int64_t ts = 0;
        if (h.camera_read_frame) h.camera_read_frame(h.opaque, index_, nv21_.data(), nv21_.size(), &ts);
    }

    void frame(std::string_view params)
    {
        if (!started_) {
            reply(false, "Camera is not started");
            return;
        }
        std::string_view v;
        if (protocol::camera_param(params, "offset", v)) {
            frame_v1(params, v);
            return;
        }
        size_t video = 0, preview = 0;
        bool want_time = false;
        if (protocol::camera_param(params, "video", v)) video = std::strtoul(std::string(v).c_str(), nullptr, 10);
        if (protocol::camera_param(params, "preview", v)) preview = std::strtoul(std::string(v).c_str(), nullptr, 10);
        if (protocol::camera_param(params, "time", v)) want_time = std::atoi(std::string(v).c_str()) != 0;
        if ((video && video != camera::frame_size(pix_, width_, height_)) ||
            (preview && preview != camera::frame_size(camera::kRgb32, width_, height_))) {
            reply(false, "Frame size mismatch");
            return;
        }
        grab();
        std::string out(video + preview + (want_time ? 8 : 0), '\0');
        auto* p = reinterpret_cast<uint8_t*>(out.data());
        if (video) camera::convert_nv21(nv21_.data(), width_, height_, pix_, p);
        if (preview) camera::convert_nv21(nv21_.data(), width_, height_, camera::kRgb32, p + video);
        if (want_time) {
            const int64_t t = ctx_.guest_time_ns();  // read as a native int64
            std::memcpy(p + video + preview, &t, 8);
        }
        client_.send_message(protocol::camera_reply(true, out));
    }

    void frame_v1(std::string_view params, std::string_view offset_text)
    {
        uint64_t offset = 0;
        if (!parse_u64(offset_text, offset)) {
            reply(false, "Invalid 'offset' parameter");
            return;
        }
        int w = width_, h = height_;
        uint32_t pix = pix_;
        std::string_view v;
        if (protocol::camera_param(params, "dim", v) && (!parse_dim(v, w, h) || (w & 1) || (h & 1))) {
            reply(false, "Invalid 'dim' parameter");
            return;
        }
        if (protocol::camera_param(params, "pix", v)) {
            pix = static_cast<uint32_t>(std::strtoul(std::string(v).c_str(), nullptr, 10));
        }
        if (!camera::format_supported(pix)) {
            reply(false, "Pixel format is unknown");
            return;
        }
        const VanServicesHost& hc = ctx_.host;
        if (!hc.address_space_write) {
            reply(false, "Cannot write the frame");
            return;
        }
        // The frame must lie inside the area; the host checks the memory
        // that backs it (host.h).
        const size_t len = camera::frame_size(pix, w, h);
        const uint64_t area = ctx_.config.address_space_size;
        if (offset > area || len > area - offset) {
            log(LogLevel::GuestError, "qemud:camera", "frame of %zu bytes at offset %llu is outside the %llu-byte area",
                len, static_cast<unsigned long long>(offset), static_cast<unsigned long long>(area));
            reply(false, "Invalid 'offset' parameter");
            return;
        }
        grab();
        std::vector<uint8_t> scaled(size_t(w) * size_t(h) * 3 / 2);
        camera::scale_nv21(nv21_.data(), width_, height_, scaled.data(), w, h);
        std::vector<uint8_t> out(len);
        camera::convert_nv21(scaled.data(), w, h, pix, out.data());
        if (!hc.address_space_write(hc.opaque, offset, out.data(), out.size())) {
            reply(false, "Cannot write the frame");
            return;
        }
        if (protocol::camera_param(params, "time", v) && std::atoi(std::string(v).c_str()) != 0) {
            const int64_t t = ctx_.guest_time_ns();
            client_.send_message(protocol::camera_reply(true, std::string_view(reinterpret_cast<const char*>(&t), 8)));
            return;
        }
        reply(true);
    }

    CameraService& service_;
    QemudClient& client_;
    Context& ctx_;
    const bool factory_;
    const int index_;
    std::string query_;
    bool connected_ = false;
    bool started_ = false;
    int width_ = 0;
    int height_ = 0;
    uint32_t pix_ = 0;
    std::vector<uint8_t> nv21_;
};

}  // namespace

CameraService::CameraService(Context& ctx) : QemudService(ctx, "camera", false, kMaxPending) {}

int CameraService::visible_cameras()
{
    const VanServicesHost& h = ctx_.host;
    if (!h.camera_count || !h.camera_info) return 0;
    const int n = std::clamp(h.camera_count(h.opaque), 0, kMaxCameras);
    if (n && ctx_.config.camera_protocol >= 1 && !h.address_space_write) {
        if (!warned_) {
            log(LogLevel::Warning, "qemud:camera",
                "camera protocol 1 needs the host's address_space_write: no camera shown");
            warned_ = true;
        }
        return 0;
    }
    return n;
}

std::string CameraService::list_lines()
{
    std::string out;
    const int n = visible_cameras();
    for (int i = 0; i < n; i++) {
        VanCameraInfo info;
        if (!camera_info(ctx_, i, info)) continue;
        std::string dims;
        for (const VanCameraSize& s : info.sizes) {
            if (s.width <= 0 || s.height <= 0) break;
            if (s.width > kMaxDim || s.height > kMaxDim) continue;
            if (!dims.empty()) dims += ',';
            dims += std::to_string(s.width) + "x" + std::to_string(s.height);
        }
        if (dims.empty()) continue;  // no usable size
        const int orientation =
            (info.orientation_deg >= 0 && info.orientation_deg <= 270 && info.orientation_deg % 90 == 0)
                ? info.orientation_deg
                : 90;
        out += "name=webcam" + std::to_string(i) + " channel=0 pix=" + std::to_string(camera::kRgb32) +
               " dir=" + (info.facing == VAN_CAMERA_FRONT ? "front" : "back") +
               " sensor_orientation=" + std::to_string(orientation) + " framedims=" + dims + "\n";
    }
    return out;
}

std::unique_ptr<QemudHandler> CameraService::connect(QemudClient& client, const char* param)
{
    if (!param || !*param) return std::make_unique<CameraClient>(*this, client, ctx_, true, 0);
    std::string_view name;
    int index = -1;
    if (protocol::camera_param(param, "name", name) && name.starts_with("webcam")) {
        const std::string digits(name.substr(6));
        char* end = nullptr;
        const long i = std::strtol(digits.c_str(), &end, 10);
        if (!digits.empty() && end && !*end) index = static_cast<int>(i);
    }
    if (index < 0 || index >= visible_cameras()) {
        log(LogLevel::GuestError, "qemud:camera", "unknown camera '%s'", param);
        return nullptr;
    }
    return std::make_unique<CameraClient>(*this, client, ctx_, false, index);
}

}  // namespace van::services
