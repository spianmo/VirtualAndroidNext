// SPDX-License-Identifier: GPL-2.0-or-later
//
// The services through the devices' goldfish_pipe (tiers 2 and 3, where
// every pipe client opens /dev/goldfish_pipe), driven as the guest's
// goldfish_pipe.c v2 driver does: open, write the connector and the
// requests, read until AGAIN, WAKE_ON_READ, the interrupt's signalled list.
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "manual_scheduler.h"
#include "recording_host.h"
#include "van/devices/android_pipe.h"
#include "van/devices/goldfish/pipe.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/irq.h"
#include "van/services/protocol.h"
#include "van/services/services.h"

using namespace van::devices;
using namespace van::devices::goldfish;
using namespace van::services;
using van_test::FakeGuest;
using van_test::ManualScheduler;
using van_test::RecordingHost;

namespace {

constexpr unsigned kLine = IrqController::kSpiBase + 20;
constexpr uint32_t kMaxBuffers = 336;  // MAX_BUFFERS_PER_COMMAND of the driver
constexpr uint64_t kMs = 1'000'000;

// The guest side of goldfish_pipe.c (v2, PIPE_DRIVER_VERSION 4), as in the
// devices' pipe test.
struct PipeDriver {
    PipeDriver(FakeGuest& guest, GoldfishPipe& device) : g(guest), dev(device) {}
    FakeGuest& g;
    GoldfishPipe& dev;
    uint64_t buffers = 0;
    uint64_t signal = 0;
    struct Pipe {
        uint32_t id;
        uint64_t cmd;
    };
    uint32_t next_id = 0;

    void w(uint32_t off, uint32_t v) { dev.mmio_write(off, 4, v); }
    uint32_t r(uint32_t off) { return static_cast<uint32_t>(dev.mmio_read(off, 4)); }

    bool probe()
    {
        w(pipe_reg::kVersion, 4);
        if (r(pipe_reg::kVersion) != kPipeDeviceVersion) return false;
        buffers = g.alloc(4096, 4096);
        signal = buffers + 16;
        w(pipe_reg::kSignalBufferHigh, static_cast<uint32_t>(signal >> 32));
        w(pipe_reg::kSignalBuffer, static_cast<uint32_t>(signal));
        w(pipe_reg::kSignalBufferCount, 64);
        w(pipe_reg::kOpenBufferHigh, static_cast<uint32_t>(buffers >> 32));
        w(pipe_reg::kOpenBuffer, static_cast<uint32_t>(buffers));
        return true;
    }
    int32_t cmd(const Pipe& p, int32_t c)
    {
        g.put<int32_t>(p.cmd + pipe_cmdbuf::kCmd, c);
        g.put<int32_t>(p.cmd + pipe_cmdbuf::kStatus, PIPE_ERROR_INVAL);
        w(pipe_reg::kCmd, p.id);
        return g.get<int32_t>(p.cmd + pipe_cmdbuf::kStatus);
    }
    int32_t open(Pipe& out)
    {
        out.id = next_id++;
        out.cmd = g.alloc(4096, 4096);
        g.put<int32_t>(out.cmd + pipe_cmdbuf::kId, static_cast<int32_t>(out.id));
        g.put<uint64_t>(buffers, out.cmd);
        g.put<uint32_t>(buffers + 8, kMaxBuffers);
        return cmd(out, pipe_cmd::kOpen);
    }
    int32_t rw(const Pipe& p, int32_t c, uint64_t buf, uint32_t len, int32_t& consumed)
    {
        g.put<uint32_t>(p.cmd + pipe_cmdbuf::kRwCount, 1);
        g.put<uint64_t>(p.cmd + pipe_cmdbuf::kRwPtrs, buf);
        g.put<uint32_t>(p.cmd + pipe_cmdbuf::rw_sizes(kMaxBuffers), len);
        g.put<uint32_t>(p.cmd + pipe_cmdbuf::rw_read_index(kMaxBuffers), 0);
        const int32_t status = cmd(p, c);
        consumed = g.get<int32_t>(p.cmd + pipe_cmdbuf::kRwConsumed);
        return status;
    }
    int32_t write(const Pipe& p, const std::string& s)
    {
        const uint64_t buf = g.alloc(s.size() + 1);
        g.memory.write(buf, s.data(), s.size());
        int32_t consumed = 0;
        return rw(p, pipe_cmd::kWrite, buf, static_cast<uint32_t>(s.size()), consumed);
    }
    // Reads until AGAIN (or an error); the status of the last read.
    std::string read_all(const Pipe& p, int32_t& status)
    {
        std::string out;
        const uint64_t buf = g.alloc(4096);
        for (;;) {
            int32_t consumed = 0;
            status = rw(p, pipe_cmd::kRead, buf, 4096, consumed);
            if (status <= 0) return out;
            std::string chunk(static_cast<size_t>(status), '\0');
            g.memory.read(buf, chunk.data(), chunk.size());
            out += chunk;
        }
    }
    std::vector<std::pair<uint32_t, uint32_t>> interrupt()
    {
        std::vector<std::pair<uint32_t, uint32_t>> out;
        const uint32_t count = r(pipe_reg::kGetSignalled);
        for (uint32_t i = 0; i < count && i < 64; i++) {
            out.emplace_back(g.get<uint32_t>(signal + 8 * i), g.get<uint32_t>(signal + 8 * i + 4));
        }
        return out;
    }
};

struct Rig {
    Rig() : services(core, &host.host, config(), &scheduler), dev(guest.memory, IrqLine(&irqs, kLine), core), drv(guest, dev)
    {
        irqs.configure(kLine, IrqTrigger::Level);
        irqs.unmask(kLine);
        REQUIRE(services.install(kTransportGoldfishPipe));
        REQUIRE(drv.probe());
    }
    static Config config()
    {
        Config c;
        c.timezone = "Etc/UTC";
        return c;
    }
    // qemu_pipe_open_ns() on /dev/goldfish_pipe.
    bool open(PipeDriver::Pipe& p, const std::string& name)
    {
        if (drv.open(p) != 0) return false;
        const std::string s = name + std::string(1, '\0');
        return drv.write(p, s) == static_cast<int32_t>(s.size());
    }

