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
// a live driver it fails at once. The guest's default overlays, the
// display cutout (guest_cutout.h): the boot property's list, the record,
// each run's plan (a check, overlays no longer named turned off, another
// userdata's record dropped), the command and its markers (also as a
// scripted adbd answers them), the overlays recorded after an answer (a
// change the overlay service refused tried again), when the guest boots
// once more. After the boot: the check's command, its lines as a good and
// a bad boot give them (also over a scripted adbd), what is a miss, and
// the steps that follow (one repair at most, every path bounded, a repair
// command that did not run never taken for a repair); those steps over a
// run (run_verify: the commands it runs, its log lines; also over a
// scripted adbd, a connection per command), and after a restart of the
// guest's framework the wait for its window manager (await_framework).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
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
    // when set: the output for the OPEN's command ("shell:<command>\0")
    std::function<std::string(const std::string&)> answer;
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
        while (g.take(vs::kOpShutdown, p) || g.take(vs::kOpRst, p))
            if (p.h.src_port == host_port) host_shutdown = true;  // not an earlier connection's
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
                if (answer) output = answer(command);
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

TEST(cutout_overlays_and_record)
{
    namespace co = van::runtime::android::cutout;
    using List = std::vector<std::string>;
    CHECK(std::string(co::kProperty) == "androidboot.vendor.overlay.theme");
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    // the property's list: in order, once each, package names only
    CHECK(co::overlays(a) == List{a});
    CHECK(co::overlays(a + ";" + b) == (List{a, b}));
    CHECK(co::overlays(";" + a + ";;" + b + ";" + a + ";") == (List{a, b}));
    CHECK(co::overlays("").empty());
    CHECK(co::overlays("x;y z;1a;$(reboot);a'b") == List{"x"});
    // the record
    const std::string line = co::record_line({a, b}, "66:1234");
    CHECK(line == a + ";" + b + " userdata=66:1234\n");
    List got;
    std::string owner;
    CHECK(co::parse_record(line, got, owner) && got == (List{a, b}) && owner == "66:1234");
    CHECK(!co::parse_record("", got, owner));
    CHECK(!co::parse_record(a + "\n", got, owner));
    CHECK(!co::parse_record(" userdata=66:1\n", got, owner));
}

TEST(cutout_userdata_never_mounted)
{
    namespace co = van::runtime::android::cutout;
    // a superblock as prepare's ext4 writer makes it, then as the guest's
    // mount leaves it, then encrypted
    std::string sb(0x40, '\0');
    sb[0x38] = '\x53';
    sb[0x39] = '\xEF';
    sb[0x30] = '\x01';  // s_wtime: set by the writer
    CHECK(co::never_mounted(sb));
    std::string mounted = sb;
    mounted[0x34] = 1;  // s_mnt_count
    CHECK(!co::never_mounted(mounted));
    mounted = sb;
    mounted[0x2C] = 1;  // s_mtime
    CHECK(!co::never_mounted(mounted));
    std::string encrypted = sb;
    encrypted[0x38] = '\x5c';
    encrypted[0x39] = '\xdd';
    CHECK(!co::never_mounted(encrypted));
    CHECK(!co::never_mounted(sb.substr(0, 0x39)));
}

TEST(cutout_plan)
{
    namespace co = van::runtime::android::cutout;
    using List = std::vector<std::string>;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    const std::string mine = "66:1234", other = "66:99";
    const std::string both = co::record_line({a, b}, mine);
    // named: recorded for this data -> nothing; else checked
    CHECK(co::plan({a, b}, both, mine, false).plan == co::Plan::None);
    CHECK(co::plan({b, a}, both, mine, false).plan == co::Plan::None);
    auto d = co::plan({a, b}, "", mine, true);
    CHECK(d.plan == co::Plan::Check && d.fresh && d.check == (List{a, b}));
    d = co::plan({a, b}, "", mine, false);
    CHECK(d.plan == co::Plan::Check && !d.fresh && d.check == (List{a, b}) && d.disable.empty() && !d.forget);
    d = co::plan({a, b}, co::record_line({a, b}, other), mine, false);
    CHECK(d.plan == co::Plan::Check && d.forget);
    // another set named: the recorded ones not named turned off
    d = co::plan({a}, both, mine, false);
    CHECK(d.plan == co::Plan::Check && d.check == List{a} && d.disable == List{b});
    // none named: the recorded ones off, the record dropped
    d = co::plan({}, both, mine, false);
    CHECK(d.plan == co::Plan::Disable && d.disable == (List{a, b}) && d.check.empty());
    d = co::plan({}, co::record_line({a, b}, other), mine, false);
    CHECK(d.plan == co::Plan::None && d.forget && d.disable.empty());
    CHECK(co::plan({}, "", mine, false).plan == co::Plan::None);
    CHECK(co::plan({}, "garbage", mine, false).forget);
}

