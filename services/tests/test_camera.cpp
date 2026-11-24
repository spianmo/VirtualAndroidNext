// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:camera: the factory list (R1 oracle: "ok:\n" without cameras), and
// a camera client as the API 37 HAL (GasQemuCamera, protocol 1) and the
// older protocol 0 HALs drive it; the host's full-range (JFIF) NV21 in the
// guest's YUV and RGB32 frames.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "check.h"
#include "fake_pipe.h"
#include "recording_host.h"
#include "van/services/services.h"

using namespace van::services;
using van_test::FakePipe;
using van_test::RecordingHost;

namespace {

constexpr uint32_t kRgb32 = 0x34424752;   // 'RGB4'
constexpr uint32_t kYuv420 = 0x32315559;  // 'YU12'

VanCameraInfo back_camera()
{
    VanCameraInfo info{};
    info.facing = VAN_CAMERA_BACK;
    info.orientation_deg = 90;
    info.sizes[0] = {640, 480};
    info.sizes[1] = {1920, 1080};  // above the guest's limit: not listed
    info.sizes[2] = {320, 240};
    return info;
}

struct Rig {
    explicit Rig(int protocol_version = 1, bool cameras = true, bool address_space = true,
                 uint64_t area_size = Config{}.address_space_size)
        : services(core, (prepare(address_space), &host.host), config(protocol_version, area_size), nullptr)
    {
        if (cameras) {
            std::lock_guard lock(host.mu);
            host.cameras = {back_camera(), back_camera()};
            host.cameras[1].facing = VAN_CAMERA_FRONT;
            host.cameras[1].orientation_deg = 45;  // invalid: 90
            host.frame.assign(640 * 480 * 3 / 2, '\x80');
        }
        REQUIRE(services.install(kTransportVsock));
    }
    // Before the services copy the host callbacks.
    bool prepare(bool address_space)
    {
        if (!address_space) host.host.address_space_write = nullptr;
        return true;
    }
    static Config config(int protocol_version, uint64_t area_size)
    {
        Config c;
        c.camera_protocol = protocol_version;
        c.address_space_size = area_size;
        return c;
    }
    std::unique_ptr<FakePipe> open(const std::string& name)
    {
        auto p = std::make_unique<FakePipe>(core);
        if (!p->open(name)) return nullptr;
        return p;
    }
    van::devices::goldfish::PipeCore core;
    RecordingHost host;
    Services services;
};

// qemuRunQuery(): the query with its NUL, then the "%08x" reply.
std::string query(FakePipe& p, const std::string& q)
{
    p.write(std::string(q.c_str(), q.size() + 1));
    return p.read_all();
}

std::string ok() { return protocol::camera_reply(true, ""); }

std::string ko(const std::string& text) { return protocol::camera_reply(false, std::string(text.c_str(), text.size() + 1)); }

}  // namespace

TEST(list_without_cameras_is_the_stock_reply)
{
    Rig rig(1, false);
    auto p = rig.open("pipe:qemud:camera");
    REQUIRE(p);
    CHECK_STR(query(*p, "list"), "00000004ok:\n");
    CHECK_STR(query(*p, "bogus"), protocol::camera_reply(false, std::string("Unknown query name\0", 19)));
    CHECK(rig.open("pipe:qemud:camera:name=webcam0") == nullptr);
}

TEST(protocol_one_needs_the_address_space_hook)
{
    Rig rig(1, true, false);
    auto p = rig.open("pipe:qemud:camera");
    REQUIRE(p);
    CHECK_STR(query(*p, "list"), "00000004ok:\n");
    CHECK(rig.open("pipe:qemud:camera:name=webcam0") == nullptr);
}

TEST(list_of_host_cameras)
{
    Rig rig;
    auto p = rig.open("pipe:qemud:camera");
    REQUIRE(p);
    const std::string list =
        "name=webcam0 channel=0 pix=" + std::to_string(kRgb32) +
        " dir=back sensor_orientation=90 framedims=640x480,320x240\n"
        "name=webcam1 channel=0 pix=" + std::to_string(kRgb32) +
        " dir=front sensor_orientation=90 framedims=640x480,320x240\n";
    CHECK_STR(query(*p, "list"), protocol::camera_reply(true, list));
    CHECK(rig.open("pipe:qemud:camera:name=webcam2") == nullptr);
    CHECK(rig.open("pipe:qemud:camera:name=webcamx") == nullptr);
    CHECK(rig.open("pipe:qemud:camera:dir=back") == nullptr);
}

