// SPDX-License-Identifier: GPL-2.0-or-later
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/android_pipe.h"
#include "van/devices/goldfish/pipe.h"
#include "van/devices/goldfish/pipe_core.h"
#include "van/devices/irq.h"

using namespace van::devices;
using namespace van::devices::goldfish;
using van_test::FakeGuest;

namespace {

constexpr unsigned kLine = IrqController::kSpiBase + 20;
constexpr uint32_t kMaxBuffers = 336;  // MAX_BUFFERS_PER_COMMAND of the driver

// The guest side of goldfish_pipe.c (v2, PIPE_DRIVER_VERSION 4).
struct PipeDriver {
    PipeDriver(FakeGuest& guest, GoldfishPipe& device) : g(guest), dev(device) {}
    FakeGuest& g;
    GoldfishPipe& dev;
    uint64_t buffers = 0;  // struct goldfish_pipe_dev_buffers
    uint64_t signal = 0;
    struct Pipe {
        uint32_t id;
        uint64_t cmd;
    };
    std::vector<Pipe> pipes;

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

    // goldfish_pipe_open().
    int32_t open(Pipe& out)
    {
        out.id = static_cast<uint32_t>(pipes.size());
        out.cmd = g.alloc(4096, 4096);
        g.put<int32_t>(out.cmd + pipe_cmdbuf::kId, static_cast<int32_t>(out.id));
        g.put<uint64_t>(buffers, out.cmd);
        g.put<uint32_t>(buffers + 8, kMaxBuffers);
        const int32_t status = cmd(out, pipe_cmd::kOpen);
        if (status == 0) pipes.push_back(out);
        return status;
    }

    // One transfer_max_buffers() round: returns status, sets consumed.
    int32_t rw(const Pipe& p, int32_t c, const std::vector<std::pair<uint64_t, uint32_t>>& bufs,
               int32_t& consumed, uint32_t read_index = 0)
    {
        g.put<uint32_t>(p.cmd + pipe_cmdbuf::kRwCount, static_cast<uint32_t>(bufs.size()));
        for (size_t i = 0; i < bufs.size(); i++) {
            g.put<uint64_t>(p.cmd + pipe_cmdbuf::kRwPtrs + 8 * i, bufs[i].first);
            g.put<uint32_t>(p.cmd + pipe_cmdbuf::rw_sizes(kMaxBuffers) + 4 * i, bufs[i].second);
        }
        g.put<uint32_t>(p.cmd + pipe_cmdbuf::rw_read_index(kMaxBuffers), read_index);
        const int32_t status = cmd(p, c);
        consumed = g.get<int32_t>(p.cmd + pipe_cmdbuf::kRwConsumed);
        return status;
    }

    int32_t write_str(const Pipe& p, const std::string& s, int32_t& consumed)
    {
        const uint64_t buf = g.alloc(s.size() + 1);
        g.memory.write(buf, s.data(), s.size());
        return rw(p, pipe_cmd::kWrite, {{buf, static_cast<uint32_t>(s.size())}}, consumed);
    }

    std::string read_str(const Pipe& p, uint32_t max, int32_t& status)
    {
        const uint64_t buf = g.alloc(max);
        int32_t consumed = 0;
        status = rw(p, pipe_cmd::kRead, {{buf, max}}, consumed);
        std::string out(static_cast<size_t>(std::max(consumed, 0)), '\0');
        g.memory.read(buf, out.data(), out.size());
        return out;
    }