TEST(cutout_command_and_answer)
{
    namespace co = van::runtime::android::cutout;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    const std::string cmd = co::command({a}, {b});
    CHECK(cmd.find("cmd overlay list") != std::string::npos);
    CHECK(cmd.find("van-overlay:wait") != std::string::npos);
    // whole lines: an overlay is not taken for another whose name it begins
    CHECK(cmd.find("grep -qxF \"[x] $1\"") != std::string::npos);
    CHECK(cmd.find("cmd overlay disable " + b) != std::string::npos);
    CHECK(cmd.find("cmd overlay disable " + a) == std::string::npos);
    CHECK(cmd.find("cmd overlay enable " + a) != std::string::npos);
    CHECK(cmd.find("cmd overlay enable " + b) == std::string::npos);
    CHECK(cmd.find("default overlay '" + a + "'") != std::string::npos);
    CHECK(cmd.find("pidof com.android.systemui") != std::string::npos);
    CHECK(cmd.find("enable-exclusive") == std::string::npos);
    // the markers
    auto r = co::answer("van-overlay:wait\n");
    CHECK(r.wait && r.overlays.empty());
    CHECK(co::answer("").wait);
    CHECK(co::answer("/system/bin/sh: cmd: not found\n").wait);
    r = co::answer("van-overlay:disabled:" + b + "\r\nvan-overlay:default:" + a + "\n");
    CHECK(!r.wait && r.overlays.size() == 2);
    CHECK(r.overlays[0].first == b && r.overlays[0].second == co::State::Disabled);
    CHECK(r.overlays[1].first == a && r.overlays[1].second == co::State::Default);
    r = co::answer("van-overlay:on:" + a + "\nvan-overlay:early:" + b + "\nvan-overlay:late:c\nvan-overlay:off:x\n"
                   "van-overlay:absent:y\nvan-overlay:failed:z\nvan-overlay:bogus:w\n");
    CHECK(r.overlays.size() == 6 && r.overlays[0].second == co::State::On && r.overlays[1].second == co::State::Early &&
          r.overlays[2].second == co::State::Late && r.overlays[3].second == co::State::Off &&
          r.overlays[4].second == co::State::Absent && r.overlays[5].second == co::State::Failed);
    // the guest boots again: on the data's first boot only for an overlay
    // enabled while SystemUI ran; later, for any enabled at this boot
    const auto of = [&](co::State s) {
        co::Answer x;
        x.wait = false;
        x.overlays = {{a, co::State::On}, {b, s}};
        return x;
    };
    CHECK(!co::reboot(of(co::State::On), false) && !co::reboot(of(co::State::On), true));
    CHECK(!co::reboot(of(co::State::Default), true) && co::reboot(of(co::State::Default), false));
    CHECK(!co::reboot(of(co::State::Early), true) && co::reboot(of(co::State::Early), false));
    CHECK(co::reboot(of(co::State::Late), true) && co::reboot(of(co::State::Late), false));
    CHECK(!co::reboot(of(co::State::Absent), false) && !co::reboot(of(co::State::Failed), false));
    CHECK(!co::reboot(of(co::State::Disabled), false));
}

TEST(cutout_in_effect)
{
    // what the record keeps after an answer: a change the overlay service
    // refused is tried again at the data's next boot
    namespace co = van::runtime::android::cutout;
    using List = std::vector<std::string>;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    const std::string c = "com.example.older";
    const std::string mine = "66:1234";
    const auto answered = [](std::vector<std::pair<std::string, co::State>> o) {
        co::Answer x;
        x.wait = false;
        x.overlays = std::move(o);
        return x;
    };
    // all taken: the boot's overlays, as before
    auto d = co::plan({a, b}, "", mine, true);
    CHECK(co::in_effect(d, answered({{a, co::State::Default}, {b, co::State::Early}})) == (List{a, b}));
    CHECK(co::in_effect(d, answered({{a, co::State::On}, {b, co::State::Late}})) == (List{a, b}));
    CHECK(co::in_effect(d, answered({{a, co::State::Default}, {b, co::State::Absent}})) == (List{a, b}));
    // an enable refused: left out, so the next boot checks it again (and
    // the one in effect stays on)
    const List kept = co::in_effect(d, answered({{a, co::State::Default}, {b, co::State::Failed}}));
    CHECK(kept == List{a});
    auto next = co::plan({a, b}, co::record_line(kept, mine), mine, false);
    CHECK(next.plan == co::Plan::Check && next.check == (List{a, b}) && next.disable.empty());
    // every enable refused, or not answered: no record
    CHECK(co::in_effect(d, answered({{a, co::State::Failed}, {b, co::State::Failed}})).empty());
    CHECK(co::in_effect(d, answered({{a, co::State::Default}})) == List{a});
    // another set named: the one turned off leaves the record, one the
    // service refused to turn off stays in it and is turned off at the
    // next boot
    d = co::plan({a}, co::record_line({a, c}, mine), mine, false);
    CHECK(d.disable == List{c});
    CHECK(co::in_effect(d, answered({{c, co::State::Disabled}, {a, co::State::On}})) == List{a});
    CHECK(co::in_effect(d, answered({{c, co::State::Off}, {a, co::State::On}})) == List{a});
    const List stuck = co::in_effect(d, answered({{c, co::State::Failed}, {a, co::State::On}}));
    CHECK(stuck == (List{a, c}));
    next = co::plan({a}, co::record_line(stuck, mine), mine, false);
    CHECK(next.plan == co::Plan::Check && next.check == List{a} && next.disable == List{c});
    // none named: a refused turn-off keeps the record (Disable again at
    // the next boot); all off drops it
    d = co::plan({}, co::record_line({a, b}, mine), mine, false);
    CHECK(d.plan == co::Plan::Disable);
    CHECK(co::in_effect(d, answered({{a, co::State::Disabled}, {b, co::State::Absent}})).empty());
    const List left = co::in_effect(d, answered({{a, co::State::Disabled}, {b, co::State::Failed}}));
    CHECK(left == List{b});
    next = co::plan({}, co::record_line(left, mine), mine, false);
    CHECK(next.plan == co::Plan::Disable && next.disable == List{b});
}