TEST(protocol_one_frames_go_to_the_address_space)
{
    Rig rig;
    auto p = rig.open("pipe:qemud:camera:name=webcam0");
    REQUIRE(p);
    CHECK_STR(query(*p, "start"), protocol::camera_reply(false, std::string("Camera is not connected\0", 24)));
    CHECK_STR(query(*p, "connect"), ok());
    CHECK_STR(query(*p, "start"), ok());  // the largest listed size
    CHECK(rig.host.get(&RecordingHost::camera_starts) == (std::vector<std::tuple<int, int, int>>{{0, 640, 480}}));
    // GasQemuCamera::queryFrame(), split over two writes.
    const std::string q = "frame dim=320x240 pix=" + std::to_string(kYuv420) + " offset=65536 expcomp=0";
    p->write(q.substr(0, 10));
    CHECK(p->read_all().empty());
    p->write(std::string(q.c_str() + 10, q.size() - 10 + 1));
    CHECK_STR(p->read_all(), ok());
    auto as = rig.host.get(&RecordingHost::address_space);
    REQUIRE(as.count(65536) == 1);
    CHECK_EQ(as[65536].size(), 320u * 240 * 3 / 2);
    CHECK_STR(query(*p, "frame dim=640x480 pix=" + std::to_string(kRgb32) + " offset=0"), ok());
    as = rig.host.get(&RecordingHost::address_space);
    REQUIRE(as.count(0) == 1);
    CHECK_EQ(as[0].size(), 640u * 480 * 4);
    // time=1: "ok:" and the guest's elapsedRealtime (native int64).
    const std::string timed = query(*p, "frame dim=320x240 pix=" + std::to_string(kYuv420) + " offset=4096 time=1");
    REQUIRE(timed.size() == 8 + 3 + 8);
    CHECK_STR(timed.substr(0, 11), "0000000bok:");
    CHECK_STR(query(*p, "frame dim=641x480 pix=" + std::to_string(kRgb32) + " offset=0"),
              protocol::camera_reply(false, std::string("Invalid 'dim' parameter\0", 24)));
    CHECK_STR(query(*p, "disconnect"), protocol::camera_reply(false, std::string("Camera is not stopped\0", 22)));
    CHECK_STR(query(*p, "stop"), ok());
    CHECK_STR(query(*p, "disconnect"), ok());
    CHECK(rig.host.get(&RecordingHost::camera_stops) == std::vector<int>{0});
}

TEST(protocol_one_frames_stay_inside_the_area)
{
    // The offset is the guest's: a frame that does not fit in the area never
    // reaches address_space_write().
    constexpr uint64_t kArea = 1u << 20;
    constexpr uint64_t kLen = 320 * 240 * 3 / 2;
    Rig rig(1, true, true, kArea);
    auto p = rig.open("pipe:qemud:camera:name=webcam0");
    REQUIRE(p);
    CHECK_STR(query(*p, "connect"), ok());
    CHECK_STR(query(*p, "start"), ok());
    const std::string yuv = " pix=" + std::to_string(kYuv420);
    const auto frame = [&](const std::string& dim, const std::string& offset, const std::string& pix) {
        return query(*p, "frame dim=" + dim + pix + " offset=" + offset);
    };
    CHECK_STR(frame("320x240", std::to_string(kArea - kLen), yuv), ok());  // ends at the area's end
    const std::string bad_offset = ko("Invalid 'offset' parameter");
    CHECK_STR(frame("320x240", std::to_string(kArea - kLen + 1), yuv), bad_offset);
    CHECK_STR(frame("320x240", std::to_string(kArea), yuv), bad_offset);
    CHECK_STR(frame("320x240", "18446744073709551615", yuv), bad_offset);  // offset + len wraps
    CHECK_STR(frame("320x240", "18446744073709551616", yuv), bad_offset);  // not a uint64
    CHECK_STR(frame("320x240", "-1", yuv), bad_offset);
    CHECK_STR(frame("320x240", "4096x", yuv), bad_offset);
    CHECK_STR(frame("320x240", "", yuv), bad_offset);
    // 640x480 RGB32 (1.2 MB) does not fit a 1 MiB area at any offset.
    CHECK_STR(frame("640x480", "0", " pix=" + std::to_string(kRgb32)), bad_offset);
    // Sizes above what the list offers (1280x1280) are refused, at start too.
    const std::string bad_dim = ko("Invalid 'dim' parameter");
    CHECK_STR(frame("8192x8192", "0", " pix=" + std::to_string(kRgb32)), bad_dim);
    CHECK_STR(frame("1282x720", "0", yuv), bad_dim);
    CHECK_STR(frame("640x1282", "0", yuv), bad_dim);
    const auto as = rig.host.get(&RecordingHost::address_space);
    CHECK_EQ(as.size(), 1u);
    CHECK(as.count(kArea - kLen) == 1);
    CHECK_STR(query(*p, "stop"), ok());
    CHECK_STR(query(*p, "start dim=1920x1080 pix=" + std::to_string(kYuv420)), bad_dim);
    CHECK(rig.host.get(&RecordingHost::camera_starts) == (std::vector<std::tuple<int, int, int>>{{0, 640, 480}}));
}

