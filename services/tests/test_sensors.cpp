// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:sensors against the message sequence of the stock emulator in the R1
// oracle trace (API 37.0, emulator 37.2.13): the multihal's "list-sensors"
// connection, then its listener connection with "time:", "set-delay:200"
// and one "set:<name>:1" per available sensor, each answered at once with
// every enabled sensor's report, "guest-sync:" and "sync:". The test clock
// is set to the oracle's host times, so the expected frames are the
// oracle's, byte for byte.
#include <memory>
#include <string>
#include <tuple>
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
    explicit Rig(Config config = {}) : services(core, &host.host, std::move(config), &scheduler)
    {
        REQUIRE(services.install(kTransportVsock));
    }
    std::unique_ptr<FakePipe> sensors()
    {
        auto p = std::make_unique<FakePipe>(core);
        REQUIRE(p->open("pipe:qemud:sensors"));
        return p;
    }
    void push(VanSensor s, std::vector<float> v) { services.sensor_event(s, v.data(), static_cast<int>(v.size())); }
    // The values of the oracle run, each pushed once (measurement id 1).
    void push_oracle_values()
    {
        push(VAN_SENSOR_ACCELERATION, {0, 9.77631f, 0.812349f});
        push(VAN_SENSOR_GYROSCOPE, {0, 0, 0});
        push(VAN_SENSOR_MAGNETIC_FIELD, {0, 9.88766f, -47.7452f});
        push(VAN_SENSOR_ORIENTATION, {-0.0829031f, 0, 0});
        push(VAN_SENSOR_TEMPERATURE, {0});
        push(VAN_SENSOR_PROXIMITY, {1});
        push(VAN_SENSOR_LIGHT, {0});
        push(VAN_SENSOR_PRESSURE, {1013.25f});
        push(VAN_SENSOR_HUMIDITY, {0});
    }

    van::devices::goldfish::PipeCore core;
    ManualScheduler scheduler;
    RecordingHost host;
    Services services;
};

const std::vector<std::string> kOracleOrder = {
    "acceleration:0:9.77631:0.812349:1",
    "gyroscope:0:0:0:1",
    "magnetic:0:9.88766:-47.7452:1",
    "orientation:-0.0829031:0:0:1",
    "temperature:0:1",
    "proximity:1:1",
    "light:0:1",
    "pressure:1013.25:1",
    "humidity:0:1",
    "magnetic-uncalibrated:0:9.88766:-47.7452:1",
    "gyroscope-uncalibrated:0:0:0:1",
    "acceleration-uncalibrated:0:9.77631:0.812349:1",
};

}  // namespace

TEST(list_sensors_mask)
{
    {
        Rig rig;
        auto p = rig.sensors();
        qemud_send(*p, "list-sensors");
        CHECK(qemud_frames(p->read_all()) == std::vector<std::string>{"133119"});  // the oracle's answer
    }
    {
        Rig rig;
        {
            std::lock_guard lock(rig.host.mu);
            rig.host.sensor_mask = 0x7 | (1u << 25);  // bits beyond the guest's list are cut
        }
        auto p = rig.sensors();
        qemud_send(*p, "list-sensors");
        CHECK(qemud_frames(p->read_all()) == std::vector<std::string>{"7"});
    }
    {
        Config c;
        c.sensors_mask = 0x21;
        Rig rig(c);
        auto p = rig.sensors();
        qemud_send(*p, "list-sensors");
        CHECK(qemud_frames(p->read_all()) == std::vector<std::string>{"33"});
    }
}