TEST(cutout_command_over_the_guest_vsock)
{
    // the command reaches the guest's adbd as it is, its markers come back
    namespace co = van::runtime::android::cutout;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    Result res;
    FakeAdbd adbd;
    adbd.output = "van-overlay:default:" + a + "\n";
    run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(), true,
              co::command({a}, {}));
    CHECK(res.ok);
    CHECK(adbd.command == "shell:" + co::command({a}, {}) + std::string(1, '\0'));
    const auto r = co::answer(res.output);
    CHECK(!r.wait && r.overlays.size() == 1 && r.overlays[0].second == co::State::Default);
}

namespace {

namespace co = van::runtime::android::cutout;

// The check's output as the guest's shell writes it, from what dumpsys
// gave in good and bad boots (display 1072x2328, the emulator cutout at
// 171 px)
std::string check_output(const std::string& display, const std::string& window, const std::string& status,
                         const std::string& rotation, bool end = true, const char* eol = "\n")
{
    std::string s = "van-cutout:display:" + display + eol + "van-cutout:window:" + window + eol +
                    "van-cutout:status:" + status + eol + "van-cutout:rotation:" + rotation + eol;
    if (end) s += std::string("van-cutout:end") + eol;
    return s;
}

const std::string kDisplay171 = "cutout DisplayCutout{insets=Rect(0, 171 - 0, 0)";
const std::string kWindow171 = "mDisplayCutout=DisplayCutout{insets=Rect(0, 171 - 0, 0)";
const std::string kWindowNone = "mDisplayCutout=DisplayCutout{insets=Rect(0, 0 - 0, 0)";
const std::string kStatus171 = "type=statusBars frame=[0,0][1072,171]";
const std::string kStatus60 = "type=statusBars frame=[0,0][1072,60]";
const std::string kRotation0 = "mRotation=0 ";

// Drives a Verify with the looks a check gives (the last one repeated):
// the steps it asked for, and the total wait
struct Drive {
    std::vector<co::Verify::Step> steps;
    std::chrono::milliseconds waited{0};
    int repairs = 0;
    co::Verify v;
};

Drive drive(const std::vector<co::Look>& looks, int limit = 100, int failed_repairs = 0)
{
    Drive d;
    co::Verify::Next n = d.v.first();
    size_t at = 0;
    for (int i = 0; i < limit && n.step != co::Verify::Step::Done; i++) {
        d.steps.push_back(n.step);
        d.waited += n.wait;
        if (n.step == co::Verify::Step::Repair) {
            const bool ran = failed_repairs-- <= 0;
            if (ran) d.repairs++;
            n = d.v.repaired(ran);
        } else {
            n = d.v.checked(looks[std::min(at++, looks.size() - 1)]);
        }
    }
    d.steps.push_back(n.step);
    return d;
}

}  // namespace

