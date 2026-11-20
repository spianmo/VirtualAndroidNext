// SPDX-License-Identifier: GPL-2.0-or-later
//
// AndroidPipe services over vsock port 5000, as libqemupipe uses them: the
// guest connects to CID 2:5000, writes "pipe:<service>[:<args>]\0" and then
// talks to the service.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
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
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/vsock.h"
#include "van/devices/virtio/vsock_pipe.h"
#include "vsock_guest.h"

using namespace van::devices;
using namespace van::devices::virtio;
using van_test::FakeGuest;
using van_test::GuestVsock;
using van_test::VsockPacket;
namespace vs = van::devices::virtio::vsock;

namespace {

// A fake "qemud" pipe service: only "qemud:boot-properties" is accepted;
// "list" gets the property frames, then the host closes the pipe (as the
// real service ends the list with an empty frame and qemu-props closes).
// A "qemud:slow" instance refuses data (AGAIN) until released, and a
// "qemud:stream" instance produces data from a host thread.
struct FakeQemud {
    struct Pipe {
        FakeQemud* svc;
        void* hwpipe;
        std::string args;
        std::string in;
        std::string out;
        bool blocked = false;
        int wake = 0;
    };

    std::mutex mu;  // guards `live` against the producer thread
    std::vector<Pipe*> live;
    std::atomic<int> opened{0};
    std::atomic<int> closed{0};

    static void* init(void* hwpipe, void* opaque, const char* args)
    {
        auto* svc = static_cast<FakeQemud*>(opaque);
        const std::string a = args ? args : "";
        if (a != "boot-properties" && a != "slow" && a != "stream") return nullptr;
        auto* p = new Pipe{svc, hwpipe, a, {}, {}, a == "slow", 0};
        std::lock_guard lock(svc->mu);
        svc->live.push_back(p);
        svc->opened++;
        return p;
    }
    static void close(void* pipe)
    {
        auto* p = static_cast<Pipe*>(pipe);
        {
            std::lock_guard lock(p->svc->mu);
            std::erase(p->svc->live, p);
        }
        p->svc->closed++;
        delete p;
    }
    static int send(void* pipe, const AndroidPipeBuffer* bufs, int count)
    {
        auto* p = static_cast<Pipe*>(pipe);
        if (p->blocked) return PIPE_ERROR_AGAIN;
        int total = 0;
        for (int i = 0; i < count; i++) {
            p->in.append(reinterpret_cast<const char*>(bufs[i].data), bufs[i].size);
            total += static_cast<int>(bufs[i].size);
        }
        if (p->args == "boot-properties" && p->in.find("list") != std::string::npos) {
            for (const char* prop : {"qemu.hw.mainkeys=0", "qemu.sf.fake_camera=back", "dalvik.vm.heapsize=512m"}) {
                char frame[24];
                std::snprintf(frame, sizeof(frame), "%04zx", std::strlen(prop));
                p->out += frame;
                p->out += prop;
            }
            p->out += "0000";
            android_pipe_host_close(p->hwpipe);  // the service is done
        }
        if (!p->out.empty()) wake(p);
        return total;
    }
    static int recv(void* pipe, AndroidPipeBuffer* bufs, int count)
    {
        auto* p = static_cast<Pipe*>(pipe);
        std::lock_guard lock(p->svc->mu);
        int total = 0;
        for (int i = 0; i < count && !p->out.empty(); i++) {
            const size_t n = std::min(bufs[i].size, p->out.size());
            std::memcpy(bufs[i].data, p->out.data(), n);
            p->out.erase(0, n);
            total += static_cast<int>(n);
        }
        return total ? total : PIPE_ERROR_AGAIN;
    }
    static unsigned poll(void* pipe)
    {
        auto* p = static_cast<Pipe*>(pipe);
        return PIPE_POLL_OUT | (p->out.empty() ? 0u : unsigned{PIPE_POLL_IN});
    }
    static void wake_on(void* pipe, int flags)
    {
        auto* p = static_cast<Pipe*>(pipe);
        p->wake |= flags;
        if ((flags & PIPE_WAKE_READ) && !p->out.empty()) wake(p);
    }
    static void wake(Pipe* p)
    {
        if (p->wake & PIPE_WAKE_READ) {
            p->wake &= ~PIPE_WAKE_READ;
            android_pipe_host_signal_wake(p->hwpipe, PIPE_WAKE_READ);
        }
    }

