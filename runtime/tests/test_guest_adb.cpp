// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-guest-adb: the Android extension's adb client of the guest's
// adbd (android/guest_adb.h). Messages as adb's protocol frames them
// (header fields, checksum, magic; split and joined streams, a bad magic
// and an oversized payload refused); a shell session's replies (CNXN,
// OPEN "shell:<command>", OKAY for each WRTE, CLSE; an adbd that wants
// authentication or refuses the stream fails it); guest_shell() over a
// virtio-vsock device driven as Linux's driver drives it
// (devices/tests/support) with a scripted adbd on the guest's port 5555:
// the command's output; a refused connection, a guest that never answers
// (the timeout) and a cancel each end it within their bound, and without
// a live driver it fails at once. guest_shell_stream(): a command that
// writes on (a logcat) gives each piece as it comes, ticks while it waits,
// is not ended by its open timeout once open, and ends at a cancel; once its
// on_tick wants no more ticks none comes, the output does, and a cancel ends
// it within its idle slice; one that never opens fails at its open timeout.
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "guest_adb.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/vsock.h"
#include "vsock_guest.h"

using namespace van::runtime::android;
namespace dv = van::devices::virtio;
namespace vs = van::devices::virtio::vsock;
using van_test::GuestVsock;
using van_test::VsockPacket;

namespace {

using Clock = std::chrono::steady_clock;

std::string le32(uint32_t v)
{
    std::string s;
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
    return s;
}

// adb's framing written out by hand (protocol.txt), the oracle of encode()
std::string frame(uint32_t cmd, uint32_t a0, uint32_t a1, const std::string& data)
{
    uint32_t sum = 0;
    for (char c : data) sum += static_cast<uint8_t>(c);
    return le32(cmd) + le32(a0) + le32(a1) + le32(static_cast<uint32_t>(data.size())) + le32(sum) +
           le32(cmd ^ 0xffffffffu) + data;
}

std::vector<adb::Message> parse_all(adb::Reader& r)
{
    std::vector<adb::Message> out;
    adb::Message m;
    while (r.next(m)) out.push_back(m);
    return out;
}

struct Rig {
    van_test::FakeGuest guest{16 << 20};
    van::devices::IrqController irqs;
    dv::VirtioVsock vsock;
    dv::VirtioMmioTransport transport{guest.memory, van::devices::IrqLine(&irqs, 96), &vsock};
    GuestVsock g{transport, guest};
};

// The guest's adbd for one connection, in the guest's thread (the test's)
struct FakeAdbd {
    enum class Mode { Answer, RefuseConnect, Silent, RefuseStream, Auth };
    Mode mode = Mode::Answer;
    std::string output = "1\n";
    // the writes instead of output's two (the shell's way); keep_open: no
    // CLSE after the last (a command that runs on)
    std::vector<std::string> writes;
    bool keep_open = false;
    std::string command;  // the OPEN's
    uint32_t host_port = 0;
    bool host_closed_stream = false;  // the host's CLSE of the shell stream
    bool host_shutdown = false;       // the host's vsock SHUTDOWN or RST
    adb::Reader reader;

    void send(GuestVsock& g, const adb::Message& m)
    {
        g.send_rw(vs::kAdbGuestPort, host_port, adb::encode(m));
    }

    // One pass over what the host sent; true once the session is over
    bool step(GuestVsock& g)
    {
        VsockPacket p;
        if (!host_port && g.take(vs::kOpRequest, p)) {
            if (p.h.dst_port != vs::kAdbGuestPort) return true;
            host_port = p.h.src_port;
            if (mode == Mode::RefuseConnect) {
                g.send(g.to_host(vs::kAdbGuestPort, host_port, vs::kOpRst));
                return true;
            }
            g.send(g.to_host(vs::kAdbGuestPort, host_port, vs::kOpResponse));
        }
        if (!host_port) return false;
        while (g.take(vs::kOpShutdown, p) || g.take(vs::kOpRst, p)) host_shutdown = true;
        const std::string bytes = g.take_data(host_port, vs::kAdbGuestPort);
        reader.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        for (const adb::Message& m : parse_all(reader)) {
            if (mode == Mode::Silent) continue;
            if (m.command == adb::kCnxn) {
                if (mode == Mode::Auth) {
                    send(g, {adb::kAuth, 1, 0, std::string(20, 'x')});
                } else {
                    send(g, {adb::kCnxn, adb::kVersion, 4096, std::string("device::ro.product.name=sdk;\0", 30)});
                }
            } else if (m.command == adb::kOpen) {
                command = m.data;
                if (mode == Mode::RefuseStream) {
                    send(g, {adb::kClse, 0, m.arg0, {}});
                    continue;
                }
                send(g, {adb::kOkay, 7, m.arg0, {}});
                if (writes.empty()) {
                    // the output in two writes, the shell's way
                    writes.push_back(output.substr(0, 1));
                    if (output.size() > 1) writes.push_back(output.substr(1));
                }
                send(g, {adb::kWrte, 7, m.arg0, writes[0]});
                written_ = 1;
            } else if (m.command == adb::kOkay && m.arg1 == 7) {
                if (written_ < writes.size()) {
                    send(g, {adb::kWrte, 7, m.arg0, writes[written_++]});
                } else if (!closed_ && !keep_open) {
                    closed_ = true;
                    send(g, {adb::kClse, 7, m.arg0, {}});
                } else {
                    all_taken = true;
                }
            } else if (m.command == adb::kClse && m.arg1 == 7) {
                host_closed_stream = true;
            }
        }
        return host_shutdown;
    }