TEST(oracle_sequence_byte_for_byte)
{
    Rig rig;
    rig.push_oracle_values();
    {
        // First connection: the mask, then the multihal closes it.
        auto p = rig.sensors();
        qemud_send(*p, "list-sensors");
        CHECK(qemud_frames(p->read_all()) == std::vector<std::string>{"133119"});
    }
    auto p = rig.sensors();
    auto& clock = rig.scheduler.manual_clock();
    clock.now = 3715890000;
    qemud_send(*p, "time:3652887584");
    qemud_send(*p, "set-delay:200");
    CHECK(p->read_all().empty());  // nothing enabled yet
    const char* names[] = {"acceleration", "gyroscope", "magnetic-field", "orientation", "temperature", "proximity",
                           "light", "pressure", "humidity", "magnetic-field-uncalibrated", "gyroscope-uncalibrated",
                           "acceleration-uncalibrated"};
    const uint64_t sync_us[] = {3715967, 3716051, 3716128, 3716203, 3716284, 3716369,
                                3716458, 3716556, 3716702, 3716809, 3716925, 3717056};
    const char* guest_sync[] = {"3652964584", "3653048584", "3653125584", "3653200584", "3653281584", "3653366584",
                                "3653455584", "3653553584", "3653699584", "3653806584", "3653922584", "3654053584"};
    for (size_t i = 0; i < 12; i++) {
        rig.scheduler.advance_to(sync_us[i] * 1000);
        qemud_send(*p, std::string("set:") + names[i] + ":1");
        std::vector<std::string> expected(kOracleOrder.begin(), kOracleOrder.begin() + static_cast<long>(i) + 1);
        expected.push_back(std::string("guest-sync:") + guest_sync[i]);
        expected.push_back("sync:" + std::to_string(sync_us[i]));
        const auto got = qemud_frames(p->read_all());
        CHECK(got == expected);
        if (got != expected) {
            for (const auto& f : got) std::fprintf(stderr, "  got '%s'\n", f.c_str());
        }
    }
    // Then every 200 ms, counted from the last change.
    rig.scheduler.advance(199 * kMs);
    CHECK(p->read_all().empty());
    rig.scheduler.advance(1 * kMs);
    auto got = qemud_frames(p->read_all());
    REQUIRE(got.size() == 14);
    CHECK(std::vector<std::string>(got.begin(), got.begin() + 12) == kOracleOrder);
    CHECK_STR(got[13], "sync:3917056");
    rig.scheduler.advance(1000 * kMs);
    CHECK_EQ(qemud_frames(p->read_all()).size(), 5u * 14);
    // The host was asked for each sensor at the client's 200 ms.
    const auto calls = rig.host.get(&RecordingHost::sensor_calls);
    REQUIRE(calls.size() == 12);
    for (const auto& [id, on, ms] : calls) {
        CHECK(on);
        CHECK_EQ(ms, 200u);
        CHECK(kDefaultSensorsMask & (1u << id));
    }
}

TEST(delay_changes_disable_and_close)
{
    Rig rig;
    auto p = rig.sensors();
    qemud_send(*p, "set:proximity:1");
    CHECK(qemud_frames(p->read_all()).size() == 3);  // proximity, guest-sync, sync (default 800 ms)
    rig.scheduler.advance(799 * kMs);
    CHECK(p->read_all().empty());
    rig.scheduler.advance(1 * kMs);
    CHECK_EQ(qemud_frames(p->read_all()).size(), 3u);
    // A new delay while enabled reports at once and restarts the period.
    qemud_send(*p, "set-delay:66");
    CHECK_EQ(qemud_frames(p->read_all()).size(), 3u);
    rig.scheduler.advance(66 * kMs);
    CHECK_EQ(qemud_frames(p->read_all()).size(), 3u);
    // Below the minimum period (10 ms) the services report at the minimum.
    qemud_send(*p, "set-delay:1");
    p->read_all();
    rig.scheduler.advance(100 * kMs);
    CHECK_EQ(qemud_frames(p->read_all()).size(), 30u);
    qemud_send(*p, "set:proximity:0");
    CHECK(qemud_frames(p->read_all()) == (std::vector<std::string>{"guest-sync:" + std::to_string(rig.scheduler.clock().now_ns()),
                                                                   "sync:" + std::to_string(rig.scheduler.clock().now_ns() / 1000)}));
    rig.scheduler.advance(1000 * kMs);
    CHECK(p->read_all().empty());
    CHECK_EQ(rig.scheduler.pending(), 0u);
    const auto calls = rig.host.get(&RecordingHost::sensor_calls);
    const std::vector<std::tuple<int, bool, uint32_t>> expected = {
        {VAN_SENSOR_PROXIMITY, true, 800},
        {VAN_SENSOR_PROXIMITY, true, 66},
        {VAN_SENSOR_PROXIMITY, true, 10},
        {VAN_SENSOR_PROXIMITY, false, 0},
    };
    CHECK(calls == expected);
}

