// SPDX-License-Identifier: GPL-2.0-or-later
//
// The qemud multiplexer and qemud:boot-properties, driven as the API 37
// guest's qemu-props does it (R1 oracle: "0004" then "list", the list
// frames, a lone NUL frame, the guest closes).
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "fake_pipe.h"
#include "recording_host.h"
#include "van/services/services.h"

using namespace van::services;
using van_test::FakePipe;
using van_test::qemud_frames;
using van_test::qemud_send;
using van_test::RecordingHost;

namespace {

struct Rig {
    explicit Rig(Config config = test_config(), bool with_host = true)
        : services(core, with_host ? &host.host : nullptr, std::move(config), nullptr)
    {
        REQUIRE(services.install(kTransportVsock));
    }
    static Config test_config()
    {
        Config c;
        c.timezone = "Etc/UTC";  // never the build machine's zone
        return c;
    }
    std::unique_ptr<FakePipe> pipe(const std::string& name)
    {
        auto p = std::make_unique<FakePipe>(core);
        if (!p->open(name)) return nullptr;
        return p;
    }

    van::devices::goldfish::PipeCore core;
    RecordingHost host;
    Services services;
};

}  // namespace

TEST(qemud_connects_by_service_name)
{
    Rig rig;
    CHECK(rig.pipe("pipe:qemud:boot-properties") != nullptr);
    CHECK(rig.pipe("qemud:sensors") != nullptr);           // "pipe:" is optional
    CHECK(rig.pipe("pipe:qemud:camera:name=webcam0") == nullptr);  // no such camera
    CHECK(rig.pipe("pipe:qemud:no-such-service") == nullptr);
    CHECK(rig.pipe("pipe:qemud") == nullptr);                // no service name
    CHECK(rig.pipe("pipe:qemud:") == nullptr);
    CHECK(rig.pipe("pipe:qemud:boot-properties:extra") != nullptr);  // a param is fine
    CHECK(rig.pipe("pipe:opengles") == nullptr);             // graphics belong to gfx
    CHECK_EQ(rig.services.live_connections(), 0u);           // all closed again
}

TEST(boot_properties_list_as_qemu_props_reads_it)
{
    Rig rig;
    auto p = rig.pipe("pipe:qemud:boot-properties");
    REQUIRE(p);
    int code = 0;
    CHECK(p->read(16384, &code).empty());
    CHECK_EQ(code, PIPE_ERROR_AGAIN);
    p->wake_on(PIPE_WAKE_READ);
    CHECK_EQ(p->signalled, 0u);
    qemud_send(*p, "list");  // "0004", then "list", as two writes
    CHECK_EQ(p->signalled & PIPE_WAKE_READ, unsigned{PIPE_WAKE_READ});
    const auto frames = qemud_frames(p->read_all());
    const std::vector<std::string> expected = {
        "qemu.sf.fake_camera=back", "qemu.hw.mainkeys=0",    "qemu.sf.lcd_density=440",
        "net.wifi_mac_prefix=5554", "qemu.timezone=Etc/UTC", std::string(1, '\0'),
    };
    REQUIRE(frames.size() == expected.size());
    for (size_t i = 0; i < expected.size(); i++) CHECK_STR(frames[i], expected[i]);
    CHECK(rig.host.get(&RecordingHost::events) == std::vector<VanGuestEvent>{VAN_GUEST_EVENT_BOOT_PROPERTIES});
    CHECK_EQ(rig.services.guest_status().boots, 1u);
}