    // goldfish_pipe_interrupt(): {id, flags} pairs.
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

// A test service that remembers its hwpipe so the "host" can act on it.
struct HostDrivenService {
    static inline void* last_hwpipe = nullptr;
    static inline int closes = 0;
    static inline std::string args;
    static void* init(void* hwpipe, void*, const char* a)
    {
        last_hwpipe = hwpipe;
        args = a ? a : "<null>";
        return hwpipe;
    }
    static void close(void*) { closes++; }
    static int send(void*, const AndroidPipeBuffer* b, int n)
    {
        int t = 0;
        for (int i = 0; i < n; i++) t += static_cast<int>(b[i].size);
        return t;
    }
    static int recv(void*, AndroidPipeBuffer*, int) { return PIPE_ERROR_AGAIN; }
    static unsigned poll(void*) { return PIPE_POLL_OUT; }
    static void wake_on(void*, int) {}
};

// Positional, exactly as the old C services and aemu fill AndroidPipeFuncs.
const AndroidPipeFuncs kHostDriven = {
    HostDrivenService::init, HostDrivenService::close, HostDrivenService::send, HostDrivenService::recv,
    HostDrivenService::poll, HostDrivenService::wake_on, nullptr,           nullptr,
};

// A test service that records the buffers each send and recv got (recv
// fills them with 0x5a).
struct CountingService {
    static inline std::vector<std::vector<size_t>> sends, recvs;
    static void* init(void* hwpipe, void*, const char*) { return hwpipe; }
    static void close(void*) {}
    static int send(void*, const AndroidPipeBuffer* b, int n)
    {
        std::vector<size_t> sizes;
        int t = 0;
        for (int i = 0; i < n; i++) {
            sizes.push_back(b[i].size);
            t += static_cast<int>(b[i].size);
        }
        sends.push_back(sizes);
        return t;
    }
    static int recv(void*, AndroidPipeBuffer* b, int n)
    {
        std::vector<size_t> sizes;
        int t = 0;
        for (int i = 0; i < n; i++) {
            sizes.push_back(b[i].size);
            std::memset(b[i].data, 0x5a, b[i].size);
            t += static_cast<int>(b[i].size);
        }
        recvs.push_back(sizes);
        return t;
    }
    static unsigned poll(void*) { return PIPE_POLL_IN | PIPE_POLL_OUT; }
    static void wake_on(void*, int) {}
};
const AndroidPipeFuncs kCounting = {
    CountingService::init, CountingService::close, CountingService::send, CountingService::recv,
    CountingService::poll, CountingService::wake_on, nullptr, nullptr,
};
struct Rig {
    FakeGuest g{8 << 20};
    IrqController irqs;
    PipeCore core;
    GoldfishPipe dev{g.memory, IrqLine(&irqs, kLine), core};
    PipeDriver guest{g, dev};
    Rig()
    {
        irqs.configure(kLine, IrqTrigger::Level);
        irqs.unmask(kLine);
        core.add_type("hostdriven", nullptr, &kHostDriven);
        core.add_type("counting", nullptr, &kCounting);
    }
};

}  // namespace

TEST(probe_returns_version_2)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    CHECK_EQ(rig.dev.driver_version(), 4u);
    CHECK_EQ(rig.dev.open_pipes(), 0u);
}

TEST(pingpong_connect_and_echo)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    PipeDriver::Pipe p{};
    REQUIRE(rig.guest.open(p) == 0);
    CHECK_EQ(rig.dev.open_pipes(), 1u);
    int32_t consumed = 0;
    // The connector name and the first payload in one write.
    std::string hello = std::string("pipe:pingpong") + '\0' + "hello";
    CHECK_EQ(rig.guest.write_str(p, hello, consumed), static_cast<int32_t>(hello.size()));
    CHECK_EQ(consumed, static_cast<int32_t>(hello.size()));
    int32_t status = 0;
    CHECK_STR(rig.guest.read_str(p, 64, status), "hello");
    CHECK_EQ(status, 5);
    // Empty: AGAIN, then WAKE_ON_READ, then a write wakes the reader.
    rig.guest.read_str(p, 64, status);
    CHECK_EQ(status, PIPE_ERROR_AGAIN);
    CHECK_EQ(rig.guest.cmd(p, pipe_cmd::kWakeOnRead), 0);
    CHECK(!rig.irqs.pending(kLine));
    CHECK_EQ(rig.guest.write_str(p, "x", consumed), 1);
    CHECK(rig.irqs.pending(kLine));
    auto sig = rig.guest.interrupt();
    REQUIRE(sig.size() == 1);
    CHECK_EQ(sig[0].first, p.id);
    CHECK_EQ(sig[0].second, static_cast<uint32_t>(PIPE_WAKE_READ));
    CHECK(!rig.irqs.pending(kLine));
    CHECK_EQ(rig.guest.cmd(p, pipe_cmd::kPoll), PIPE_POLL_IN | PIPE_POLL_OUT);
    CHECK_EQ(rig.guest.cmd(p, pipe_cmd::kClose), 0);
    CHECK_EQ(rig.dev.open_pipes(), 0u);
}

