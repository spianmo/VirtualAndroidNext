// SPDX-License-Identifier: GPL-2.0-or-later
//
// The services end to end through the devices' virtio-vsock and its pipe
// port (CID 2 port 5000), driven by the vsock guest of devices/tests/support
// in the order the API 37 image opens them at boot (R1 oracle): qemu-props'
// boot-properties and heartbeat, the sensors multihal, the camera provider,
// the fingerprint HAL, MultiDisplayProvider, the clipboard monitor, then
// qemu-props-bootcomplete. An EventLoop is the vsock executor and the
// services' scheduler, so periodic reports and host pushes from other
// threads arrive as they would at run time.
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "recording_host.h"
#include "van/devices/clock.h"
#include "van/devices/event_loop.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/vsock.h"
#include "van/devices/virtio/vsock_pipe.h"
#include "van/services/protocol.h"
#include "van/services/services.h"
#include "vsock_guest.h"

using namespace van::devices;
using namespace van::devices::virtio;
using namespace van::services;
using van_test::FakeGuest;
using van_test::GuestVsock;
using van_test::RecordingHost;
using van_test::VsockPacket;
namespace vs = van::devices::virtio::vsock;

namespace {

bool wait_for(const std::function<bool()>& done, int seconds = 10)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

struct Rig {
    explicit Rig(EventLoop& loop)
        : services(core, &host.host, config(), &loop),
          vsock(options(&loop)),
          transport(guest.memory, IrqLine(&irqs, 96), &vsock),
          g(transport, guest)
    {
        REQUIRE(services.install(kTransportVsock));
        vsock.listen(vs::kPipePort, vsock_pipe_acceptor(core));
    }
    static Config config()
    {
        Config c;
        c.timezone = "Etc/UTC";
        return c;
    }
    static VirtioVsock::Options options(Executor* executor)
    {
        VirtioVsock::Options o;
        o.executor = executor;
        return o;
    }

    // GuestVsock advertises one fwd_cnt; keep it per connection.
    void select(uint32_t port) { g.fwd_cnt = consumed_[port]; }
    void send_rw(uint32_t port, std::string_view data)
    {
        select(port);
        g.send_rw(port, vs::kPipePort, std::string(data));
    }

    // libqemupipe's qemu_pipe_open_ns() over vsock: connect, the connector.
    bool open(uint32_t port, const std::string& name)
    {
        consumed_[port] = 0;
        select(port);
        g.send(g.to_host(port, vs::kPipePort, vs::kOpRequest));
        VsockPacket p;
        if (!g.take(vs::kOpResponse, p) || p.h.dst_port != port) return false;
        send_rw(port, name + std::string(1, '\0'));
        return !g.take(vs::kOpRst, p);
    }
    // qemud_channel_send(): the header and the message as two writes.
    void qemud_send(uint32_t port, std::string_view message)
    {
        const std::string f = protocol::qemud_frame(message);
        send_rw(port, f.substr(0, 4));
        send_rw(port, f.substr(4));
    }
    // Everything received on the port so far plus whatever arrives until
    // `done` holds (bounded).
    std::string read_until(uint32_t port, const std::function<bool(const std::string&)>& done)
    {
        std::string got;
        wait_for([&] {
            got += g.take_data(vs::kPipePort, port);
            return done(got);
        });
        // The application read it: give the credit back.
        consumed_[port] += static_cast<uint32_t>(got.size());
        select(port);
        g.send(g.to_host(port, vs::kPipePort, vs::kOpCreditUpdate));
        return got;
    }
    std::vector<std::string> read_frames(uint32_t port, size_t count)
    {
        std::string got = read_until(port, [&](const std::string& s) { return frames(s).size() >= count; });
        return frames(got);
    }
    void close(uint32_t port)
    {
        select(port);
        g.send(g.to_host(port, vs::kPipePort, vs::kOpShutdown, vs::kShutdownBoth));
        VsockPacket p;
        CHECK(g.take(vs::kOpRst, p));
    }
    static std::vector<std::string> frames(std::string_view s)
    {
        std::vector<std::string> out;
        while (s.size() >= 4) {
            const size_t n = std::stoul(std::string(s.substr(0, 4)), nullptr, 16);
            if (s.size() < 4 + n) break;
            out.emplace_back(s.substr(4, n));
            s.remove_prefix(4 + n);
        }
        return out;
    }