    static constexpr AndroidPipeFuncs kFuncs = {init, close, send, recv, poll, wake_on, nullptr, nullptr};
};

struct Rig {
    FakeGuest guest{16 << 20};
    IrqController irqs;
    goldfish::PipeCore core;
    FakeQemud qemud;
    VirtioVsock vsock;
    VirtioMmioTransport transport;
    GuestVsock g;
    explicit Rig(Executor* executor = nullptr)
        : vsock(options(executor)), transport(guest.memory, IrqLine(&irqs, 96), &vsock), g(transport, guest)
    {
        core.add_type("qemud", &qemud, &FakeQemud::kFuncs);
        vsock.listen(vs::kPipePort, vsock_pipe_acceptor(core));
    }
    static VirtioVsock::Options options(Executor* executor)
    {
        VirtioVsock::Options o;
        o.executor = executor;
        return o;
    }
    // libqemupipe's qemu_pipe_open_ns(): connect, then the connector string.
    bool open(uint32_t guest_port, const std::string& name, const std::string& extra = {})
    {
        g.send(g.to_host(guest_port, vs::kPipePort, vs::kOpRequest));
        VsockPacket p;
        if (!g.take(vs::kOpResponse, p)) return false;
        std::string s = name;
        s.push_back('\0');
        s += extra;
        g.send_rw(guest_port, vs::kPipePort, s);
        return true;
    }
};

bool wait_for(const std::function<bool()>& done, int seconds = 5)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

}  // namespace

TEST(pingpong_over_port_5000)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    REQUIRE(rig.open(3000, "pipe:pingpong", "hello"));  // data in the connector's write
    CHECK_STR(rig.g.take_data(vs::kPipePort, 3000), "hello");
    rig.g.send_rw(3000, vs::kPipePort, "again");
    CHECK_STR(rig.g.take_data(vs::kPipePort, 3000), "again");
    // The connector string split over two writes, without the "pipe:" prefix.
    rig.g.send(rig.g.to_host(3001, vs::kPipePort, vs::kOpRequest));
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpResponse, p));
    rig.g.send_rw(3001, vs::kPipePort, "ping");
    rig.g.send_rw(3001, vs::kPipePort, std::string("pong\0abc", 8));
    CHECK_STR(rig.g.take_data(vs::kPipePort, 3001), "abc");
    CHECK_EQ(rig.vsock.connection_count(), 2u);
    // Port 5001 is still refused.
    rig.g.send(rig.g.to_host(3002, vs::kPingPort, vs::kOpRequest));
    CHECK(rig.g.take(vs::kOpRst, p) && p.h.dst_port == 3002);
}

TEST(unknown_or_refused_services_reset_the_socket)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    REQUIRE(rig.open(3010, "pipe:nosuchservice"));
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpRst, p));
    CHECK_EQ(p.h.dst_port, 3010u);
    REQUIRE(rig.open(3011, "pipe:qemud:gps"));  // init() returns NULL
    REQUIRE(rig.g.take(vs::kOpRst, p));
    CHECK_EQ(p.h.dst_port, 3011u);
    CHECK_EQ(rig.qemud.opened.load(), 0);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
}

TEST(boot_properties_then_host_close)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    REQUIRE(rig.open(3020, "pipe:qemud:boot-properties"));
    CHECK_EQ(rig.qemud.opened.load(), 1);
    rig.g.send_rw(3020, vs::kPipePort, "list");
    std::string got = rig.g.take_data(vs::kPipePort, 3020);
    CHECK_STR(got, "0012qemu.hw.mainkeys=00018qemu.sf.fake_camera=back0017dalvik.vm.heapsize=512m0000");
    // android_pipe_host_close(): drained, then end of stream.
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpShutdown, p));
    CHECK_EQ(p.h.flags, vs::kShutdownBoth);
    CHECK_EQ(rig.qemud.closed.load(), 1);
    CHECK_EQ(rig.vsock.connection_count(), 0u);
}

