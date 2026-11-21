// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:gps (unframed NMEA, 1 Hz repeat), qemud:fingerprintlisten (as the
// API 37 fingerprint HAL: "listen", then "on:<id>" / "off") and
// qemud:hw-control (the lights protocol of older images).
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "fake_pipe.h"
#include "manual_scheduler.h"
#include "recording_host.h"
#include "van/services/services.h"

using namespace van::services;
using van_test::FakePipe;
using van_test::ManualScheduler;
using van_test::qemud_frames;
using van_test::qemud_send;
using van_test::RecordingHost;

namespace {

constexpr uint64_t kMs = 1'000'000;

struct Rig {
    Rig() : services(core, &host.host, {}, &scheduler) { REQUIRE(services.install(kTransportVsock)); }
    std::unique_ptr<FakePipe> open(const std::string& name)
    {
        auto p = std::make_unique<FakePipe>(core);
        REQUIRE(p->open(name));
        return p;
    }
    van::devices::goldfish::PipeCore core;
    ManualScheduler scheduler;
    RecordingHost host;
    Services services;
};

VanLocation fix(double lat, double lon)
{
    VanLocation l{};
    l.latitude_deg = lat;
    l.longitude_deg = lon;
    return l;
}

size_t sentences(const std::string& s, const char* type)
{
    size_t n = 0;
    for (size_t pos = s.find(type); pos != std::string::npos; pos = s.find(type, pos + 1)) n++;
    return n;
}

}  // namespace

TEST(gps_fixes_and_repeats)
{
    Rig rig;
    rig.services.location_update(fix(10, 20));  // no client yet: kept
    auto p = rig.open("pipe:qemud:gps");
    CHECK(rig.host.get(&RecordingHost::location_calls) == std::vector<bool>{true});
    std::string out = p->read_all();
    CHECK_EQ(sentences(out, "$GPGGA,"), 1u);
    CHECK_EQ(sentences(out, "$GPRMC,"), 1u);
    CHECK(out.find("$GPGGA,") < out.find("$GPRMC,"));
    CHECK(out.find(",1000.0000,N,02000.0000,E,") != std::string::npos);
    rig.scheduler.advance(999 * kMs);
    CHECK(p->read_all().empty());
    rig.scheduler.advance(1 * kMs);
    CHECK_EQ(sentences(p->read_all(), "$GPRMC,"), 1u);
    // A host fix goes out at once; the repeat waits 1.5 s, then 1 s.
    VanLocation south = fix(-33.5, -70.25);
    van_services_location_update(rig.services.handle(), &south);
    out = p->read_all();
    CHECK(out.find(",3330.0000,S,07015.0000,W,") != std::string::npos);
    rig.scheduler.advance(1499 * kMs);
    CHECK(p->read_all().empty());
    rig.scheduler.advance(1 * kMs);
    CHECK_EQ(sentences(p->read_all(), "$GPGGA,"), 1u);
    rig.scheduler.advance(3000 * kMs);
    CHECK_EQ(sentences(p->read_all(), "$GPGGA,"), 3u);
    // Guest bytes are ignored; an invalid fix is dropped.
    p->write("anything");
    rig.services.location_update(fix(95, 0));
    CHECK(p->read_all().empty());
    p.reset();
    CHECK(rig.host.get(&RecordingHost::location_calls) == (std::vector<bool>{true, false}));
    rig.scheduler.advance(5000 * kMs);
    CHECK_EQ(rig.scheduler.pending(), 0u);
}

TEST(fingerprint_listen_and_touches)
{
    Rig rig;
    auto p = rig.open("pipe:qemud:fingerprintlisten");
    qemud_send(*p, "listen");
    CHECK(p->read_all().empty());
    rig.services.fingerprint_touch(12345);
    van_services_fingerprint_touch(rig.services.handle(), 0);
    // The HAL: recv, buf[n] = 0, then sscanf "on:%d" / strcmp "off".
    const auto frames = qemud_frames(p->read_all());
    CHECK(frames == (std::vector<std::string>{std::string("on:12345\0", 9), std::string("off\0", 4)}));
}

TEST(hw_control_lights)
{
    Rig rig;
    auto p = rig.open("pipe:qemud:hw-control");
    qemud_send(*p, "power:light:get-brightness:lcd_backlight");
    CHECK(qemud_frames(p->read_all()) == std::vector<std::string>{std::string("255\0", 4)});
    qemud_send(*p, "power:light:brightness:lcd_backlight:77");
    qemud_send(*p, "power:light:brightness:keyboard_backlight:999");
    qemud_send(*p, "power:light:brightness:nothing:5");
    CHECK(p->read_all().empty());
    qemud_send(*p, "power:light:get-brightness:lcd_backlight");
    qemud_send(*p, "power:light:get-brightness:keyboard_backlight");
    qemud_send(*p, "power:light:get-brightness:nothing");
    CHECK(qemud_frames(p->read_all()) ==
          (std::vector<std::string>{std::string("077\0", 4), std::string("255\0", 4), std::string("000\0", 4)}));
    CHECK(rig.host.get(&RecordingHost::lights) ==
          (std::vector<std::pair<std::string, unsigned>>{{"lcd_backlight", 77}, {"keyboard_backlight", 255}}));
}