TEST(cutout_check_command)
{
    const std::string cmd = co::check_command();
    CHECK(cmd.find("dumpsys display 2>/dev/null") != std::string::npos);
    CHECK(cmd.find("dumpsys window displays 2>/dev/null") != std::string::npos);
    // the built-in display's device and display 0 of the window manager
    CHECK(cmd.find("uniqueId=\"local:") != std::string::npos);
    CHECK(cmd.find("/Display: mDisplayId=0/,/Display: mDisplayId=[1-9]/p") != std::string::npos);
    for (const char* m : {"van-cutout:display:", "van-cutout:window:", "van-cutout:status:", "van-cutout:rotation:",
                          "echo van-cutout:end"})
        CHECK(cmd.find(m) != std::string::npos);
    CHECK(cmd.find("mDisplayCutout=DisplayCutout{insets=Rect(") != std::string::npos);
    CHECK(cmd.find("type=statusBars frame=\\[[^]]*\\]\\[[^]]*\\]") != std::string::npos);
    CHECK(cmd.find("'mRotation=[0-3] '") != std::string::npos);
    // nothing the check runs changes the guest
    CHECK(cmd.find("cmd ") == std::string::npos && cmd.find("settings") == std::string::npos &&
          cmd.find("setprop") == std::string::npos);
    CHECK(std::string(co::kRepairCommand) == "cmd activity update-appinfo 0 android");
}

TEST(cutout_check_layout)
{
    // a good boot: the window manager has it, the status bar beside it
    co::Layout l = co::layout(check_output(kDisplay171, kWindow171, kStatus171, kRotation0));
    CHECK(l.complete && l.display && l.display_top == 171 && l.window_read && l.window);
    CHECK(l.status_bar == 171 && l.rotation == 0);
    CHECK(co::look(l) == co::Look::Fine);
    CHECK(co::describe(l) == "display 171, window manager has it, status bar 171, rotation 0");
    // as adb's shell may end lines
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, kStatus171, kRotation0, true, "\r\n"))) ==
          co::Look::Fine);
    // the bad boots: the window manager has none, the status bar its default height
    l = co::layout(check_output(kDisplay171, kWindowNone, kStatus60, kRotation0));
    CHECK(l.window_read && !l.window && l.status_bar == 60);
    CHECK(co::look(l) == co::Look::Missed);
    CHECK(co::describe(l) == "display 171, window manager none, status bar 60, rotation 0");
    // the window manager has it, SystemUI laid out without it
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, kStatus60, kRotation0))) == co::Look::Missed);
    // landscape: the cutout on a side, the status bar its default height
    CHECK(co::look(co::layout(check_output(kDisplay171, "mDisplayCutout=DisplayCutout{insets=Rect(171, 0 - 0, 0)",
                                           "type=statusBars frame=[0,0][2328,60]", "mRotation=1"))) == co::Look::Fine);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, "type=statusBars frame=[0,0][2328,60]",
                                           "mRotation=3"))) == co::Look::Missed);
    // the rotation not found: the status bar is not judged
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, kStatus60, ""))) == co::Look::Fine);
    // the display has no cutout (yet): nothing to miss
    CHECK(co::look(co::layout(check_output("", kWindowNone, kStatus60, kRotation0))) == co::Look::None);
    CHECK(co::look(co::layout(check_output("cutout DisplayCutout{insets=Rect(0, 0 - 0, 0)", kWindowNone, kStatus60,
                                           kRotation0))) == co::Look::None);
    // the output does not say: cut short, the window manager's line or the
    // status bar missing, a shell error
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, kStatus60, kRotation0, false))) ==
          co::Look::Unread);
    CHECK(co::look(co::layout(check_output(kDisplay171, "", kStatus60, kRotation0))) == co::Look::Unread);
    // SystemUI's status bar not laid out yet, as until well after the boot
    // completed (none, then 0 high): waited for, not a miss; a window
    // manager with no cutout is one whatever the status bar
    l = co::layout(check_output(kDisplay171, kWindow171, "", kRotation0));
    CHECK(l.status_bar == -1 && co::look(l) == co::Look::BarPending);
    CHECK(co::describe(l) == "display 171, window manager has it, status bar none, rotation 0");
    l = co::layout(check_output(kDisplay171, kWindow171, "type=statusBars frame=[0,0][0,0]", kRotation0));
    CHECK(l.status_bar == 0 && co::look(l) == co::Look::BarPending);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, "type=statusBars frame=[0,0][1072,0]",
                                           kRotation0))) == co::Look::BarPending);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, "", kRotation0))) == co::Look::Missed);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, "type=statusBars frame=[0,0][0,0]",
                                           kRotation0))) == co::Look::Missed);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, "", "mRotation=1"))) == co::Look::Fine);
    CHECK(co::look(co::layout(check_output(kDisplay171, "mDisplayCutout=DisplayCutout{insets=Rect(0, 171",
                                           kStatus171, kRotation0))) == co::Look::Unread);
    CHECK(co::look(co::layout("")) == co::Look::Unread);
    // no dumpsys answered: no cutout to judge
    CHECK(co::look(co::layout(check_output("", "", "", ""))) == co::Look::None);
    l = co::layout(check_output(kDisplay171, kWindow171, "type=statusBars frame=[0,0][1072", "mRotation=7"));
    CHECK(l.status_bar == -1 && l.rotation == -1);
    CHECK(co::describe(co::layout("")) == "display none, window manager ?, status bar none, rotation ?");
}

