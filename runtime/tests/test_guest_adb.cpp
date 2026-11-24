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
// once more.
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
