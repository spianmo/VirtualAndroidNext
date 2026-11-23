// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-vm-host: the in-process guest's host peripherals (src/vm_host.h)
// without a guest. van_vm_host copied by its size (a smaller caller's
// fields past its size read as 0, a larger one's extra fields ignored),
// refused for another version, too small a size and each bad value; the
// battery as the board shows it; the checks of a fix and a sensor event;
// a camera's latest frame (only the started size, nothing before the
// first frame, nothing after a stop), also from threads that push and
// read at once.
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "vm_host.h"

using namespace van::runtime::vm;
namespace gf = van::devices::goldfish;

namespace {

van_vm_host one_camera_host()
{
    van_vm_host h{};
    h.size = sizeof(h);
    h.version = VAN_VM_HOST_VERSION;
    h.sensors = 1u << VAN_VM_SENSOR_ACCELERATION | 1u << VAN_VM_SENSOR_PRESSURE;
    h.location = 1;
    h.camera_count = 1;
    h.cameras[0].facing = 0;
    h.cameras[0].orientation_deg = 90;
    h.cameras[0].sizes[0] = {640, 480};
    h.cameras[0].sizes[1] = {1280, 720};
    return h;
}

bool refused(van_vm_host h, const char* why_part)
{
    van_vm_host out{};
    std::string why;
    if (copy_host(h, &out, &why)) return false;
    if (why.find(why_part) == std::string::npos) {
        std::fprintf(stderr, "reason '%s' lacks '%s'\n", why.c_str(), why_part);
        return false;
    }
    return true;
}

}  // namespace

TEST(host_copied_by_size)
{
    van_vm_host out{};
    std::string why;
    const van_vm_host h = one_camera_host();
    REQUIRE(copy_host(h, &out, &why));
    CHECK(std::memcmp(&out, &h, sizeof(h)) == 0);

    // a later caller's struct: larger, its extra bytes not read
    struct Later {
        van_vm_host v1;
        uint64_t appended;
    } later{};
    later.v1 = h;
    later.v1.size = sizeof(later);
    later.appended = ~uint64_t{0};
    REQUIRE(copy_host(later.v1, &out, &why));
    CHECK_EQ(out.size, uint64_t{sizeof(van_vm_host)});
    CHECK_EQ(out.camera_count, 1u);
    CHECK_EQ(out.cameras[0].sizes[1].width, 1280u);

    // smaller than version 1's, another version
    van_vm_host small = h;
    small.size = sizeof(h) - 8;
    CHECK(refused(small, "smaller than version 1"));
    van_vm_host other = h;
    other.version = 2;
    CHECK(refused(other, "version 2"));
}

TEST(bad_hosts_refused)
{
    van_vm_host h = one_camera_host();
    h.sensors = uint64_t{1} << VAN_VM_SENSOR_COUNT;
    CHECK(refused(h, "sensor bit"));
    h = one_camera_host();
    h.location = 2;
    CHECK(refused(h, "location"));
    h = one_camera_host();
    h.camera_count = 3;
    CHECK(refused(h, "at most 2 cameras"));
    h = one_camera_host();
    h.cameras[0].facing = 2;
    CHECK(refused(h, "facing"));
    h = one_camera_host();
    h.cameras[0].orientation_deg = 45;
    CHECK(refused(h, "orientation"));
    h = one_camera_host();
    h.cameras[0].sizes[0] = {0, 0};
    CHECK(refused(h, "has no size"));
    h = one_camera_host();
    h.cameras[0].sizes[1] = {1281, 720};
    CHECK(refused(h, "1281x720"));
    h = one_camera_host();
    h.cameras[0].sizes[1] = {641, 480};
    CHECK(refused(h, "641x480"));
    h = one_camera_host();
    h.cameras[0].sizes[1] = {0, 480};
    CHECK(refused(h, "0x480"));
    h = one_camera_host();
    h.audio = 4;
    CHECK(refused(h, "audio"));
    h = one_camera_host();
    h.network = 2;
    CHECK(refused(h, "network"));
    // a second camera's size counts once it is listed
    h = one_camera_host();
    h.cameras[1].sizes[0] = {3, 3};
    van_vm_host out{};
    std::string why;
    CHECK(copy_host(h, &out, &why));
    h.camera_count = 2;
    CHECK(refused(h, "camera 1"));
}