    FakeGuest guest{16 << 20};
    IrqController irqs;
    goldfish::PipeCore core;
    RecordingHost host;
    Services services;  // after the core, before the transports
    VirtioVsock vsock;
    VirtioMmioTransport transport;
    GuestVsock g;
    std::map<uint32_t, uint32_t> consumed_;
};

std::string misc_message(const char* m) { return protocol::le32_message(std::string(m, std::strlen(m) + 1)); }

}  // namespace

TEST(api37_boot_sequence_over_vsock)
{
    HostClock clock;
    EventLoop loop(clock);
    {
        Rig rig(loop);
        REQUIRE(rig.g.probe());

        // qemu-props: boot properties.
        REQUIRE(rig.open(3000, "pipe:qemud:boot-properties"));
        rig.qemud_send(3000, "list");
        const auto props = rig.read_frames(3000, 6);
        REQUIRE(props.size() == 6);
        CHECK_STR(props[0], "qemu.sf.fake_camera=back");
        CHECK_STR(props[4], "qemu.timezone=Etc/UTC");
        CHECK_STR(props[5], std::string(1, '\0'));
        rig.close(3000);

        // qemu-props: the first heartbeat on a pipe it keeps.
        REQUIRE(rig.open(3001, "pipe:QemuMiscPipe"));
        rig.send_rw(3001, misc_message("heartbeat"));
        CHECK_STR(rig.read_until(3001, [](const std::string& s) { return s.size() >= 7; }),
                  protocol::le32_message(std::string("OK\0", 3)));

        // The sensors multihal: the mask, close, then its listener.
        REQUIRE(rig.open(3002, "pipe:qemud:sensors"));
        rig.qemud_send(3002, "list-sensors");
        CHECK(rig.read_frames(3002, 1) == std::vector<std::string>{"133119"});
        rig.close(3002);
        REQUIRE(rig.open(3003, "pipe:qemud:sensors"));
        rig.qemud_send(3003, "time:3652887584");
        rig.qemud_send(3003, "set-delay:200");
        rig.qemud_send(3003, "set:acceleration:1");
        auto burst = rig.read_frames(3003, 3);
        REQUIRE(burst.size() >= 3);
        CHECK_STR(burst[0], "acceleration:0:9.81:0:0");
        CHECK(burst[1].starts_with("guest-sync:"));
        CHECK(burst[2].starts_with("sync:"));
        // Periodic reports from the scheduler thread, with host values pushed
        // from yet another thread.
        std::thread app([&] {
            const float a[3] = {0.5f, 9.5f, 1.25f};
            van_services_sensor_event(rig.services.handle(), VAN_SENSOR_ACCELERATION, a, 3);
        });
        app.join();
        const std::string later = rig.read_until(
            3003, [](const std::string& s) { return s.find("acceleration:0.5:9.5:1.25:1") != std::string::npos; });
        CHECK(later.find("acceleration:0.5:9.5:1.25:1") != std::string::npos);

        // The camera provider lists the host cameras: none.
        REQUIRE(rig.open(3004, "pipe:qemud:camera"));
        rig.send_rw(3004, std::string("list", 5));
        CHECK_STR(rig.read_until(3004, [](const std::string& s) { return s.size() >= 12; }), "00000004ok:\n");
        rig.close(3004);

        // The fingerprint HAL listens; the app touches the sensor.
        REQUIRE(rig.open(3005, "pipe:qemud:fingerprintlisten"));
        rig.qemud_send(3005, "listen");
        std::thread touch([&] { rig.services.fingerprint_touch(42); });
        touch.join();
        CHECK(rig.read_frames(3005, 1) == std::vector<std::string>{std::string("on:42\0", 6)});

        // MultiDisplayProvider: QUERY, then the stock answer.
        REQUIRE(rig.open(3006, "pipe:multidisplay"));
        rig.send_rw(3006, protocol::display_guest_message(protocol::kDisplayQuery));
        CHECK(rig.read_until(3006, [](const std::string& s) { return s.size() >= 25; }) ==
              protocol::display_add_message(0, 1080, 2340, 440, 0));

        // The clipboard monitor, both ways.
        REQUIRE(rig.open(3007, "pipe:clipboard"));
        rig.send_rw(3007, protocol::le32_message("copied in the guest"));
        CHECK(rig.host.get(&RecordingHost::clipboard) == std::vector<std::string>{"copied in the guest"});
        std::thread paste([&] { rig.services.clipboard_from_host("copied on the host"); });
        paste.join();
        CHECK(rig.read_until(3007, [](const std::string& s) { return s.size() >= 22; }) ==
              protocol::le32_message("copied on the host"));

        // Graphics pipes are not served on vsock (the guest never asks), and
        // the guest's 5001 ping fails.
        REQUIRE(!rig.open(3008, "pipe:opengles"));
        rig.g.send(rig.g.to_host(3009, vs::kPingPort, vs::kOpRequest));
        VsockPacket p;
        CHECK(rig.g.take(vs::kOpRst, p));

        // qemu-props-bootcomplete.
        REQUIRE(rig.open(3010, "pipe:QemuMiscPipe"));
        rig.send_rw(3010, misc_message("bootcomplete"));
        CHECK_EQ(rig.read_until(3010, [](const std::string& s) { return s.size() >= 7; }).size(), 7u);
        rig.close(3010);
        const GuestStatus status = rig.services.guest_status();
        CHECK_EQ(status.boots, 1u);
        CHECK_EQ(status.heartbeats, 1u);
        CHECK(status.boot_completed);
        CHECK(rig.host.get(&RecordingHost::events) ==
              (std::vector<VanGuestEvent>{VAN_GUEST_EVENT_BOOT_PROPERTIES, VAN_GUEST_EVENT_HEARTBEAT,
                                          VAN_GUEST_EVENT_CLIPBOARD_CONNECTED, VAN_GUEST_EVENT_BOOT_COMPLETED}));

        // Still open: misc 3001, sensors 3003, fingerprint 3005,
        // multidisplay 3006, clipboard 3007.
        CHECK_EQ(rig.services.live_connections(), 5u);
        for (uint32_t port : {3001u, 3003u, 3005u, 3006u, 3007u}) rig.close(port);
        CHECK(wait_for([&] { return rig.services.live_connections() == 0; }));
        CHECK_EQ(rig.g.credit_overruns, 0u);
        // The sensors were turned off again.
        const auto calls = rig.host.get(&RecordingHost::sensor_calls);
        REQUIRE(!calls.empty());
        CHECK(!std::get<1>(calls.back()));
    }
    loop.stop();
}

TEST(a_driver_reset_closes_every_service_pipe)
{
    HostClock clock;
    EventLoop loop(clock);
    {
        Rig rig(loop);
        REQUIRE(rig.g.probe());
        REQUIRE(rig.open(4000, "pipe:qemud:sensors"));
        rig.qemud_send(4000, "set-delay:10");
        rig.qemud_send(4000, "set:gyroscope:1");
        REQUIRE(rig.open(4001, "pipe:qemud:gps"));
        REQUIRE(rig.open(4002, "pipe:clipboard"));
        CHECK_EQ(rig.services.live_connections(), 3u);
        // Reports keep coming while the driver resets the device.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        rig.g.driver.w(mmio_reg::kStatus, 0);
        CHECK(wait_for([&] { return rig.services.live_connections() == 0; }));
        CHECK(rig.host.get(&RecordingHost::location_calls) == (std::vector<bool>{true, false}));
    }
    loop.stop();
}