TEST(cutout_verify_steps)
{
    using Step = co::Verify::Step;
    using Outcome = co::Verify::Outcome;
    using Look = co::Look;
    using ms = std::chrono::milliseconds;
    // in place: one check, nothing else
    Drive d = drive({Look::Fine});
    CHECK(d.v.outcome() == Outcome::InPlace && d.v.checks() == 1 && d.repairs == 0);
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Done}) && d.waited == ms(0));
    // a miss checked again before the repair: it may still land
    d = drive({Look::Missed, Look::Fine});
    CHECK(d.v.outcome() == Outcome::InPlace && d.repairs == 0 && d.waited == co::Verify::kConfirm);
    // missed twice: repaired once, checked until it holds
    d = drive({Look::Missed, Look::Missed, Look::Missed, Look::Fine});
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Check, Step::Repair, Step::Check, Step::Check, Step::Done}));
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1 && d.v.repairing());
    CHECK(d.waited == co::Verify::kConfirm + 2 * co::Verify::kRepairPoll);
    // still missing: logged as not repaired after kRepairChecks, no second
    // repair, no loop
    d = drive({Look::Missed});
    CHECK(d.v.outcome() == Outcome::NotRepaired && d.repairs == 1);
    CHECK(d.v.checks() == 2 + co::Verify::kRepairChecks);
    CHECK(d.steps.back() == Step::Done);
    // what a check says after the repair does not matter but Fine
    CHECK(drive({Look::Missed, Look::Missed, Look::None}).v.outcome() == Outcome::NotRepaired);
    CHECK(drive({Look::Missed, Look::Missed, Look::Unread}).v.outcome() == Outcome::NotRepaired);
    // no cutout on the display: looked for a while, then left alone
    d = drive({Look::None});
    CHECK(d.v.outcome() == Outcome::NoCutout && d.repairs == 0 && d.v.checks() == co::Verify::kNoneChecks);
    CHECK(d.waited == (co::Verify::kNoneChecks - 1) * co::Verify::kNoneWait);
    CHECK(drive({Look::None, Look::None, Look::Fine}).v.outcome() == Outcome::InPlace);
    CHECK(drive({Look::None, Look::Missed, Look::Missed, Look::Fine}).v.outcome() == Outcome::Repaired);
    // the status bar not laid out yet: waited for, never repaired on it
    d = drive({Look::BarPending, Look::BarPending, Look::BarPending, Look::Fine});
    CHECK(d.v.outcome() == Outcome::InPlace && d.repairs == 0 && d.v.checks() == 4);
    CHECK(d.waited == 3 * co::Verify::kBarPoll);
    d = drive({Look::BarPending});
    CHECK(d.v.outcome() == Outcome::NoStatusBar && d.repairs == 0 && d.v.checks() == co::Verify::kBarChecks);
    // then laid out short: a miss, repaired
    d = drive({Look::BarPending, Look::Missed, Look::Missed, Look::Fine});
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1);
    // a repair before SystemUI laid it out: waited for after it as well
    d = drive({Look::Missed, Look::Missed, Look::BarPending, Look::BarPending, Look::Fine});
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1);
    CHECK(d.waited == co::Verify::kConfirm + co::Verify::kRepairPoll + 2 * co::Verify::kBarPoll);
    d = drive({Look::Missed, Look::Missed, Look::BarPending});
    CHECK(d.v.outcome() == Outcome::NoStatusBar && d.repairs == 1);
    // unread: tried a few times, never repaired on it
    d = drive({Look::Unread});
    CHECK(d.v.outcome() == Outcome::Unread && d.repairs == 0 && d.v.checks() == co::Verify::kUnreadChecks);
    CHECK(drive({Look::Unread, Look::Fine}).v.outcome() == Outcome::InPlace);
    // once done, it stays done
    co::Verify v;
    CHECK(v.checked(Look::Fine).step == Step::Done);
    CHECK(v.checked(Look::Missed).step == Step::Done && v.repaired(true).step == Step::Done);
    CHECK(v.outcome() == Outcome::InPlace && v.checks() == 1);
    // a second repair is never asked for
    co::Verify w;
    w.checked(Look::Missed);
    CHECK(w.checked(Look::Missed).step == Step::Repair);
    CHECK(w.repaired(true).step == Step::Check);
    CHECK(w.repaired(true).step == Step::Done && w.outcome() == Outcome::NotRepaired);
    // a repair command that did not run: tried again once, then the outcome
    // says so (never "repaired")
    d = drive({Look::Missed, Look::Missed, Look::Fine}, 100, 1);
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Check, Step::Repair, Step::Repair, Step::Check, Step::Done}));
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1 && d.v.repair_tries() == 1);
    CHECK(d.waited == co::Verify::kConfirm + 2 * co::Verify::kRepairPoll);
    d = drive({Look::Missed, Look::Missed, Look::Fine}, 100, co::Verify::kRepairTries);
    CHECK(d.v.outcome() == Outcome::RepairNotRun && d.repairs == 0 && !d.v.repairing());
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Check, Step::Repair, Step::Repair, Step::Done}));
    CHECK(std::string(co::name(Outcome::RepairNotRun)) == "the window manager missed it, the repair did not run");
    CHECK(std::string(co::name(Outcome::Repaired)) == "the window manager missed it, repaired");
    CHECK(std::string(co::name(Outcome::NotRepaired)) == "the window manager missed it, not repaired");
}