    bool all_taken = false;  // the host took the last write (keep_open)

private:
    size_t written_ = 0;
    bool closed_ = false;
};

struct Result {
    std::atomic<bool> done{false};
    bool ok = false;
    std::string output, why;
    double seconds = 0;
};

// guest_shell() on a thread while the test plays the guest (once its
// driver probed) until it returns (bounded by limit)
void run_shell(Rig& rig, FakeAdbd& adbd, std::chrono::milliseconds timeout, std::atomic<bool>& cancel, Result& res,
               std::chrono::milliseconds cancel_after = std::chrono::milliseconds::max(), bool guest = true)
{
    const auto t0 = Clock::now();
    std::thread t([&] {
        res.ok = guest_shell(rig.vsock, vs::kAdbGuestPort, "settings get system vibrate_input_devices", timeout,
                             cancel, &res.output, &res.why);
        res.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
        res.done.store(true);
    });
    const auto limit = t0 + timeout + std::chrono::seconds(5);
    while (!res.done.load() && Clock::now() < limit) {
        if (guest) adbd.step(rig.g);
        if (cancel_after != std::chrono::milliseconds::max() && Clock::now() - t0 >= cancel_after) cancel.store(true);
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    t.join();
    // what the host sent after it returned
    if (guest) adbd.step(rig.g);
}

}  // namespace

TEST(messages_framed_as_adb_frames_them)
{
    const adb::Message m{adb::kOpen, 1, 0, std::string("shell:id\0", 9)};
    CHECK(adb::encode(m) == frame(adb::kOpen, 1, 0, m.data));
    CHECK(adb::encode({adb::kOkay, 7, 1, {}}) == frame(adb::kOkay, 7, 1, ""));
    // a stream of three messages, fed a byte at a time and all at once
    const std::string stream = frame(adb::kCnxn, adb::kVersion, 4096, "device::\0") +
                               frame(adb::kWrte, 7, 1, std::string(5000, 'z')) + frame(adb::kClse, 7, 1, "");
    for (size_t step : {size_t{1}, size_t{7}, stream.size()}) {
        adb::Reader r;
        std::vector<adb::Message> got;
        for (size_t i = 0; i < stream.size(); i += step) {
            r.feed(reinterpret_cast<const uint8_t*>(stream.data() + i), std::min(step, stream.size() - i));
            for (auto& x : parse_all(r)) got.push_back(x);
        }
        REQUIRE(got.size() == 3u);
        CHECK(got[0].command == adb::kCnxn && got[0].arg0 == adb::kVersion && got[0].arg1 == 4096u);
        CHECK(got[1].command == adb::kWrte && got[1].data == std::string(5000, 'z'));
        CHECK(got[2].command == adb::kClse && got[2].arg0 == 7u && got[2].arg1 == 1u && got[2].data.empty());
        CHECK(!r.bad());
    }
    // a bad magic, a payload over the maximum: the stream is bad
    std::string bad = frame(adb::kOkay, 1, 2, "");
    bad[20] ^= 1;
    adb::Reader r1;
    r1.feed(reinterpret_cast<const uint8_t*>(bad.data()), bad.size());
    CHECK(parse_all(r1).empty() && r1.bad());
    std::string big = le32(adb::kWrte) + le32(1) + le32(1) + le32(adb::kMaxPayload + 1) + le32(0) +
                      le32(adb::kWrte ^ 0xffffffffu);
    adb::Reader r2;
    r2.feed(reinterpret_cast<const uint8_t*>(big.data()), big.size());
    CHECK(parse_all(r2).empty() && r2.bad());
}

TEST(shell_session_replies)
{
    adb::ShellSession s("settings get system vibrate_input_devices");
    const auto first = s.start();
    REQUIRE(first.size() == 1u);
    CHECK(first[0].command == adb::kCnxn && first[0].arg0 == adb::kVersion && first[0].data == std::string("host::\0", 7));
    auto r = s.on_message({adb::kCnxn, adb::kVersion, 4096, "device::"});
    REQUIRE(r.size() == 1u);
    CHECK(r[0].command == adb::kOpen && r[0].arg0 == 1u &&
          r[0].data == std::string("shell:settings get system vibrate_input_devices\0", 48));
    CHECK(s.on_message({adb::kCnxn, adb::kVersion, 4096, "device::"}).empty());  // once
    CHECK(s.on_message({adb::kOkay, 9, 1, {}}).empty());
    r = s.on_message({adb::kWrte, 9, 1, "1"});
    REQUIRE(r.size() == 1u);
    CHECK(r[0].command == adb::kOkay && r[0].arg0 == 1u && r[0].arg1 == 9u);
    CHECK(s.on_message({adb::kWrte, 9, 2, "other stream"}).empty());
    r = s.on_message({adb::kWrte, 9, 1, "\n"});
    REQUIRE(r.size() == 1u);
    r = s.on_message({adb::kClse, 9, 1, {}});
    REQUIRE(r.size() == 1u);
    CHECK(r[0].command == adb::kClse && r[0].arg0 == 1u && r[0].arg1 == 9u);
    CHECK(s.done() && !s.failed() && s.output() == "1\n");
    // authentication wanted, a stream refused
    adb::ShellSession a("id");
    a.start();
    a.on_message({adb::kAuth, 1, 0, "token"});
    CHECK(a.failed() && a.error().find("authentication") != std::string::npos);
    adb::ShellSession b("id");
    b.start();
    b.on_message({adb::kCnxn, adb::kVersion, 4096, "device::"});
    b.on_message({adb::kClse, 0, 1, {}});
    CHECK(b.failed() && !b.done());
}

TEST(shell_over_the_guest_vsock)
{
    Rig rig;
    std::atomic<bool> cancel{false};
    {
        // no driver yet: at once
        Result res;
        FakeAdbd adbd;
        run_shell(rig, adbd, std::chrono::milliseconds(2000), cancel, res, std::chrono::milliseconds::max(), false);
        CHECK(!res.ok && res.why.find("not live") != std::string::npos && res.seconds < 0.5);
    }
    REQUIRE(rig.g.probe());
    {
        Result res;
        FakeAdbd adbd;
        run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res);
        CHECK(res.ok);
        CHECK(res.output == "1\n");
        CHECK(adbd.command == std::string("shell:settings get system vibrate_input_devices\0", 48));
        CHECK(adbd.host_closed_stream);
        CHECK(adbd.host_shutdown);  // the connection closed after it
        if (!res.ok) std::fprintf(stderr, "guest_shell: %s\n", res.why.c_str());
    }
    for (FakeAdbd::Mode mode : {FakeAdbd::Mode::RefuseConnect, FakeAdbd::Mode::RefuseStream, FakeAdbd::Mode::Auth}) {
        Result res;
        FakeAdbd adbd;
        adbd.mode = mode;
        run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res);
        CHECK(!res.ok && res.seconds < 5);
        std::fprintf(stderr, "refused (mode %d): %s\n", static_cast<int>(mode), res.why.c_str());
    }
    {
        // a guest that never answers: the timeout
        Result res;
        FakeAdbd adbd;
        adbd.mode = FakeAdbd::Mode::Silent;
        run_shell(rig, adbd, std::chrono::milliseconds(600), cancel, res);
        CHECK(!res.ok && res.why.find("no answer within 600 ms") != std::string::npos);
        CHECK(res.seconds >= 0.55 && res.seconds < 2);
    }
    {
        // a cancel while it waits: within a slice
        Result res;
        FakeAdbd adbd;
        adbd.mode = FakeAdbd::Mode::Silent;
        run_shell(rig, adbd, std::chrono::milliseconds(30000), cancel, res, std::chrono::milliseconds(300));
        CHECK(!res.ok && res.why == "cancelled");
        CHECK(res.seconds < 1.5);
    }
}