TEST(two_clients_union_and_fastest_period)
{
    Rig rig;
    auto a = rig.sensors();
    auto b = rig.sensors();
    qemud_send(*a, "set-delay:500");
    qemud_send(*a, "set:light:1");
    qemud_send(*b, "set-delay:100");
    qemud_send(*b, "set:light:1");
    qemud_send(*b, "set:gyroscope:1");
    a.reset();  // the first client closes: light stays on at 100 ms
    b.reset();
    const auto calls = rig.host.get(&RecordingHost::sensor_calls);
    const std::vector<std::tuple<int, bool, uint32_t>> expected = {
        {VAN_SENSOR_LIGHT, true, 500},
        {VAN_SENSOR_LIGHT, true, 100},
        {VAN_SENSOR_GYROSCOPE, true, 100},
        {VAN_SENSOR_GYROSCOPE, false, 0},
        {VAN_SENSOR_LIGHT, false, 0},
    };
    CHECK(calls == expected);
    CHECK_EQ(rig.scheduler.pending(), 0u);
}

TEST(host_values_twins_and_measurement_ids)
{
    Rig rig;
    auto p = rig.sensors();
    qemud_send(*p, "set:acceleration:1");
    qemud_send(*p, "set:acceleration-uncalibrated:1");
    auto f = qemud_frames(p->read_all());
    REQUIRE(f.size() == 7);
    CHECK_STR(f[3], "acceleration:0:9.81:0:0");  // the default, never pushed: id 0
    CHECK_STR(f[4], "acceleration-uncalibrated:0:9.81:0:0");
    rig.push(VAN_SENSOR_ACCELERATION, {1.5f, -2, 3, 99});  // the 4th value is cut
    rig.push(VAN_SENSOR_ACCELERATION_UNCALIBRATED, {7});    // only x of the twin
    rig.scheduler.advance(800 * kMs);
    f = qemud_frames(p->read_all());
    REQUIRE(f.size() == 4);
    CHECK_STR(f[0], "acceleration:1.5:-2:3:1");
    CHECK_STR(f[1], "acceleration-uncalibrated:7:-2:3:2");
    const float v = 1;
    van_services_sensor_event(rig.services.handle(), 42, &v, 1);  // ignored
    van_services_sensor_event(rig.services.handle(), -1, &v, 1);
    van_services_sensor_event(nullptr, VAN_SENSOR_LIGHT, &v, 1);
}

TEST(unavailable_sensors_wake_and_unknown_requests)
{
    Rig rig;
    auto p = rig.sensors();
    qemud_send(*p, "set:hinge-angle0:1");  // not in the default mask
    qemud_send(*p, "set:no-such-sensor:1");
    qemud_send(*p, "set:");
    qemud_send(*p, "bogus");
    CHECK(p->read_all().empty());
    qemud_send(*p, "wake");
    CHECK(qemud_frames(p->read_all()) == std::vector<std::string>{"wake"});
    CHECK(rig.host.get(&RecordingHost::sensor_calls).empty());
}

TEST(a_guest_that_does_not_read_bounds_the_queue)
{
    Rig rig;
    auto p = rig.sensors();
    qemud_send(*p, "set-delay:10");
    for (const char* n : {"acceleration", "gyroscope", "magnetic-field", "orientation", "pressure"}) {
        qemud_send(*p, std::string("set:") + n + ":1");
    }
    rig.scheduler.advance(60'000 * kMs);  // a minute of 10 ms reports, never read
    const std::string queued = p->read_all();
    CHECK(queued.size() < 9 * 1024);
    // Reading resumes the reports.
    rig.scheduler.advance(10 * kMs);
    CHECK_EQ(qemud_frames(p->read_all()).size(), 7u);
}

TEST(without_a_scheduler_reports_follow_requests_only)
{
    van::devices::goldfish::PipeCore core;
    Services services(core, nullptr, {}, nullptr);
    REQUIRE(services.install(kTransportVsock));
    FakePipe p(core);
    REQUIRE(p.open("pipe:qemud:sensors"));
    qemud_send(p, "set:light:1");
    CHECK_EQ(qemud_frames(p.read_all()).size(), 3u);
}