TEST(cutout_verify_bounded)
{
    // every sequence of looks up to 6 checks long, then each look held:
    // it ends, within its bounds, with one repair at most and only after
    // two misses
    using Look = co::Look;
    const Look all[] = {Look::Fine, Look::None, Look::Missed, Look::BarPending, Look::Unread};
    const int most = co::Verify::kNoneChecks + co::Verify::kUnreadChecks + 2 + co::Verify::kRepairChecks +
                     co::Verify::kBarChecks;
    int runs = 0;
    for (int len = 1; len <= 6; len++) {
        int combos = 1;
        for (int i = 0; i < len; i++) combos *= 5;
        for (int c = 0; c < combos; c++) {
            for (Look tail : all) {
                std::vector<Look> looks;
                for (int i = 0, x = c; i < len; i++, x /= 5) looks.push_back(all[x % 5]);
                looks.push_back(tail);
                Drive d = drive(looks, 200, c % 3);
                runs++;
                CHECK(d.steps.back() == co::Verify::Step::Done);
                CHECK(d.v.outcome() != co::Verify::Outcome::Pending);
                CHECK(d.repairs <= 1);
                CHECK(d.v.checks() <= most);
                // the repair comes right after the second miss
                size_t checks = 0;
                for (size_t i = 0; i < d.steps.size(); i++) {
                    if (d.steps[i] == co::Verify::Step::Check) {
                        checks++;
                    }
                    if (d.steps[i] == co::Verify::Step::Repair) {
                        // after the second miss, or a repair command that did not run
                        CHECK(i > 0);
                        if (d.steps[i - 1] == co::Verify::Step::Check)
                            CHECK(looks[std::min(checks - 1, looks.size() - 1)] == Look::Missed);
                    }
                    if (i > 0 && d.steps[i] == co::Verify::Step::Repair && d.steps[i - 1] == co::Verify::Step::Repair)
                        CHECK(i > 1 && d.steps[i - 2] == co::Verify::Step::Check);
                }
                if (d.repairs == 0) CHECK(d.v.outcome() != co::Verify::Outcome::Repaired);
                CHECK(d.v.repair_tries() <= co::Verify::kRepairTries);
                if (d.v.outcome() == co::Verify::Outcome::InPlace) CHECK(d.repairs == 0);
            }
        }
    }
    CHECK(runs > 80000);
}

TEST(cutout_check_over_the_guest_vsock)
{
    // the check reaches the guest's adbd as it is, its lines come back
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    Result res;
    FakeAdbd adbd;
    adbd.output = check_output(kDisplay171, kWindowNone, kStatus60, kRotation0);
    run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(), true,
              co::check_command());
    CHECK(res.ok);
    CHECK(adbd.command == "shell:" + co::check_command() + std::string(1, '\0'));
    CHECK(co::look(co::layout(res.output)) == co::Look::Missed);
}

namespace {

// A run for run_verify() and await_framework(): each command's answers in
// turn (the last one repeated; none: the command does not run), waits that
// return at once (counted), the log's lines
struct FakeRun {
    std::vector<std::pair<std::string, std::vector<std::string>>> answers;  // command prefix, outputs
    std::vector<std::string> commands, lines;
    std::chrono::milliseconds waited{0};
    int stop_after_waits = -1;   // the run stops at this wait
    int stale_after_shells = -1;  // the framework starts again after this many commands
    bool stopping = false;