TEST(protocol_one_frames_up_to_the_largest_size)
{
    // 1280x1280 RGB32 is the largest frame the services write (host.h).
    Rig rig;
    {
        std::lock_guard lock(rig.host.mu);
        rig.host.cameras[0].sizes[1] = {1280, 1280};
    }
    auto p = rig.open("pipe:qemud:camera:name=webcam0");
    REQUIRE(p);
    CHECK_STR(query(*p, "connect"), ok());
    CHECK_STR(query(*p, "start dim=1280x1280 pix=" + std::to_string(kRgb32)), ok());
    const uint64_t last = Config{}.address_space_size - 1280u * 1280 * 4;
    CHECK_STR(query(*p, "frame dim=1280x1280 pix=" + std::to_string(kRgb32) + " offset=" + std::to_string(last)),
              ok());
    const auto as = rig.host.get(&RecordingHost::address_space);
    REQUIRE(as.count(last) == 1);
    CHECK_EQ(as.at(last).size(), 1280u * 1280 * 4);
}

TEST(protocol_zero_frames_come_through_the_pipe)
{
    Rig rig(0, true, false);
    auto p = rig.open("pipe:qemud:camera:name=webcam1");
    REQUIRE(p);
    CHECK_STR(query(*p, "connect"), ok());
    CHECK_STR(query(*p, "start dim=320x240 pix=" + std::to_string(kYuv420)), ok());
    CHECK_STR(query(*p, "start dim=320x240 pix=" + std::to_string(kYuv420)),
              protocol::camera_reply(true, std::string("Camera is already started\0", 26)));
    const size_t video = 320 * 240 * 3 / 2, preview = 320 * 240 * 4;
    const std::string r = query(*p, "frame video=" + std::to_string(video) + " preview=" + std::to_string(preview) +
                                        " whiteb=1,1,1 expcomp=1 time=1");
    REQUIRE(r.size() == 8 + 3 + video + preview + 8);
    char size[16];
    std::snprintf(size, sizeof(size), "%08zx", 3 + video + preview + 8);
    CHECK_STR(r.substr(0, 11), std::string(size) + "ok:");
    // The host had no frame of this size: black (full range), and opaque RGB.
    CHECK_EQ(static_cast<int>(static_cast<uint8_t>(r[11])), 0);
    CHECK_EQ(static_cast<int>(static_cast<uint8_t>(r[11 + video])), 0);
    CHECK_EQ(static_cast<int>(static_cast<uint8_t>(r[11 + video + 3])), 0xff);
    CHECK_STR(query(*p, "frame video=5"), protocol::camera_reply(false, std::string("Frame size mismatch\0", 20)));
    p.reset();  // closing stops the camera
    CHECK(rig.host.get(&RecordingHost::camera_stops) == std::vector<int>{1});
}