TEST(boot_properties_wire_bytes_of_the_oracle_list)
{
    // The stock emulator's list for the R1 run (timezone generic here).
    Config c;
    c.use_default_boot_properties = false;
    c.auto_fake_camera = false;
    c.boot_properties = {{"ro.opengles.version", "196609"},  {"qemu.sf.fake_camera", "back"},
                         {"dalvik.vm.heapsize", "576m"},     {"qemu.hw.mainkeys", "0"},
                         {"qemu.sf.lcd_density", "440"},     {"net.wifi_mac_prefix", "5784"},
                         {"qemu.timezone", "America/New_York"}};
    Rig rig(c);
    auto p = rig.pipe("pipe:qemud:boot-properties");
    REQUIRE(p);
    qemud_send(*p, "list");
    static const char kExpected[] = "001aro.opengles.version=196609"
                                    "0018qemu.sf.fake_camera=back"
                                    "0017dalvik.vm.heapsize=576m"
                                    "0012qemu.hw.mainkeys=0"
                                    "0017qemu.sf.lcd_density=440"
                                    "0018net.wifi_mac_prefix=5784"
                                    "001eqemu.timezone=America/New_York"
                                    "0001\0";
    CHECK_STR(p->read_all(), std::string(kExpected, sizeof(kExpected) - 1));
}

TEST(boot_properties_configured_set_and_host_provider)
{
    Config c = Rig::test_config();
    c.boot_properties = {{"qemu.sf.lcd_density", "320"}, {"qemu.test", "a b"}, {"bad name", "1"}};
    Rig rig(c);
    CHECK(rig.services.set_boot_property("qemu.extra", "1"));
    CHECK(rig.services.set_boot_property("qemu.hw.mainkeys", nullptr));  // removed
    CHECK(!rig.services.set_boot_property("x=y", "1"));
    CHECK(!rig.services.set_boot_property("qemu.long", std::string(92, 'v').c_str()));
    CHECK(rig.services.set_boot_property("qemu.max", std::string(91, 'v').c_str()));
    CHECK_EQ(van_services_boot_property_set(rig.services.handle(), "qemu.c", "2"), 0);
    CHECK_EQ(van_services_boot_property_set(rig.services.handle(), "", "2"), -1);
    {
        std::lock_guard lock(rig.host.mu);
        rig.host.extra_properties = {{"qemu.extra", "host"}, {"qemu.timezone", "Asia/Tokyo"}, {"qemu.test", std::nullopt}};
        rig.host.cameras.resize(1);  // a listed host camera: no fake camera
        rig.host.cameras[0].sizes[0] = {640, 480};
    }
    auto p = rig.pipe("pipe:qemud:boot-properties");
    REQUIRE(p);
    qemud_send(*p, "list");
    const auto frames = qemud_frames(p->read_all());
    const std::vector<std::string> expected = {
        "qemu.sf.fake_camera=none", "qemu.sf.lcd_density=320", "net.wifi_mac_prefix=5554",
        "qemu.extra=host",          "qemu.max=" + std::string(91, 'v'), "qemu.c=2",
        "qemu.timezone=Asia/Tokyo", std::string(1, '\0'),
    };
    REQUIRE(frames.size() == expected.size());
    for (size_t i = 0; i < expected.size(); i++) CHECK_STR(frames[i], expected[i]);
}

TEST(fake_camera_follows_the_camera_list)
{
    // qemu.sf.fake_camera is "none" only when qemud:camera lists a host
    // camera; otherwise the guest would have no camera at all.
    const auto fake_camera = [](int protocol, VanCameraSize size) {
        Config c = Rig::test_config();
        c.camera_protocol = protocol;
        Rig rig(c);
        {
            std::lock_guard lock(rig.host.mu);
            rig.host.cameras.resize(1);
            rig.host.cameras[0].sizes[0] = size;
        }
        auto p = rig.pipe("pipe:qemud:boot-properties");
        REQUIRE(p);
        qemud_send(*p, "list");
        const auto frames = qemud_frames(p->read_all());
        return frames.empty() ? std::string() : frames[0];
    };
    CHECK_STR(fake_camera(1, {640, 480}), "qemu.sf.fake_camera=none");
    CHECK_STR(fake_camera(0, {640, 480}), "qemu.sf.fake_camera=none");
    CHECK_STR(fake_camera(1, {1920, 1080}), "qemu.sf.fake_camera=back");  // no size the guest takes
    CHECK_STR(fake_camera(1, {0, 0}), "qemu.sf.fake_camera=back");

    // Protocol 1 without address_space_write lists no camera (the services
    // copy the host callbacks at construction: a rig of its own).
    for (const int protocol : {1, 0}) {
        Config c = Rig::test_config();
        c.camera_protocol = protocol;
        van::devices::goldfish::PipeCore core;
        RecordingHost host;
        host.host.address_space_write = nullptr;
        {
            std::lock_guard lock(host.mu);
            host.cameras.resize(1);
            host.cameras[0].sizes[0] = {640, 480};
        }
        Services services(core, &host.host, c, nullptr);
        REQUIRE(services.install(kTransportVsock));
        auto list = std::make_unique<FakePipe>(core);
        REQUIRE(list->open("pipe:qemud:camera"));
        list->write(std::string("list", 5));
        const std::string reply = list->read_all();
        auto p = std::make_unique<FakePipe>(core);
        REQUIRE(p->open("pipe:qemud:boot-properties"));
        qemud_send(*p, "list");
        const auto frames = qemud_frames(p->read_all());
        REQUIRE(!frames.empty());
        if (protocol == 1) {
            CHECK_STR(reply, "00000004ok:\n");
            CHECK_STR(frames[0], "qemu.sf.fake_camera=back");
        } else {
            CHECK(reply != "00000004ok:\n");
            CHECK_STR(frames[0], "qemu.sf.fake_camera=none");
        }
    }
}