namespace {

// guest_shell_stream() on a thread while the test plays the guest: what it
// gave, its ticks, its result; the test cancels it `cancel_after` after
// the guest's last write was taken (or after it started, for a guest that
// never opens), and waits for it within limit
struct Stream {
    std::atomic<bool> done{false};
    std::atomic<bool> cancel{false};
    std::atomic<int> ticks{0};
    int tick_limit = -1;  // the tick that wants no more; -1: none
    bool ok = false;
    std::string output, why;
    double seconds_after_cancel = -1;  // from the cancel to its return
};

void run_stream(Rig& rig, FakeAdbd& adbd, ShellStream opts, Stream& res, std::chrono::milliseconds cancel_after,
                std::chrono::milliseconds limit)
{
    const auto t0 = Clock::now();
    opts.on_output = [&res](std::string_view piece) { res.output += piece; };
    opts.on_tick = [&res] { return ++res.ticks != res.tick_limit; };
    std::thread t([&] {
        res.ok = guest_shell_stream(rig.vsock, vs::kAdbGuestPort, "logcat -s a", opts, res.cancel, &res.why);
        res.done.store(true);
    });
    Clock::time_point taken{}, cancelled{};
    while (!res.done.load() && Clock::now() < t0 + limit) {
        adbd.step(rig.g);
        if (adbd.all_taken && taken == Clock::time_point{}) taken = Clock::now();
        const auto from = adbd.writes.empty() || adbd.mode == FakeAdbd::Mode::Silent ? t0 : taken;
        if (from != Clock::time_point{} && !res.cancel.load() && Clock::now() - from >= cancel_after) {
            res.cancel.store(true);
            cancelled = Clock::now();
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    t.join();
    if (cancelled != Clock::time_point{})
        res.seconds_after_cancel = std::chrono::duration<double>(Clock::now() - cancelled).count();
    adbd.step(rig.g);
}

}  // namespace

TEST(stream_over_the_guest_vsock)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    {
        // a command that writes on: each piece as it comes, ticks while it
        // waits past its open timeout, its end at the cancel
        FakeAdbd adbd;
        adbd.writes = {"D/a: one\n", "D/a: tw", "o\r\n"};
        adbd.keep_open = true;
        ShellStream opts;
        opts.open_timeout = std::chrono::milliseconds(300);
        Stream res;
        run_stream(rig, adbd, opts, res, std::chrono::milliseconds(800), std::chrono::seconds(10));
        CHECK(!res.ok && res.why == "cancelled");
        CHECK(res.output == "D/a: one\nD/a: two\r\n");
        CHECK(res.ticks.load() >= 8);  // 800 ms of 50 ms slices, at least
        CHECK(res.seconds_after_cancel >= 0 && res.seconds_after_cancel < 1);
        CHECK(adbd.command == std::string("shell:logcat -s a\0", 18));
        CHECK(adbd.host_shutdown);
    }
    {
        // ticks until on_tick wants no more: none after the third, the
        // output still taken, the cancel seen within the idle slice
        FakeAdbd adbd;
        adbd.writes = {"D/a: one\n", "D/a: two\n"};
        adbd.keep_open = true;
        ShellStream opts;
        opts.idle_slice = std::chrono::milliseconds(300);
        Stream res;
        res.tick_limit = 3;
        run_stream(rig, adbd, opts, res, std::chrono::milliseconds(1000), std::chrono::seconds(10));
        CHECK(!res.ok && res.why == "cancelled");
        CHECK(res.output == "D/a: one\nD/a: two\n");
        CHECK_EQ(res.ticks.load(), 3);
        CHECK(res.seconds_after_cancel >= 0 && res.seconds_after_cancel < 1.3);
    }
    {
        // one that ends by itself: true, all of it
        FakeAdbd adbd;
        adbd.writes = {"x", "y", "z\n"};
        Stream res;
        run_stream(rig, adbd, ShellStream{}, res, std::chrono::seconds(30), std::chrono::seconds(10));
        CHECK(res.ok && res.output == "xyz\n" && adbd.host_closed_stream);
    }
    {
        // a guest that never opens it: the open timeout
        FakeAdbd adbd;
        adbd.mode = FakeAdbd::Mode::Silent;
        ShellStream opts;
        opts.open_timeout = std::chrono::milliseconds(400);
        Stream res;
        const auto t0 = Clock::now();
        run_stream(rig, adbd, opts, res, std::chrono::seconds(30), std::chrono::seconds(10));
        const double s = std::chrono::duration<double>(Clock::now() - t0).count();
        CHECK(!res.ok && res.why.find("no answer within 400 ms") != std::string::npos);
        CHECK(s >= 0.35 && s < 2);
        CHECK(res.ticks.load() >= 4);
    }
}
