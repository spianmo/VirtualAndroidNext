// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host threads keep calling device APIs while transports and the board are
// destroyed, as network, UI and pipe-service threads may. Most useful under
// ThreadSanitizer and host-asan.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/android_pipe.h"
#include "van/devices/clock.h"
#include "van/devices/event_loop.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/irq.h"
#include "van/devices/ranchu_board.h"
#include "van/devices/virtio/console.h"
#include "van/devices/virtio/input.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/net.h"
#include "van/devices/virtio/vsock.h"
#include "virtio_driver.h"
#include "vsock_guest.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
namespace vs = van::devices::virtio::vsock;

namespace {

constexpr int kRounds = 100;

using Clock = std::chrono::steady_clock;

// Waits (5 s at most) until `counter` passes `target`.
void wait_past(const std::atomic<uint64_t>& counter, uint64_t target)
{
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (counter.load() < target && Clock::now() < deadline) std::this_thread::yield();
}

// `call` runs on a host thread before, while and after a transport of
// `device` (with a live driver) is destroyed; the device outlives it, as in
// ~RanchuBoard. Returns false if the driver could not probe.
bool race_transport_teardown(VirtioDevice& device, uint64_t features, const std::vector<uint16_t>& queues,
                             const std::function<void()>& call)
{
    for (int round = 0; round < kRounds; round++) {
        FakeGuest guest(1 << 20);
        IrqController irqs;
        auto transport = std::make_unique<VirtioMmioTransport>(guest.memory, IrqLine(&irqs, 40), &device);
        van_test::VirtioDriver driver(*transport, guest);
        if (!driver.probe(features, queues)) return false;
        std::atomic<bool> stop{false};
        std::atomic<uint64_t> calls{0};
        std::thread host([&] {
            while (!stop.load()) {
                call();
                calls++;
            }
        });
        wait_past(calls, 8);
        transport.reset();  // detaching waits for the calls inside the transport
        wait_past(calls, calls.load() + 8);  // and later calls fail harmlessly
        stop = true;
        host.join();
    }
    return true;
}

uint64_t fbit(unsigned bit) { return feature_bit(bit); }

}  // namespace

TEST(host_calls_race_transport_destruction)
{
    {
        LoopbackNetBackend backend;
        backend.echo = false;
        VirtioNet net(&backend);
        const std::vector<uint8_t> frame(60, 0xab);
        CHECK(race_transport_teardown(net, fbit(net::kFeatureMac) | fbit(net::kFeatureStatus), {64, 64}, [&] {
            backend.inject(frame);
            (void)net.stats();
            (void)net.link_up();
        }));
    }
    {
        VirtioTouchscreen ts;
        CHECK(race_transport_teardown(ts, 0, {64, 64}, [&] {
            ts.touch(TouchPoint{0, true, 100, 200, 0});
            ts.touch(TouchPoint{0, false, 0, 0, 0});
            (void)ts.queued_events();
        }));
    }
    {
        VirtioConsole::Options o;
        o.max_ports = 2;
        o.ports = {ConsolePortConfig{0, "", true, true, 0, 0}, ConsolePortConfig{1, "bluetooth", false, true, 0, 0}};
        VirtioConsole console(o);
        ConsolePort* bt = console.port(1);
        CHECK(race_transport_teardown(console, fbit(console::kFeatureMultiport), {32, 32, 32, 32, 32, 32}, [&] {
            bt->write("x");
            (void)bt->host_open();
            (void)console.driver_ready();
        }));
    }
    {
        VirtioVsock vsock;
        CHECK(race_transport_teardown(vsock, 0, {64, 64, 8}, [&] {
            (void)vsock.stats();
            (void)vsock.connection_count();
            vsock.transport_reset();
        }));
    }
}