TEST(battery_as_the_board_shows_it)
{
    van_vm_battery b{};
    van_vm_battery out{};
    CHECK(!copy_battery(b, &out));  // size 0
    b.size = sizeof(b);
    b.percent = 42;
    b.charging = 0;
    b.ac = 0;
    REQUIRE(copy_battery(b, &out));
    gf::BatteryState s = battery_state(out);
    CHECK_EQ(s.capacity_percent, 42u);
    CHECK(!s.ac_online);
    CHECK(s.status == gf::PowerSupplyStatus::Discharging);
    b.charging = 1;
    s = battery_state(b);
    CHECK(s.ac_online);
    CHECK(s.status == gf::PowerSupplyStatus::Charging);
    b.charging = 0;
    b.ac = 1;
    b.percent = 100;
    CHECK(battery_state(b).status == gf::PowerSupplyStatus::Full);
    b.percent = 150;
    CHECK_EQ(battery_state(b).capacity_percent, 100u);
    // unknown: on external power, full
    b.percent = -1;
    b.ac = 0;
    s = battery_state(b);
    CHECK(s.ac_online);
    CHECK_EQ(s.capacity_percent, 100u);
    CHECK(s.status == gf::PowerSupplyStatus::Full);
}

TEST(fix_and_sensor_checks)
{
    van_vm_location f{51.477928, -0.001545, NAN, NAN, NAN, NAN};
    CHECK(valid_location(f));
    f.latitude_deg = 90.5;
    CHECK(!valid_location(f));
    f.latitude_deg = NAN;
    CHECK(!valid_location(f));
    f.latitude_deg = 0;
    f.longitude_deg = -180.5;
    CHECK(!valid_location(f));
    const float v[4] = {0.0f, 9.81f, 0.0f, 1.0f};
    CHECK(valid_sensor_event(VAN_VM_SENSOR_ACCELERATION, v, 3));
    CHECK(valid_sensor_event(VAN_VM_SENSOR_RGBC_LIGHT, v, 4));
    CHECK(!valid_sensor_event(VAN_VM_SENSOR_RGBC_LIGHT, v, 5));
    CHECK(!valid_sensor_event(VAN_VM_SENSOR_COUNT, v, 1));
    CHECK(!valid_sensor_event(-1, v, 1));
    CHECK(!valid_sensor_event(0, nullptr, 1));
    CHECK(!valid_sensor_event(0, v, 0));
    const float bad[1] = {INFINITY};
    CHECK(!valid_sensor_event(0, bad, 1));
}

TEST(latest_frame)
{
    LatestFrame f;
    std::vector<uint8_t> a(nv21_size(4, 2), 7), b(nv21_size(4, 2), 9), out(nv21_size(4, 2), 0);
    int64_t ts = 0;
    // not started: dropped, nothing to read
    CHECK(!f.push(a.data(), a.size(), 4, 2, 1));
    CHECK(!f.read(out.data(), out.size(), &ts));
    f.start(4, 2);
    CHECK(f.started());
    CHECK(!f.read(out.data(), out.size(), &ts));  // no frame yet
    CHECK(!f.push(a.data(), a.size(), 2, 4, 1));  // another size
    CHECK(!f.push(a.data(), a.size() - 1, 4, 2, 1));  // too short
    CHECK(f.push(a.data(), a.size(), 4, 2, 11));
    CHECK(f.push(b.data(), b.size() + 5, 4, 2, 22));  // longer: its frame taken
    CHECK(!f.read(out.data(), out.size() + 1, &ts));  // another length
    REQUIRE(f.read(out.data(), out.size(), &ts));
    CHECK(out == b);
    CHECK_EQ(ts, int64_t{22});
    LatestFrame::Counts n = f.counts();
    CHECK_EQ(n.pushed, uint64_t{2});
    CHECK_EQ(n.dropped, uint64_t{2});
    CHECK_EQ(n.read, uint64_t{1});
    f.stop();
    CHECK(!f.started());
    CHECK(!f.push(a.data(), a.size(), 4, 2, 1));
    CHECK(!f.read(out.data(), out.size(), &ts));
    CHECK_EQ(f.counts().dropped, uint64_t{3});
    // a new start: no frame of the last one, the counts anew
    f.start(4, 2);
    CHECK(!f.read(out.data(), out.size(), &ts));
    CHECK_EQ(f.counts().pushed, uint64_t{0});
}

TEST(latest_frame_from_threads)
{
    // a host thread pushes frames of one value each, the guest's reads see
    // whole frames only
    constexpr uint32_t w = 64, h = 48;
    LatestFrame f;
    f.start(w, h);
    std::atomic<bool> done{false};
    std::thread pusher([&] {
        std::vector<uint8_t> frame(nv21_size(w, h));
        for (int i = 0; i < 2000; i++) {
            std::memset(frame.data(), i & 0xff, frame.size());
            f.push(frame.data(), frame.size(), w, h, i);
        }
        done.store(true);
    });
    std::vector<uint8_t> out(nv21_size(w, h));
    uint64_t reads = 0, torn = 0;
    while (!done.load() || reads == 0) {
        int64_t ts = 0;
        if (!f.read(out.data(), out.size(), &ts)) continue;
        reads++;
        for (uint8_t v : out) torn += v != static_cast<uint8_t>(ts & 0xff);
    }
    pusher.join();
    CHECK(reads > 0);
    CHECK_EQ(torn, uint64_t{0});
}