TEST(scatter_gather_and_call)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    PipeDriver::Pipe p{};
    REQUIRE(rig.guest.open(p) == 0);
    int32_t consumed = 0;
    const std::string name = std::string("pingpong") + '\0';  // "pipe:" is optional
    CHECK_EQ(rig.guest.write_str(p, name, consumed), static_cast<int32_t>(name.size()));
    const uint64_t a = rig.g.alloc(3), b = rig.g.alloc(4);
    rig.g.memory.write(a, "abc", 3);
    rig.g.memory.write(b, "defg", 4);
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kWrite, {{a, 3}, {b, 4}}, consumed), 7);
    // CALL: write buffers [0, read_index), then read into the rest.
    const uint64_t out1 = rig.g.alloc(5), out2 = rig.g.alloc(16);
    const uint64_t in = rig.g.alloc(2);
    rig.g.memory.write(in, "hi", 2);
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kCall, {{in, 2}, {out1, 5}, {out2, 16}}, consumed, 1), 0);
    CHECK_EQ(consumed, 2 + 9);
    char got[10] = {};
    rig.g.memory.read(out1, got, 5);
    rig.g.memory.read(out2, got + 5, 4);
    CHECK(std::memcmp(got, "abcdefghi", 9) == 0);
}

// A transfer's buffers whose host memory is contiguous reach the service as
// one buffer (the driver passes up to 336 pages); a CALL's two parts stay
// apart, and a bad buffer in either part fails the command before the
// service sees any of it.
TEST(contiguous_buffers_reach_the_service_as_one)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    PipeDriver::Pipe p{};
    REQUIRE(rig.guest.open(p) == 0);
    int32_t consumed = 0;
    CHECK(rig.guest.write_str(p, std::string("pipe:counting") + '\0', consumed) > 0);
    CountingService::sends.clear();
    CountingService::recvs.clear();

    const uint64_t pages = rig.g.alloc(size_t{kMaxBuffers} * 4096, 4096);
    std::vector<std::pair<uint64_t, uint32_t>> all;
    for (uint32_t i = 0; i < kMaxBuffers; i++) all.emplace_back(pages + 4096 * i, 4096);
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kWrite, all, consumed), static_cast<int32_t>(kMaxBuffers * 4096));
    REQUIRE(CountingService::sends.size() == 1);
    CHECK(CountingService::sends[0] == std::vector<size_t>{size_t{kMaxBuffers} * 4096});

    // reads: two contiguous buffers and one after a gap
    const std::vector<std::pair<uint64_t, uint32_t>> gap = {{pages, 4096}, {pages + 4096, 100}, {pages + 8192, 4096}};
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kRead, gap, consumed), 4096 + 100 + 4096);
    REQUIRE(CountingService::recvs.size() == 1);
    CHECK((CountingService::recvs[0] == std::vector<size_t>{4196, 4096}));
    CHECK_EQ(rig.g.get<uint8_t>(pages + 8192 + 4095), 0x5au);

    // a call whose send part ends where its receive part starts
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kCall, {{pages, 4096}, {pages + 4096, 4096}, {pages + 8192, 4096}}, consumed, 1),
             0);
    CHECK_EQ(consumed, 3 * 4096);
    REQUIRE(CountingService::sends.size() == 2 && CountingService::recvs.size() == 2);
    CHECK(CountingService::sends[1] == std::vector<size_t>{4096});
    CHECK(CountingService::recvs[1] == std::vector<size_t>{8192});

    // guest-contiguous pages in two host buffers stay two buffers
    rig.g.add_ram(FakeGuest::kRamBase + (8 << 20), 1 << 20);
    const uint64_t last = FakeGuest::kRamBase + (8 << 20) - 4096;
    const bool host_contiguous = rig.g.host(last) + 4096 == rig.g.host(last + 4096);
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kWrite, {{last, 4096}, {last + 4096, 4096}}, consumed), 8192);
    REQUIRE(CountingService::sends.size() == 3);
    CHECK(CountingService::sends[2].size() == (host_contiguous ? 1u : 2u));

    // a bad buffer in the receive part: nothing sent, nothing received
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kCall, {{pages, 4096}, {0x1000, 16}}, consumed, 1), PIPE_ERROR_INVAL);
    CHECK_EQ(consumed, 0);
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kRead, {{pages, 4096}, {pages + 4096, 0}}, consumed), PIPE_ERROR_INVAL);
    CHECK(CountingService::sends.size() == 3 && CountingService::recvs.size() == 2);
    CHECK_EQ(rig.guest.cmd(p, pipe_cmd::kClose), 0);
}