namespace {

// A pipe service that host threads wake until its close(), as AndroidPipe
// services do (the hwpipe is valid from init() to close(), under the pipe
// lock).
struct Waker {
    void* hw = nullptr;  // under the pipe lock
    int opened = 0;
    int closed = 0;

    static void* init(void* hwpipe, void* opaque, const char*)
    {
        auto* w = static_cast<Waker*>(opaque);
        w->hw = hwpipe;
        w->opened++;
        return w;
    }
    static void close(void* pipe)
    {
        auto* w = static_cast<Waker*>(pipe);
        w->hw = nullptr;
        w->closed++;
    }
    static int send(void*, const AndroidPipeBuffer* bufs, int count)
    {
        int total = 0;
        for (int i = 0; i < count; i++) total += static_cast<int>(bufs[i].size);
        return total;
    }
    static int recv(void*, AndroidPipeBuffer*, int) { return PIPE_ERROR_AGAIN; }
    static unsigned poll(void*) { return PIPE_POLL_OUT; }
    static void wake_on(void*, int) {}

    static constexpr AndroidPipeFuncs kFuncs = {init, close, send, recv, poll, wake_on, nullptr, nullptr};
};

}  // namespace

TEST(frames_and_pipe_wakes_while_the_board_is_destroyed)
{
    HostClock clock;
    EventLoop loop(clock);
    goldfish::PipeCore core;
    Waker waker;
    core.add_type("waker", &waker, &Waker::kFuncs);
    LoopbackNetBackend backend;  // delivers until the device detaches it
    backend.echo = false;
    const std::vector<uint8_t> frame(60, 0xcd);
    for (int round = 0; round < kRounds / 2; round++) {
        FakeGuest guest(4 << 20);
        IrqController irqs;
        ranchu::BoardOptions o = ranchu::BoardOptions::for_api_level(37);
        o.clock = &clock;
        o.rtc_utc_seconds_at_zero = 0;
        o.executor = &loop;
        o.pipe_core = &core;
        o.net_backend = &backend;
        std::string error;
        std::unique_ptr<ranchu::RanchuBoard> board = ranchu::RanchuBoard::create(guest.memory, irqs, o, &error);
        REQUIRE(board != nullptr);
        // A live net driver, and a guest pipe client of the waker service.
        van_test::VirtioDriver nd(*board->virtio_slot(ranchu::kSlotNet), guest);
        REQUIRE(nd.probe(fbit(net::kFeatureMac) | fbit(net::kFeatureStatus), {64, 64}));
        van_test::GuestVsock gv(*board->virtio_slot(ranchu::kVirtioStockSlots), guest);
        REQUIRE(gv.probe(16));
        gv.send(gv.to_host(4000, vs::kPipePort, vs::kOpRequest));
        van_test::VsockPacket p;
        REQUIRE(gv.take(vs::kOpResponse, p));
        gv.send_rw(4000, vs::kPipePort, std::string("pipe:waker\0", 11));
        {
            goldfish::PipeLockGuard guard(core);
            REQUIRE(waker.hw != nullptr);
        }
        std::atomic<bool> stop{false};
        std::atomic<uint64_t> frames{0}, wakes{0};
        std::thread network([&] {
            while (!stop.load()) {
                backend.inject(frame);
                frames++;
            }
        });
        std::thread service([&] {
            while (!stop.load()) {
                {
                    goldfish::PipeLockGuard guard(core);
                    if (waker.hw) android_pipe_host_signal_wake(waker.hw, PIPE_WAKE_READ);
                }
                wakes++;
            }
        });
        wait_past(frames, 8);
        wait_past(wakes, 8);
        board.reset();  // transports first, then the devices
        wait_past(frames, frames.load() + 8);
        stop = true;
        network.join();
        service.join();
        goldfish::PipeLockGuard guard(core);
        CHECK(waker.hw == nullptr);
        CHECK_EQ(waker.closed, round + 1);
    }
    CHECK_EQ(waker.opened, kRounds / 2);
    loop.stop();
}