TEST(guest_close_closes_the_service)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    REQUIRE(rig.open(3030, "pipe:qemud:boot-properties"));
    CHECK_EQ(rig.qemud.opened.load(), 1);
    rig.g.send(rig.g.to_host(3030, vs::kPipePort, vs::kOpShutdown, vs::kShutdownBoth));
    VsockPacket p;
    REQUIRE(rig.g.take(vs::kOpRst, p));
    CHECK_EQ(rig.qemud.closed.load(), 1);
    // A driver reset closes the rest.
    REQUIRE(rig.open(3031, "pipe:qemud:boot-properties"));
    rig.g.driver.w(mmio_reg::kStatus, 0);
    CHECK_EQ(rig.qemud.closed.load(), 2);
}

TEST(service_backpressure_holds_the_guest_credit)
{
    HostClock clock;
    EventLoop loop(clock);
    {
        Rig rig(&loop);
        REQUIRE(rig.g.probe());
        REQUIRE(rig.open(3040, "pipe:qemud:slow"));
        rig.g.send_rw(3040, vs::kPipePort, "abcdef");
        FakeQemud::Pipe* pipe = nullptr;
        {
            std::lock_guard lock(rig.qemud.mu);
            REQUIRE(rig.qemud.live.size() == 1);
            pipe = rig.qemud.live[0];
        }
        {
            goldfish::PipeLockGuard guard(rig.core);
            CHECK(pipe->in.empty());
            CHECK_EQ(pipe->wake & PIPE_WAKE_WRITE, PIPE_WAKE_WRITE);
        }
        // The guest's 6 bytes are not consumed: no credit update.
        VsockPacket p;
        CHECK(!rig.g.take(vs::kOpCreditUpdate, p));
        // The service becomes ready on its own thread and says so.
        std::thread svc([&] {
            goldfish::PipeLockGuard guard(rig.core);
            pipe->blocked = false;
            pipe->wake &= ~PIPE_WAKE_WRITE;
            android_pipe_host_signal_wake(pipe->hwpipe, PIPE_WAKE_WRITE);
        });
        svc.join();
        CHECK(wait_for([&] {
            goldfish::PipeLockGuard guard(rig.core);
            return pipe->in == "abcdef";
        }));
    }
    loop.stop();
}

TEST(threaded_producer_with_credit_flow)
{
    HostClock clock;
    EventLoop loop(clock);
    {
        Rig rig(&loop);
        REQUIRE(rig.g.probe(32));
        rig.g.buf_alloc = 16 * 1024;  // a small guest window: credit cycles
        REQUIRE(rig.open(3050, "pipe:qemud:stream"));
        FakeQemud::Pipe* pipe = nullptr;
        {
            std::lock_guard lock(rig.qemud.mu);
            REQUIRE(rig.qemud.live.size() == 1);
            pipe = rig.qemud.live[0];
        }
        std::string expected;
        for (int i = 0; i < 400; i++) expected += "chunk-" + std::to_string(i) + std::string(990, 'x');
        std::atomic<bool> stop{false};
        std::thread producer([&] {
            size_t off = 0;
            while (off < expected.size() && !stop) {
                const size_t n = std::min<size_t>(1000, expected.size() - off);
                {
                    goldfish::PipeLockGuard guard(rig.core);
                    {
                        std::lock_guard lock(rig.qemud.mu);
                        pipe->out.append(expected, off, n);
                    }
                    FakeQemud::wake(pipe);
                }
                off += n;
                std::this_thread::yield();
            }
        });
        std::string got;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (got.size() < expected.size() && std::chrono::steady_clock::now() < deadline) {
            const std::string chunk = rig.g.take_data(vs::kPipePort, 3050);
            if (chunk.empty()) {
                std::this_thread::sleep_for(std::chrono::microseconds(200));
                continue;
            }
            got += chunk;
            // The guest app read it: tell the host (Linux sends this from
            // virtio_transport_stream_do_dequeue()).
            rig.g.fwd_cnt += static_cast<uint32_t>(chunk.size());
            rig.g.send(rig.g.to_host(3050, vs::kPipePort, vs::kOpCreditUpdate));
        }
        stop = true;
        producer.join();
        CHECK_EQ(got.size(), expected.size());
        CHECK(got == expected);
        // The host used the guest's 16 KiB window and never went beyond it.
        CHECK_EQ(rig.g.credit_overruns, 0u);
        const uint64_t peak = rig.g.peak_in_flight(vs::kPipePort, 3050);
        CHECK(peak > 0 && peak <= 16 * 1024);
    }
    loop.stop();
}