    co::Io io()
    {
        co::Io io;
        io.shell = [this](const std::string& c, std::string& out, std::string& why) {
            commands.push_back(c);
            for (auto& [prefix, outs] : answers) {
                if (c.rfind(prefix, 0) != 0) continue;
                if (outs.empty()) break;
                out = outs.front();
                if (outs.size() > 1) outs.erase(outs.begin());
                return true;
            }
            why = "no answer";
            return false;
        };
        io.wait = [this](std::chrono::milliseconds d) {
            if (stop_after_waits == 0) stopping = true;
            if (stop_after_waits >= 0) stop_after_waits--;
            waited += d;
            return !stopping;
        };
        io.log = [this](const std::string& line) { lines.push_back(line); };
        io.stopped = [this] { return stopping; };
        io.stale = [this] { return stale_after_shells >= 0 && static_cast<int>(commands.size()) >= stale_after_shells; };
        return io;
    }
    int count(const std::string& command) const
    {
        return static_cast<int>(std::count(commands.begin(), commands.end(), command));
    }
};

bool starts(const std::string& s, const std::string& prefix) { return s.rfind(prefix, 0) == 0; }
bool ends(const std::string& s, const std::string& suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

TEST(cutout_run_verify_lines)
{
    using Outcome = co::Verify::Outcome;
    const std::string bad = check_output(kDisplay171, kWindowNone, kStatus60, kRotation0);
    const std::string good = check_output(kDisplay171, kWindow171, kStatus171, kRotation0);
    const std::string check = co::check_command(), repair = co::kRepairCommand;
    {
        // a good boot: one check, one line, nothing changed
        FakeRun r;
        r.answers = {{check, {good}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::InPlace);
        CHECK(r.commands == std::vector<std::string>{check});
        REQUIRE(r.lines.size() == 1u);
        CHECK(starts(r.lines[0], "guest cutout: the window manager and the status bar have it (display 171, window "
                                 "manager has it, status bar 171, rotation 0; 1 checks, "));
        CHECK(ends(r.lines[0], " s after the boot completed)"));
    }
    {
        // a bad boot: exactly one repair, then one "repaired" line
        FakeRun r;
        r.answers = {{check, {bad, bad, good}}, {repair, {""}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Repaired);
        CHECK(r.commands == (std::vector<std::string>{check, check, repair, check}));
        REQUIRE(r.lines.size() == 2u);
        CHECK(r.lines[0] == "guest cutout: the window manager missed it (display 171, window manager none, status "
                            "bar 60, rotation 0): the framework's overlays applied again (cmd activity update-appinfo "
                            "0 android)");
        CHECK(starts(r.lines[1], "guest cutout: the window manager missed it, repaired (display 171, window manager "
                                 "has it, status bar 171, rotation 0; 3 checks, "));
        CHECK(r.waited == co::Verify::kConfirm + co::Verify::kRepairPoll);
    }
    {
        // the window manager has it, SystemUI's status bar is short (an
        // overlay change it missed): the same repair
        FakeRun r;
        const std::string short_bar = check_output(kDisplay171, kWindow171, kStatus60, kRotation0);
        r.answers = {{check, {short_bar, short_bar, good}}, {repair, {""}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Repaired);
        CHECK(r.count(repair) == 1);
    }
    {
        // the repair command does not run: tried once more, and the line
        // says so; nothing claims a repair
        FakeRun r;
        r.answers = {{check, {bad, bad, good}}, {repair, {}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::RepairNotRun);
        CHECK(r.count(repair) == co::Verify::kRepairTries && r.count(check) == 2);
        REQUIRE(r.lines.size() == 4u);
        CHECK(starts(r.lines[0], "guest cutout: the window manager missed it (display 171, window manager none"));
        CHECK(r.lines[1] == "guest cutout: the repair did not run: no answer" && r.lines[2] == r.lines[1]);
        CHECK(starts(r.lines[3], "guest cutout: the window manager missed it, the repair did not run (display 171, "
                                 "window manager none"));
        for (const auto& l : r.lines) CHECK(l.find("repaired") == std::string::npos);
    }
    {
        // the run stops during a wait: no line, nothing more run
        FakeRun r;
        r.answers = {{check, {bad}}, {repair, {""}}};
        r.stop_after_waits = 0;
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Pending);
        CHECK(r.commands == std::vector<std::string>{check} && r.lines.empty());
    }
    {
        // the framework starts again during the check: it ends at once,
        // with no line and no repair (its own check follows)
        FakeRun r;
        r.answers = {{check, {bad}}, {repair, {""}}};
        r.stale_after_shells = 1;
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Pending);
        CHECK(r.count(repair) == 0 && r.lines.empty());
    }
    {
        // checks that do not run: tried a few times, never repaired on them
        FakeRun r;
        CHECK(co::run_verify(r.io(), "the restarted framework enabled the screen") == Outcome::Unread);
        CHECK(r.count(check) == co::Verify::kUnreadChecks && r.count(repair) == 0);
        REQUIRE(r.lines.size() == 1u);
        CHECK(ends(r.lines[0], " s after the restarted framework enabled the screen)"));
    }
}

TEST(cutout_framework_restart)
{
    const std::string cmd = co::framework_command();
    CHECK(cmd == "dumpsys window windows 2>/dev/null | grep -m1 -o 'mSystemBooted=[a-z]* mDisplayEnabled=[a-z]*'");
    CHECK(co::framework_booted("mSystemBooted=true mDisplayEnabled=true\n"));
    CHECK(co::framework_booted("mSystemBooted=true mDisplayEnabled=true\r\n"));
    CHECK(!co::framework_booted("mSystemBooted=true mDisplayEnabled=false\n"));
    CHECK(!co::framework_booted("mSystemBooted=false mDisplayEnabled=false\n"));
    CHECK(!co::framework_booted(""));
    {
        // no window manager yet, then one that has not enabled the screen,
        // then one that has: polled until then
        FakeRun r;
        r.answers = {{cmd,
                      {"", "mSystemBooted=false mDisplayEnabled=false\n", "mSystemBooted=true mDisplayEnabled=false\n",
                       "mSystemBooted=true mDisplayEnabled=true\n"}}};
        CHECK(co::await_framework(r.io()) == co::Await::Booted);
        CHECK(r.count(cmd) == 4 && r.waited == 3 * co::kFrameworkPoll);
    }
    {
        // never: bounded
        FakeRun r;
        r.answers = {{cmd, {"mSystemBooted=false mDisplayEnabled=false\n"}}};
        CHECK(co::await_framework(r.io()) == co::Await::TimedOut);
        CHECK(r.count(cmd) == co::kFrameworkPolls);
        CHECK(r.waited == (co::kFrameworkPolls - 1) * co::kFrameworkPoll);
        FakeRun none;  // the shell never answers
        CHECK(co::await_framework(none.io()) == co::Await::TimedOut && none.count(cmd) == co::kFrameworkPolls);
    }
    {
        // another start meanwhile, the run's stop
        FakeRun r;
        r.answers = {{cmd, {"mSystemBooted=false mDisplayEnabled=false\n"}}};
        r.stale_after_shells = 2;
        CHECK(co::await_framework(r.io()) == co::Await::Restarted && r.count(cmd) == 2);
        FakeRun s;
        s.answers = {{cmd, {"mSystemBooted=false mDisplayEnabled=false\n"}}};
        s.stop_after_waits = 1;
        CHECK(co::await_framework(s.io()) == co::Await::Stopped && s.count(cmd) == 2);
    }
}

TEST(cutout_run_verify_over_the_guest_vsock)
{
    // the steps over guest_shell(), each command a connection of its own to
    // a scripted adbd: a bad boot's two checks, one repair, a good check
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    const std::string bad = check_output(kDisplay171, kWindowNone, kStatus60, kRotation0);
    const std::string good = check_output(kDisplay171, kWindow171, kStatus171, kRotation0);
    std::vector<std::string> opened;
    int checks = 0;
    const auto answer = [&](const std::string& open) {
        opened.push_back(open);
        if (open == "shell:" + co::check_command() + std::string(1, '\0')) return ++checks <= 2 ? bad : good;
        return std::string();
    };
    co::Io io;
    io.shell = [&](const std::string& c, std::string& out, std::string& why) {
        return guest_shell(rig.vsock, vs::kAdbGuestPort, c, std::chrono::milliseconds(10000), cancel, &out, &why);
    };
    io.wait = [](std::chrono::milliseconds) { return true; };
    std::vector<std::string> lines;
    std::mutex lines_mu;
    io.log = [&](const std::string& l) {
        std::lock_guard lock(lines_mu);
        lines.push_back(l);
    };
    io.stopped = [&] { return cancel.load(); };
    io.stale = [] { return false; };
    std::atomic<bool> done{false};
    co::Verify::Outcome outcome = co::Verify::Outcome::Pending;
    std::thread t([&] {
        outcome = co::run_verify(io, "the boot completed");
        done.store(true);
    });
    const auto limit = Clock::now() + std::chrono::seconds(30);
    auto adbd = std::make_unique<FakeAdbd>();
    adbd->answer = answer;
    while (!done.load() && Clock::now() < limit) {
        if (adbd->step(rig.g)) {
            adbd = std::make_unique<FakeAdbd>();
            adbd->answer = answer;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    if (!done.load()) cancel.store(true);
    t.join();
    CHECK(outcome == co::Verify::Outcome::Repaired);
    const std::string repair = "shell:" + std::string(co::kRepairCommand) + std::string(1, '\0');
    CHECK(std::count(opened.begin(), opened.end(), repair) == 1);
    CHECK(opened.size() == 4u && checks == 3);
    REQUIRE(lines.size() == 2u);
    CHECK(starts(lines[0], "guest cutout: the window manager missed it (display 171, window manager none, status bar "
                           "60, rotation 0): the framework's overlays applied again"));
    CHECK(starts(lines[1], "guest cutout: the window manager missed it, repaired (display 171, window manager has it"));
}