TEST(frames_are_full_range)
{
    // The host's NV21 is full range (JFIF): the guest's YUV frame (a still,
    // which the API 37 HAL fills into JFIF buffers) passes its bytes, and its
    // RGB32 frame (the preview) is their JFIF decode, so both show one frame
    // alike. A grey Y keeps its level in RGB; the rest is pseudo-random.
    constexpr int kW = 640, kH = 480;
    constexpr size_t kPx = size_t(kW) * kH;
    std::string nv21(kPx * 3 / 2, '\0');
    uint32_t seed = 12345;
    for (char& c : nv21) {
        seed = seed * 1103515245u + 12345u;
        c = static_cast<char>(seed >> 16);
    }
    // 2x2 grey blocks (Y 0, 16, 128, 255; U = V = 128) at the start of row 0
    const uint8_t greys[] = {0, 16, 128, 255};
    for (int i = 0; i < 4; i++) {
        for (int dy = 0; dy < 2; dy++)
            for (int dx = 0; dx < 2; dx++) nv21[size_t(dy) * kW + size_t(2 * i + dx)] = static_cast<char>(greys[i]);
        nv21[kPx + size_t(2 * i)] = static_cast<char>(128);
        nv21[kPx + size_t(2 * i) + 1] = static_cast<char>(128);
    }
    Rig rig;
    {
        std::lock_guard lock(rig.host.mu);
        rig.host.frame = nv21;
    }
    auto p = rig.open("pipe:qemud:camera:name=webcam0");
    REQUIRE(p);
    CHECK_STR(query(*p, "connect"), ok());
    CHECK_STR(query(*p, "start"), ok());  // 640x480
    constexpr uint64_t kRgbAt = 2u << 20;
    CHECK_STR(query(*p, "frame dim=640x480 pix=" + std::to_string(kYuv420) + " offset=0"), ok());
    CHECK_STR(query(*p, "frame dim=640x480 pix=" + std::to_string(kRgb32) + " offset=" + std::to_string(kRgbAt)),
              ok());
    const auto as = rig.host.get(&RecordingHost::address_space);
    REQUIRE(as.count(0) == 1 && as.count(kRgbAt) == 1);
    const auto* yuv = reinterpret_cast<const uint8_t*>(as.at(0).data());
    const auto* rgb = reinterpret_cast<const uint8_t*>(as.at(kRgbAt).data());
    REQUIRE(as.at(0).size() == kPx * 3 / 2 && as.at(kRgbAt).size() == kPx * 4);
    // I420: the Y plane is the host's; U and V planes from its V U pairs
    CHECK(std::memcmp(yuv, nv21.data(), kPx) == 0);
    for (int i = 0; i < 4; i++) {
        const uint8_t* px = rgb + size_t(2 * i) * 4;
        CHECK_EQ(int(px[0]), int(greys[i]));
        CHECK_EQ(int(px[1]), int(greys[i]));
        CHECK_EQ(int(px[2]), int(greys[i]));
        CHECK_EQ(int(px[3]), 0xff);
    }
    // The RGB32 frame against a floating-point JFIF decode of the YUV frame
    const uint8_t* u_plane = yuv + kPx;
    const uint8_t* v_plane = yuv + kPx + kPx / 4;
    const auto channel = [](double v) { return std::lround(v < 0 ? 0 : v > 255 ? 255 : v); };
    int off = 0, worst = 0;
    for (int row = 0; row < kH; row++) {
        for (int col = 0; col < kW; col++) {
            const size_t i = size_t(row) * kW + size_t(col);
            const size_t ci = size_t(row / 2) * (kW / 2) + size_t(col / 2);
            const double yy = yuv[i], uu = u_plane[ci] - 128.0, vv = v_plane[ci] - 128.0;
            const long want[3] = {channel(yy + 1.402 * vv), channel(yy - 0.344136 * uu - 0.714136 * vv),
                                  channel(yy + 1.772 * uu)};
            for (int k = 0; k < 3; k++) {
                const int d = int(std::labs(long(rgb[i * 4 + size_t(k)]) - want[k]));
                worst = d > worst ? d : worst;
                if (d > 1) off++;
            }
        }
    }
    CHECK_EQ(off, 0);
    if (off) std::fprintf(stderr, "%d channels differ by more than 1 (at most %d)\n", off, worst);
}

TEST(long_queries_are_refused)
{
    Rig rig;
    auto p = rig.open("pipe:qemud:camera");
    REQUIRE(p);
    p->write(std::string(9000, 'a'));
    CHECK_STR(p->read_all(), protocol::camera_reply(false, std::string("Query is too long\0", 18)));
}