TEST(zero_service_and_unknown_services)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    PipeDriver::Pipe z{};
    REQUIRE(rig.guest.open(z) == 0);
    int32_t consumed = 0;
    CHECK(rig.guest.write_str(z, std::string("pipe:zero") + '\0', consumed) > 0);
    const uint64_t buf = rig.g.alloc(32);
    rig.g.memory.fill(buf, 0xff, 32);
    CHECK_EQ(rig.guest.rw(z, pipe_cmd::kRead, {{buf, 32}}, consumed), 32);
    CHECK_EQ(rig.g.get<uint64_t>(buf + 24), 0u);

    PipeDriver::Pipe u{};
    REQUIRE(rig.guest.open(u) == 0);
    CHECK_EQ(rig.guest.write_str(u, std::string("pipe:no-such-service") + '\0', consumed), PIPE_ERROR_INVAL);
    CHECK_EQ(consumed, 0);
    CHECK_EQ(rig.guest.write_str(u, "more", consumed), PIPE_ERROR_IO);
    CHECK_EQ(rig.guest.cmd(u, pipe_cmd::kPoll), PIPE_POLL_HUP);
}

TEST(service_args_and_host_close)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    PipeDriver::Pipe p{};
    REQUIRE(rig.guest.open(p) == 0);
    int32_t consumed = 0;
    CHECK(rig.guest.write_str(p, std::string("pipe:hostdriven:sensors") + '\0', consumed) > 0);
    CHECK_STR(HostDrivenService::args, "sensors");
    REQUIRE(HostDrivenService::last_hwpipe != nullptr);
    // A host thread closes the pipe (takes the pipe lock itself).
    android_pipe_host_close(HostDrivenService::last_hwpipe);
    CHECK(rig.irqs.pending(kLine));
    auto sig = rig.guest.interrupt();
    REQUIRE(sig.size() == 1);
    CHECK_EQ(sig[0].second, static_cast<uint32_t>(PIPE_WAKE_CLOSED));
    CHECK_EQ(rig.guest.write_str(p, "x", consumed), PIPE_ERROR_IO);
    const int closes = HostDrivenService::closes;
    CHECK_EQ(rig.guest.cmd(p, pipe_cmd::kClose), 0);
    CHECK_EQ(HostDrivenService::closes, closes + 1);

    PipeDriver::Pipe q{};
    REQUIRE(rig.guest.open(q) == 0);
    CHECK(rig.guest.write_str(q, std::string("pipe:hostdriven") + '\0', consumed) > 0);
    CHECK_STR(HostDrivenService::args, "<null>");
    android_pipe_host_signal_wake(HostDrivenService::last_hwpipe, PIPE_WAKE_WRITE);
    sig = rig.guest.interrupt();
    REQUIRE(sig.size() == 1);
    CHECK_EQ(sig[0].first, q.id);
    CHECK_EQ(sig[0].second, static_cast<uint32_t>(PIPE_WAKE_WRITE));
}

TEST(reprobe_closes_every_pipe)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    PipeDriver::Pipe p{};
    REQUIRE(rig.guest.open(p) == 0);
    int32_t consumed = 0;
    CHECK(rig.guest.write_str(p, std::string("pipe:hostdriven") + '\0', consumed) > 0);
    const int closes = HostDrivenService::closes;
    rig.guest.pipes.clear();
    REQUIRE(rig.guest.probe());  // the VERSION read resets the device
    CHECK_EQ(HostDrivenService::closes, closes + 1);
    CHECK_EQ(rig.dev.open_pipes(), 0u);
}