TEST(boot_property_limits_follow_qemu_props)
{
    CHECK(valid_boot_property("qemu.a", "b"));
    CHECK(valid_boot_property("qemu.a", ""));
    CHECK(!valid_boot_property("", "b"));
    CHECK(!valid_boot_property("a b", "c"));
    CHECK(!valid_boot_property("a\tb", "c"));
    CHECK(!valid_boot_property("a=b", "c"));
    CHECK(!valid_boot_property("qemu.a", std::string(92, 'x')));
    // name=value must fit qemu-props' 125-byte receive buffer.
    CHECK(valid_boot_property(std::string(33, 'n'), std::string(91, 'v')));
    CHECK(!valid_boot_property(std::string(34, 'n'), std::string(91, 'v')));
}

TEST(qemud_framing_in_pieces_and_unknown_requests)
{
    Rig rig;
    auto p = rig.pipe("pipe:qemud:boot-properties");
    REQUIRE(p);
    // Garbage request, then "list" split in the middle of the header.
    CHECK_EQ(p->write("0003foo00"), 9);
    CHECK_EQ(p->write_split("04list", 1), 6);
    const auto frames = qemud_frames(p->read_all());
    CHECK_EQ(frames.size(), 6u);
    // The whole connector and a request in one write, as some clients do.
    auto q = std::make_unique<FakePipe>(rig.core);
    const std::string all = std::string("pipe:qemud:boot-properties") + '\0' + "0004list";
    CHECK_EQ(q->write(all), static_cast<int>(all.size()));
    CHECK_EQ(qemud_frames(q->read_all()).size(), 6u);
}

TEST(qemud_poll_and_wakes)
{
    Rig rig;
    auto p = rig.pipe("pipe:qemud:boot-properties");
    REQUIRE(p);
    CHECK_EQ(p->poll(), unsigned{PIPE_POLL_OUT});
    p->wake_on(PIPE_WAKE_WRITE);  // writes never block
    CHECK_EQ(p->signalled, unsigned{PIPE_WAKE_WRITE});
    qemud_send(*p, "list");
    CHECK_EQ(p->poll(), unsigned{PIPE_POLL_OUT | PIPE_POLL_IN});
    p->signalled = 0;
    p->wake_on(PIPE_WAKE_READ);  // data already there: woken at once
    CHECK_EQ(p->signalled, unsigned{PIPE_WAKE_READ});
}

TEST(null_host_answers_like_a_bare_emulator)
{
    Rig rig(Rig::test_config(), false);
    auto p = rig.pipe("pipe:qemud:sensors");
    REQUIRE(p);
    qemud_send(*p, "list-sensors");
    const auto frames = qemud_frames(p->read_all());
    REQUIRE(frames.size() == 1);
    CHECK_STR(frames[0], "133119");
    auto cam = rig.pipe("pipe:qemud:camera");
    REQUIRE(cam);
    cam->write(std::string("list", 5));
    CHECK_STR(cam->read_all(), "00000004ok:\n");
}