namespace {

// A service that takes at most `per_call` bytes per sendBuffers() (the ABI
// allows any positive count) and answers AGAIN once `budget` bytes are in.
struct Trickle {
    size_t per_call = 3;
    size_t budget = SIZE_MAX;
    std::string in;
    int calls = 0;
    int wake = 0;
    void* hwpipe = nullptr;

    static void* init(void* hw, void* opaque, const char*)
    {
        auto* t = static_cast<Trickle*>(opaque);
        t->hwpipe = hw;
        return t;
    }
    static void close(void* pipe) { static_cast<Trickle*>(pipe)->hwpipe = nullptr; }
    static int send(void* pipe, const AndroidPipeBuffer* bufs, int count)
    {
        auto* t = static_cast<Trickle*>(pipe);
        t->calls++;
        if (count < 1 || t->in.size() >= t->budget) return PIPE_ERROR_AGAIN;
        const size_t n = std::min({t->per_call, t->budget - t->in.size(), bufs[0].size});
        t->in.append(reinterpret_cast<const char*>(bufs[0].data), n);
        return static_cast<int>(n);
    }
    static int recv(void*, AndroidPipeBuffer*, int) { return PIPE_ERROR_AGAIN; }
    static unsigned poll(void*) { return PIPE_POLL_OUT; }
    static void wake_on(void* pipe, int flags) { static_cast<Trickle*>(pipe)->wake |= flags; }

    static constexpr AndroidPipeFuncs kFuncs = {init, close, send, recv, poll, wake_on, nullptr, nullptr};
};

}  // namespace

TEST(short_counts_are_offered_again)
{
    Trickle tr;  // outlives the rig, which closes the service
    Rig rig;
    rig.core.add_type("trickle", &tr, &Trickle::kFuncs);
    REQUIRE(rig.g.probe());
    // The connector and data in one write, then more: 3 bytes per call.
    REQUIRE(rig.open(3060, "pipe:trickle", "abcdefgh"));
    CHECK_STR(tr.in, "abcdefgh");
    rig.g.send_rw(3060, vs::kPipePort, "XYZ");
    CHECK_STR(tr.in, "abcdefghXYZ");
    CHECK_EQ(tr.calls, 3 + 1);
    CHECK_EQ(tr.wake & PIPE_WAKE_WRITE, 0);  // everything was taken
    // A short count, then AGAIN: the rest waits for PIPE_WAKE_WRITE.
    tr.budget = tr.in.size() + 2;
    rig.g.send_rw(3060, vs::kPipePort, "12345");
    CHECK_STR(tr.in, "abcdefghXYZ12");
    CHECK_EQ(tr.wake & PIPE_WAKE_WRITE, PIPE_WAKE_WRITE);
    {
        goldfish::PipeLockGuard guard(rig.core);
        tr.budget = SIZE_MAX;
        tr.wake = 0;
        android_pipe_host_signal_wake(tr.hwpipe, PIPE_WAKE_WRITE);
    }
    // Without an executor the wake runs at the device's next activity.
    rig.g.send(rig.g.to_host(3060, vs::kPipePort, vs::kOpCreditUpdate));
    CHECK_STR(tr.in, "abcdefghXYZ12345");
    rig.g.send_rw(3060, vs::kPipePort, "!");
    CHECK_STR(tr.in, "abcdefghXYZ12345!");
}

TEST(connector_and_data_with_a_busy_service)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    // The service exists but takes nothing yet: the bytes after the
    // connector stay in the stream and the bridge asks for a WRITE wake.
    REQUIRE(rig.open(3070, "pipe:qemud:slow", "hello"));
    FakeQemud::Pipe* pipe = nullptr;
    {
        std::lock_guard lock(rig.qemud.mu);
        REQUIRE(rig.qemud.live.size() == 1);
        pipe = rig.qemud.live[0];
    }
    {
        goldfish::PipeLockGuard guard(rig.core);
        CHECK(pipe->in.empty());
        CHECK_EQ(pipe->wake & PIPE_WAKE_WRITE, PIPE_WAKE_WRITE);
        pipe->blocked = false;
        pipe->wake &= ~PIPE_WAKE_WRITE;
        android_pipe_host_signal_wake(pipe->hwpipe, PIPE_WAKE_WRITE);
    }
    rig.g.send_rw(3070, vs::kPipePort, "more");  // device activity runs the wake
    goldfish::PipeLockGuard guard(rig.core);
    CHECK_STR(pipe->in, "hellomore");
}