TEST(bad_commands)
{
    Rig rig;
    // Open before the open buffer is set: nothing happens.
    rig.guest.w(pipe_reg::kCmd, 0);
    CHECK_EQ(rig.dev.open_pipes(), 0u);
    REQUIRE(rig.guest.probe());
    PipeDriver::Pipe p{};
    REQUIRE(rig.guest.open(p) == 0);
    int32_t consumed = 0;
    CHECK(rig.guest.write_str(p, std::string("pipe:pingpong") + '\0', consumed) > 0);
    // A buffer outside guest memory.
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kWrite, {{0x1000, 16}}, consumed), PIPE_ERROR_INVAL);
    // No buffers.
    CHECK_EQ(rig.guest.rw(p, pipe_cmd::kWrite, {}, consumed), PIPE_ERROR_INVAL);
    CHECK_EQ(rig.guest.cmd(p, 77), PIPE_ERROR_INVAL);
    CHECK_EQ(rig.guest.cmd(p, pipe_cmd::kDmaHostMap), 0);
    // Opening with a mismatched id in the command page.
    PipeDriver::Pipe q{};
    q.id = 9;
    q.cmd = rig.g.alloc(4096, 4096);
    rig.g.put<int32_t>(q.cmd + pipe_cmdbuf::kId, 8);
    rig.g.put<uint64_t>(rig.guest.buffers, q.cmd);
    CHECK_EQ(rig.guest.cmd(q, pipe_cmd::kOpen), PIPE_ERROR_INVAL);
    // Closing a pipe that is not open is fine.
    rig.g.put<int32_t>(q.cmd + pipe_cmdbuf::kId, 9);
    CHECK_EQ(rig.guest.cmd(q, pipe_cmd::kClose), 0);
}

TEST(stream_helpers)
{
    AndroidPipeStream s;
    android_pipe_stream_put_be32(&s, 0x01020304);
    android_pipe_stream_put_buffer(&s, "xyz", 3);
    CHECK_EQ(s.data[0], 1u);
    CHECK_EQ(android_pipe_stream_get_be32(&s), 0x01020304u);
    char buf[8] = {};
    CHECK_EQ(android_pipe_stream_get_buffer(&s, buf, 8), 3u);
    CHECK(s.error);
    CHECK(std::memcmp(buf, "xyz", 3) == 0);
}

TEST(registry)
{
    PipeCore core;
    CHECK(core.has_service("zero"));
    CHECK(core.has_service("pingpong"));
    CHECK(!core.has_service("opengles"));
    CHECK(!core.add_type("", nullptr, &kHostDriven));
    CHECK(!core.add_type("bad", nullptr, nullptr));
    CHECK(core.add_type("opengles", nullptr, &kHostDriven));
    CHECK(core.has_service("opengles"));
    android_pipe_add_type("global-test", nullptr, &kHostDriven);
    CHECK(PipeCore::global().has_service("global-test"));
    // The pipe lock is re-entrant.
    core.lock();
    core.lock();
    CHECK(core.held_by_current_thread());
    core.unlock();
    CHECK(core.held_by_current_thread());
    core.unlock();
    CHECK(!core.held_by_current_thread());
}

// A bounded wait for the pipe lock: at once for its owner (re-entrant),
// false after the timeout while another thread holds it, true once free
TEST(pipe_lock_within_a_timeout)
{
    using namespace std::chrono_literals;
    PipeCore core;
    REQUIRE(core.try_lock_for(0ns));
    REQUIRE(core.try_lock_for(0ns));
    CHECK(core.held_by_current_thread());
    core.unlock();
    core.unlock();
    CHECK(!core.held_by_current_thread());

    std::atomic<bool> held{false}, release{false};
    std::thread holder([&] {
        core.lock();
        held = true;
        while (!release) std::this_thread::sleep_for(1ms);
        core.unlock();
    });
    while (!held) std::this_thread::sleep_for(1ms);
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!core.try_lock_for(50ms));
    const auto waited = std::chrono::steady_clock::now() - t0;
    CHECK(waited >= 50ms && waited < 5s);
    CHECK(!core.held_by_current_thread());
    release = true;
    CHECK(core.try_lock_for(5s));
    CHECK(core.held_by_current_thread());
    core.unlock();
    holder.join();
}
