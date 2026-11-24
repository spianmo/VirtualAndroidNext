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
// a live driver it fails at once. The display cutout overlay's plan and
// command (guest_cutout.h): the boot property's list, the record, the
// command's markers (also as a scripted adbd answers them).
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "guest_adb.h"
#include "guest_cutout.h"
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
                // the output in two writes, the shell's way
                send(g, {adb::kWrte, 7, m.arg0, output.substr(0, 1)});
            } else if (m.command == adb::kOkay && m.arg1 == 7) {
                if (written_ == 0 && output.size() > 1) {
                    written_ = 1;
                    send(g, {adb::kWrte, 7, m.arg0, output.substr(1)});
                } else if (!closed_) {
                    closed_ = true;
                    send(g, {adb::kClse, 7, m.arg0, {}});
                }
            } else if (m.command == adb::kClse && m.arg1 == 7) {
                host_closed_stream = true;
            }
        }
        return host_shutdown;
    }

private:
    int written_ = 0;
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
               std::chrono::milliseconds cancel_after = std::chrono::milliseconds::max(), bool guest = true,
               const std::string& command = "settings get system vibrate_input_devices")
{
    const auto t0 = Clock::now();
    std::thread t([&] {
        res.ok = guest_shell(rig.vsock, vs::kAdbGuestPort, command, timeout, cancel, &res.output, &res.why);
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

TEST(cutout_plan_and_command)
{
    namespace co = van::runtime::android::cutout;
    const std::string overlay = co::kOverlay;
    CHECK(std::string(co::kProperty) == "androidboot.vendor.overlay.theme");
    // the property's list
    CHECK(co::named(overlay));
    CHECK(co::named("com.example.a;" + overlay));
    CHECK(co::named(overlay + ";com.example.b"));
    CHECK(!co::named(""));
    CHECK(!co::named("com.example.a;com.example.b"));
    CHECK(!co::named(overlay + "x"));
    CHECK(!co::named("x" + overlay));
    CHECK(!co::named("com.android.internal.display.cutout.emulation.tall"));
    // the plan: named -> recorded; not named -> off where this userdata's
    // record says an earlier boot named it, the record dropped for another
    const std::string line = co::record_line("66:1234");
    CHECK(line == overlay + " userdata=66:1234\n");
    CHECK(co::plan(true, "", line) == co::Plan::Record);
    CHECK(co::plan(true, line, line) == co::Plan::Record);
    CHECK(co::plan(false, "", line) == co::Plan::None);
    CHECK(co::plan(false, line, line) == co::Plan::Disable);
    CHECK(co::plan(false, co::record_line("66:99"), line) == co::Plan::Forget);
    // the command: this overlay only, with a marker for each outcome
    const std::string cmd = co::disable_command();
    CHECK(cmd.find("cmd overlay list") != std::string::npos);
    CHECK(cmd.find("cmd overlay disable " + overlay) != std::string::npos);
    CHECK(cmd.find("enable") == std::string::npos);
    CHECK(cmd.find("[x] " + overlay) != std::string::npos);
    CHECK(co::answer("van-cutout:disabled\n") == co::Answer::Disabled);
    CHECK(co::answer("van-cutout:off\n") == co::Answer::Off);
    CHECK(co::answer("van-cutout:failed\n") == co::Answer::Failed);
    CHECK(co::answer("van-cutout:wait\n") == co::Answer::NotYet);
    CHECK(co::answer("") == co::Answer::NotYet);
    CHECK(co::answer("/system/bin/sh: cmd: not found\n") == co::Answer::NotYet);
}

TEST(cutout_command_over_the_guest_vsock)
{
    // the command reaches the guest's adbd as it is, its marker comes back
    namespace co = van::runtime::android::cutout;
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    Result res;
    FakeAdbd adbd;
    adbd.output = "van-cutout:disabled\n";
    run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(), true,
              co::disable_command());
    CHECK(res.ok);
    CHECK(adbd.command == "shell:" + co::disable_command() + std::string(1, '\0'));
    CHECK(co::answer(res.output) == co::Answer::Disabled);
}