    FakeGuest guest{8 << 20};
    IrqController irqs;
    PipeCore core;
    ManualScheduler scheduler;
    RecordingHost host;
    Services services;  // before the device: destroyed after it
    GoldfishPipe dev;
    PipeDriver drv;
};

}  // namespace

TEST(boot_properties_and_misc_pipe_on_the_goldfish_pipe)
{
    Rig rig;
    PipeDriver::Pipe bp{};
    REQUIRE(rig.open(bp, "pipe:qemud:boot-properties"));
    const std::string list = protocol::qemud_frame("list");
    CHECK_EQ(rig.drv.write(bp, list.substr(0, 4)), 4);
    CHECK_EQ(rig.drv.write(bp, list.substr(4)), 4);
    int32_t status = 0;
    const std::string got = rig.drv.read_all(bp, status);
    CHECK_EQ(status, PIPE_ERROR_AGAIN);
    CHECK(got.starts_with("0018qemu.sf.fake_camera=back"));
    CHECK(got.ends_with(std::string("0001\0", 5)));
    CHECK_EQ(rig.drv.cmd(bp, pipe_cmd::kClose), 0);

    PipeDriver::Pipe misc{};
    REQUIRE(rig.open(misc, "pipe:QemuMiscPipe"));
    CHECK_EQ(rig.drv.write(misc, protocol::le32_message(std::string("heartbeat\0", 10))), 14);
    CHECK(rig.drv.read_all(misc, status) == protocol::le32_message(std::string("OK\0", 3)));
    CHECK_EQ(rig.services.guest_status().heartbeats, 1u);

    // The API 29-30 clipboard monitor (/dev/qemu_pipe).
    PipeDriver::Pipe clip{};
    REQUIRE(rig.open(clip, "pipe:clipboard"));
    CHECK(rig.drv.write(clip, protocol::le32_message("guest text")) == 14);
    CHECK(rig.host.get(&RecordingHost::clipboard) == std::vector<std::string>{"guest text"});
    rig.services.clipboard_from_host("host text");
    CHECK(rig.drv.read_all(clip, status) == protocol::le32_message("host text"));

    // An unknown service fails the connector write.
    PipeDriver::Pipe bad{};
    REQUIRE(rig.drv.open(bad) == 0);
    CHECK(rig.drv.write(bad, std::string("pipe:nothing") + '\0') < 0);
}

TEST(sensor_reports_wake_the_reader)
{
    Rig rig;
    PipeDriver::Pipe s{};
    REQUIRE(rig.open(s, "pipe:qemud:sensors"));
    for (const char* m : {"set-delay:100", "set:light:1"}) CHECK(rig.drv.write(s, protocol::qemud_frame(m)) > 0);
    int32_t status = 0;
    CHECK(!rig.drv.read_all(s, status).empty());
    CHECK_EQ(status, PIPE_ERROR_AGAIN);
    // The HAL blocks in read(): WAKE_ON_READ, then the next report raises
    // the interrupt with this pipe signalled for READ.
    CHECK_EQ(rig.drv.cmd(s, pipe_cmd::kWakeOnRead), 0);
    CHECK(!rig.irqs.pending(kLine));
    rig.scheduler.advance(100 * kMs);
    CHECK(rig.irqs.pending(kLine));
    const auto sig = rig.drv.interrupt();
    REQUIRE(sig.size() == 1);
    CHECK_EQ(sig[0].first, s.id);
    CHECK_EQ(sig[0].second, static_cast<uint32_t>(PIPE_WAKE_READ));
    const std::string report = rig.drv.read_all(s, status);
    CHECK(report.find("light:0:0") != std::string::npos);
    // A device reset (reboot) closes the service pipe.
    CHECK_EQ(rig.services.live_connections(), 1u);
    rig.dev.reset();
    CHECK_EQ(rig.services.live_connections(), 0u);
    CHECK_EQ(rig.scheduler.pending(), 0u);
}
