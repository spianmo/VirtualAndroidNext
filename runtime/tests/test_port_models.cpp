// SPDX-License-Identifier: GPL-2.0-or-later
//
// The model endpoints of the console ports (src/port_models.h) driven by a
// guest (the devices' console guest on fake guest memory, notifications on
// the caller's thread): the modem on a generic port and the UWB
// controller on a console port answer byte for byte, whatever the guest's
// writes split (the modem also with the virtual SIM: its pushes, a data
// call, an SMS PDU in two writes, the trace with the number and the PDU
// left out, its counts at the stop); garbage gets its error and the
// stream stays framed; the modem's calls on the port (a simulated call's
// RINGs from its timer, an incoming call and a hand-off's states from the
// host's thread, the query whether an incoming call fits, the hand-off's
// events to the host's hook, the pushes after the stop refused); while
// the guest reads nothing the replies wait and, past the endpoint's bound,
// the guest's writes wait too, then all flow once it reads; the guest's
// close drops a partial command, the waiting replies and the bytes it
// left; stop() answers nothing more and logs the counts once. A host
// thread reads the counts and stops the endpoints while the guest's thread
// talks (also under ThreadSanitizer on the build server).
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../src/port_models.h"
#include "check.h"
#include <map>
#include <mutex>
#include "console_guest.h"
#include "fake_guest.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/console.h"
#include "van/devices/virtio/mmio_transport.h"

using namespace van::runtime;
namespace dev = van::devices;
namespace vio = van::devices::virtio;

namespace {

constexpr uint32_t kModemPort = 1;  // a generic port, as the stock vport9p1
constexpr uint32_t kUwbPort = 2;    // a console port, as hvc2

std::string esc(const std::string& s)
{
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) {
        if (c == '\r') o += "\\r";
        else if (c >= 0x20 && c < 0x7f) o += static_cast<char>(c);
        else {
            o += "\\x";
            o += d[c >> 4];
            o += d[c & 15];
        }
    }
    return o;
}

#define CHECK_BYTES(a, b)                                                                                 \
    do {                                                                                                  \
        const std::string va_ = esc(a), vb_ = esc(b);                                                     \
        if (va_ != vb_) rt_test::fail(__FILE__, __LINE__, std::string(#a) + ": \"" + va_ + "\" vs \"" + vb_ + "\""); \
    } while (0)

std::string bytes(std::initializer_list<int> b)
{
    std::string s;
    for (int v : b) s += static_cast<char>(v);
    return s;
}

// A scheduler the test turns: due callbacks run on the test's thread at run_due()
struct ManualScheduler final : dev::Scheduler {
    struct Now final : dev::Clock {
        uint64_t t = 1'000'000'000;
        uint64_t now_ns() const override { return t; }
    } clock_;
    std::mutex mu;
    std::map<uint64_t, std::pair<uint64_t, dev::TimerCallback>> timers;  // id -> (deadline, fn)
    uint64_t next = 1;
    const dev::Clock& clock() const override { return clock_; }
    uint64_t schedule_at(uint64_t deadline_ns, dev::TimerCallback fn) override
    {
        std::lock_guard lock(mu);
        timers[next] = {deadline_ns, std::move(fn)};
        return next++;
    }
    bool cancel(uint64_t id) override
    {
        std::lock_guard lock(mu);
        return timers.erase(id) > 0;
    }
    void advance(uint64_t ns)
    {
        clock_.t += ns;
        for (;;) {
            dev::TimerCallback fn;
            {
                std::lock_guard lock(mu);
                auto it = timers.begin();
                while (it != timers.end() && it->second.first > clock_.t) ++it;
                if (it == timers.end()) return;
                fn = std::move(it->second.second);
                timers.erase(it);
            }
            fn();
        }
    }
};

struct Rig {
    explicit Rig(size_t port_buffer = 64 * 1024, bool sim = false, bool call_host = false,
                 ManualScheduler* scheduler = nullptr)
        : con(options(port_buffer)), t(guest.memory, dev::IrqLine(&irqs, 97), &con), g(t, guest, 4)
    {
        dev::modem::AtModem::Options mo;
        mo.sim = sim;
        mo.call_host = call_host;
        ModemEndpoint::CallHooks hooks;
        hooks.scheduler = scheduler;
        hooks.events = [this](const ModemEndpoint::Calls::Event& e) { events.push_back(e); };
        ModemEndpoint::Trace tr;
        if (sim) tr = [this](std::string_view line, std::string_view reply) { trace.emplace_back(line, reply); };
        modem = std::make_shared<ModemEndpoint>([this](const std::string& l) { log.push_back(l); }, mo,
                                                std::move(tr), hooks);
        uwb = std::make_shared<UwbEndpoint>([this](const std::string& l) { log.push_back(l); });
        con.port(kModemPort)->set_handler(modem);
        modem->attached(*con.port(kModemPort));
        con.port(kUwbPort)->set_handler(uwb);
        uwb->attached(*con.port(kUwbPort));
        ok = g.probe();
        g.run_control();
    }
    static vio::VirtioConsole::Options options(size_t port_buffer)
    {
        vio::VirtioConsole::Options o;
        o.max_ports = 4;
        o.port_buffer = port_buffer;
        o.ports = {vio::ConsolePortConfig{0, "", true, true, 0, 0}, vio::ConsolePortConfig{1, "modem", false, true, 0, 0},
                   vio::ConsolePortConfig{2, "uwb", true, true, 0, 0}};
        return o;
    }
    // the guest's write, then everything it can read back
    std::string talk(uint32_t port, const std::string& s)
    {
        g.write_port(port, s);
        g.reclaim(port);
        return g.read_port(port);
    }

    van_test::FakeGuest guest{8 << 20};
    dev::IrqController irqs;
    vio::VirtioConsole con;
    vio::VirtioMmioTransport t;
    van_test::GuestConsole g;
    std::shared_ptr<ModemEndpoint> modem;
    std::shared_ptr<UwbEndpoint> uwb;
    std::vector<std::string> log;
    std::vector<std::pair<std::string, std::string>> trace;
    std::vector<ModemEndpoint::Calls::Event> events;
    bool ok = false;
};

const std::string kUciInit = bytes({0x20, 0x00, 0x00, 0x01, 0x00, 0x20, 0x02, 0x00, 0x00, 0x2c, 0x01, 0x00, 0x02,
                                    0x30, 0x30});
const std::string kUciReplies =
    bytes({0x40, 0x00, 0x00, 0x01, 0x00, 0x60, 0x01, 0x00, 0x01, 0x01, 0x40, 0x02, 0x00, 0x0a, 0x00, 0x02, 0x00,
           0x01, 0x30, 0x01, 0x30, 0x01, 0x10, 0x00, 0x4c, 0x01, 0x00, 0x01, 0x00});

}  // namespace

TEST(the_modem_on_a_generic_port)
{
    Rig r;
    REQUIRE(r.ok);
    CHECK(r.g.hvc == std::vector<uint32_t>({0, 2}));
    r.g.open_port(kModemPort, true);
    CHECK_BYTES(r.talk(kModemPort, "ATE0Q0V1\rAT+CMEE=1\r"), "\rOK\r\rOK\r");
    // a command in three writes, one reply at its CR
    CHECK_BYTES(r.talk(kModemPort, "AT+C"), "");
    CHECK_BYTES(r.talk(kModemPort, "FUN"), "");
    CHECK_BYTES(r.talk(kModemPort, "?\r"), "\r+CFUN: 0\rOK\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CPIN?\rAT+CREG=2\rAT+CFUN=1\r"), "\r+CME ERROR: 10\r\rOK\r\rOK\r+CREG: 0\r");
    // garbage and an unknown command, answered at once; framing kept
    CHECK_BYTES(r.talk(kModemPort, std::string("\x01\x02junk\xff\r", 8) + "AT+XYZ\rAT+CFUN?\r"),
                "\r+CME ERROR: 4\r\r+CME ERROR: 4\r\r+CFUN: 1\rOK\r");
    CHECK(r.modem->radio_on());
    CHECK_EQ(r.modem->commands(), uint64_t{9});
    CHECK_EQ(r.modem->unsupported(), uint64_t{2});
    CHECK_EQ(r.modem->pending(), size_t{0});
}

TEST(the_virtual_sim_on_a_generic_port)
{
    Rig r(64 * 1024, true);
    REQUIRE(r.ok);
    CHECK(r.modem->sim());
    r.g.open_port(kModemPort, true);
    CHECK_BYTES(r.talk(kModemPort, "ATE0Q0V1\rAT+CMEE=1\rAT+CREG=2\rAT+CPIN?\r"),
                "\rOK\r\rOK\r\rOK\r\r+CPIN: READY\rOK\r");
    // the radio on: the registration and the signal pushed after the result
    CHECK_BYTES(r.talk(kModemPort, "AT+CFUN=1\r"),
                "\rOK\r+CREG: 1,\"0001\",\"00000001\",7\r"
                "+CSQ: 99,99,2147483647,2147483647,2147483647,2147483647,2147483647,25,85,7,150,15\r");
    // a data call; an SMS whose PDU comes in two writes
    CHECK_BYTES(r.talk(kModemPort, "AT+CGDCONT=1,\"IP\",\"phone\",,0,0\rAT+CGCONTRDP=1\r"),
                "\rOK\r\r+CGCONTRDP: 1,5,\"phone\",10.0.2.15/24,10.0.2.2,10.0.2.3\rOK\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CMGS=5\r0001"), "\r> \r");
    CHECK_BYTES(r.talk(kModemPort, "00000000\x1a\r"), "\r+CMGS: 0\rOK\r");
    CHECK_BYTES(r.talk(kModemPort, "ATD112;\r"), "\r+CME ERROR: 30\r");
    CHECK_EQ(r.modem->data_calls(), uint64_t{1});
    // the trace: every line and its reply, the number and the PDU left out
    REQUIRE(r.trace.size() == 10u);
    CHECK(r.trace[3].first == "AT+CPIN?" && r.trace[3].second == "\r+CPIN: READY\rOK\r");
    CHECK(r.trace[8].first == "<PDU of 12 characters>");
    CHECK(r.trace[9].first == "ATD...");
    r.modem->stop();
    REQUIRE(r.log.size() == 2u);
    CHECK_BYTES(r.log[0], std::string("modem: an emergency dial refused: no host to take it (never simulated)"));
    CHECK_BYTES(r.log[1], std::string("modem: 9 commands (not supported 0), radio on; virtual SIM: 1 data calls, "
                                      "1 dials, 1 SMS taken; calls: 0 simulated, 0 handed to the host (0 "
                                      "emergency), 1 refused, 0 incoming (0 answered)"));
}

TEST(the_modems_calls_on_the_port)
{
    ManualScheduler sched;
    Rig r(64 * 1024, true, true, &sched);
    REQUIRE(r.ok);
    // before the port is attached nothing is pushed: the rig attached it
    r.g.open_port(kModemPort, true);
    CHECK_BYTES(r.talk(kModemPort, "AT+CMEE=1\r"), "\rOK\r");
    // the radio off: no incoming call
    CHECK(!r.modem->registered());
    CHECK(!r.modem->can_take_incoming_call());
    CHECK(!r.modem->incoming_call("+15555550199"));
    r.talk(kModemPort, "AT+CFUN=1\r");
    CHECK(r.modem->registered());
    CHECK(r.modem->can_take_incoming_call());
    // a simulated call: its timer's RINGs reach the guest; while it dials
    // and alerts no incoming call fits (the query says so beforehand)
    CHECK_BYTES(r.talk(kModemPort, "ATD5555550123;\r"), "\rOK\r");
    CHECK(!r.modem->can_take_incoming_call());
    sched.advance(dev::modem::Calls::kDialing);
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CLCC\r"), "\r+CLCC: 1,0,3,0,0,5555550123,129\rOK\r");
    sched.advance(dev::modem::Calls::kAlerting);
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CLCC\r"), "\r+CLCC: 1,0,0,0,0,5555550123,129\rOK\r");
    CHECK(r.modem->can_take_incoming_call());  // active: a waiting call fits
    // the other side hangs up (the host's thread)
    CHECK(r.modem->remote_hangup());
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CLCC\r"), "\rOK\r");
    // an incoming call from the host's thread rings until answered
    std::thread host([&] { CHECK(r.modem->incoming_call("+15555550199")); });
    host.join();
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    sched.advance(dev::modem::Calls::kRingRepeat);
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    CHECK_BYTES(r.talk(kModemPort, "ATA\r"), "");
    CHECK_BYTES(r.talk(kModemPort, "AT+CLCC\r"), "\r+CLCC: 1,1,0,0,0,15555550199,145\rOK\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CHLD=1\r"), "");
    // a hand-off: the event to the host's hook, the host's states back
    r.modem->set_outgoing_to_host(true);
    CHECK_BYTES(r.talk(kModemPort, "ATD+12025550123;\r"), "\rOK\r");
    REQUIRE(r.events.size() == 1u);
    CHECK(r.events[0].kind == ModemEndpoint::Calls::Event::Kind::Dial);
    CHECK(r.events[0].number == "+12025550123");
    CHECK(r.modem->open_handoffs() == std::vector<uint32_t>({r.events[0].id}));
    CHECK_EQ(r.modem->handoff_state(r.events[0].id, ModemEndpoint::Calls::HostState::Active), 1);
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CLCC\r"), "\r+CLCC: 1,0,0,0,0,12025550123,145\rOK\r");
    CHECK_BYTES(r.talk(kModemPort, "ATH\r"), "");
    REQUIRE(r.events.size() == 2u);
    CHECK(r.events[1].kind == ModemEndpoint::Calls::Event::Kind::GuestEnded);
    CHECK(r.modem->open_handoffs().empty());
    CHECK_EQ(r.modem->handoff_state(r.events[0].id, ModemEndpoint::Calls::HostState::Ended), -1);
    // the user cancels the next one: the guest's call ends
    CHECK_BYTES(r.talk(kModemPort, "ATD+12025550123;\r"), "\rOK\r");
    REQUIRE(r.events.size() == 3u);
    CHECK_EQ(r.modem->handoff_state(r.events[2].id, ModemEndpoint::Calls::HostState::Ended), 1);
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    CHECK_BYTES(r.talk(kModemPort, "AT+CLCC\r"), "\rOK\r");
    // while the guest has the port closed a push changes the model, sends nothing
    CHECK(r.modem->incoming_call("+15555550199"));
    CHECK_BYTES(r.g.read_port(kModemPort), "\rRING\r");
    r.g.open_port(kModemPort, false);
    sched.advance(dev::modem::Calls::kRingRepeat);
    r.g.open_port(kModemPort, true);
    CHECK_BYTES(r.g.read_port(kModemPort), "");
    CHECK_BYTES(r.talk(kModemPort, "AT+CLCC\r"), "\r+CLCC: 1,1,4,0,0,15555550199,145\rOK\r");
    // the calls' lines in the log, no number in them or in the trace
    bool answered = false;
    for (const auto& l : r.log) {
        CHECK(l.find("5555550") == std::string::npos && l.find("2025550123") == std::string::npos);
        answered = answered || l == "modem: call 1 (incoming, simulated): active (answered)";
    }
    CHECK(answered);
    for (const auto& [l, rep] : r.trace) CHECK(rep.find("2025550123") == std::string::npos);
    // the stop: its timer cancelled, nothing pushed after it
    r.modem->stop();
    CHECK(!r.modem->incoming_call("+15555550198"));
    CHECK(!r.modem->remote_hangup());
    sched.advance(60 * dev::kNsPerSec);
    CHECK_BYTES(r.g.read_port(kModemPort), "");
    CHECK(sched.timers.empty());
}

TEST(the_uwb_controller_on_a_console_port)
{
    Rig r;
    REQUIRE(r.ok);
    // the console port is open from its PORT_READY on (init_port_console())
    CHECK_BYTES(r.talk(kUwbPort, kUciInit), kUciReplies);
    // the same conversation one byte per write
    std::string out;
    for (char c : kUciInit) out += r.talk(kUwbPort, std::string(1, c));
    CHECK_BYTES(out, kUciReplies);
    // 64 KiB of garbage framed as MT 7 packets: nothing back, still framed
    CHECK_BYTES(r.talk(kUwbPort, std::string(253 * 259, '\xff')), "");
    CHECK_EQ(r.con.port(kUwbPort)->dropped_guest_bytes(), uint64_t{0});
    CHECK_BYTES(r.talk(kUwbPort, kUciInit), kUciReplies);
    CHECK_EQ(r.uwb->commands(), uint64_t{9});
    CHECK_EQ(r.uwb->resets(), uint64_t{3});
}

TEST(replies_wait_while_the_guest_reads_nothing)
{
    // a small port buffer: the guest's 4 receive buffers of 256 bytes and
    // 1 KiB in the port, then the endpoint's own bound
    Rig r(1024);
    REQUIRE(r.ok);
    r.g.open_port(kModemPort, true);
    const size_t commands = 6000;  // 24 KB of replies: more than the guest, port and endpoint hold
    std::string in;
    for (size_t i = 0; i < commands; i++) in += "AT\r";
    r.g.write_port(kModemPort, in);
    // the endpoint took what it could answer within its bound, and holds
    // the guest's buffer for the rest (its write waits)
    CHECK_EQ(r.g.reclaim(kModemPort), 0u);
    CHECK(r.modem->pending() > ModelEndpoint::kMaxPending);
    CHECK(r.modem->pending() <= ModelEndpoint::kMaxPending + ModelEndpoint::kPiece * 2);
    CHECK(r.modem->commands() < commands);
    // the guest reads: everything flows, in order, and its write completes
    std::string out;
    for (int round = 0; round < 1000 && out.size() < commands * 4; round++) out += r.g.read_port(kModemPort);
    CHECK_EQ(out.size(), commands * 4);
    std::string want;
    for (size_t i = 0; i < commands; i++) want += "\rOK\r";
    CHECK(out == want);
    CHECK_EQ(r.g.reclaim(kModemPort), 1u);
    CHECK_EQ(r.modem->commands(), uint64_t{commands});
    CHECK_EQ(r.modem->pending(), size_t{0});
}

TEST(the_guests_close_and_reopen)
{
    Rig r(1024);
    REQUIRE(r.ok);
    r.g.open_port(kModemPort, true);
    CHECK_BYTES(r.talk(kModemPort, "AT+CMEE=1\rAT+CF"), "\rOK\r");
    // a process that wrote half a command and many it never read, and exited
    std::string many;
    for (int i = 0; i < 6000; i++) many += "AT\r";
    r.g.write_port(kModemPort, many);
    CHECK(r.modem->pending() > 0);
    r.g.open_port(kModemPort, false);
    CHECK_EQ(r.modem->pending(), size_t{0});
    // the bytes it left are read and dropped: its buffer comes back
    CHECK_EQ(r.g.reclaim(kModemPort), 1u);
    const uint64_t before = r.modem->commands();
    // the next opener: the partial command is gone, the state stays
    r.g.open_port(kModemPort, true);
    while (!r.g.read_port(kModemPort).empty()) {
    }
    CHECK_BYTES(r.talk(kModemPort, "UN?\rAT+CMEE?\r"), "\r+CME ERROR: 4\r\r+CMEE: 1\rOK\r");
    CHECK_EQ(r.modem->commands(), before + 2);
}

TEST(stop_answers_nothing_and_logs_once)
{
    Rig r;
    REQUIRE(r.ok);
    r.g.open_port(kModemPort, true);
    CHECK_BYTES(r.talk(kModemPort, "AT+CFUN=1\rAT+FOO\r"), "\rOK\r\rERROR\r");
    CHECK_BYTES(r.talk(kUwbPort, kUciInit), kUciReplies);
    r.modem->stop();
    r.uwb->stop();
    r.modem->stop();
    REQUIRE(r.log.size() == 2u);
    CHECK(r.log[0] == "modem: 2 commands (not supported 1), radio on");
    CHECK(r.log[1] == "uwb: 3 commands (resets 1, rejected 0)");
    // the guest's bytes are still taken (its writes complete), unanswered
    r.g.write_port(kModemPort, "AT\r");
    CHECK_EQ(r.g.reclaim(kModemPort), 1u);
    CHECK_BYTES(r.g.read_port(kModemPort), "");
    CHECK_BYTES(r.talk(kUwbPort, kUciInit), "");
    CHECK_EQ(r.modem->commands(), uint64_t{2});
    CHECK_EQ(r.log.size(), 2u);
}

TEST(counts_and_stop_from_another_thread)
{
    Rig r;
    REQUIRE(r.ok);
    r.g.open_port(kModemPort, true);
    std::atomic<bool> go{false}, stopped{false};
    std::atomic<uint64_t> seen{0}, answered{0};
    // the host's thread: reads the counts while the guest talks, then
    // stops both endpoints; it starts once the guest's first exchange is
    // through (on a loaded host or under a sanitizer that exchange can
    // take longer than all of its reads; at most 10 s)
    std::thread host([&] {
        while (!go) std::this_thread::yield();
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (answered == 0 && std::chrono::steady_clock::now() < until) std::this_thread::yield();
        for (int i = 0; i < 2000; i++) {
            seen = r.modem->commands() + r.uwb->commands() + r.modem->pending() + r.uwb->reply_bytes();
            if (i % 64 == 0) std::this_thread::yield();
        }
        r.modem->stop();
        r.uwb->stop();
        stopped = true;
    });
    go = true;
    uint64_t rounds = 0;
    while (!stopped && rounds < 200000) {
        if (r.talk(kModemPort, "AT\r") == "\rOK\r") answered++;
        if (r.talk(kUwbPort, kUciInit) == kUciReplies) answered++;
        rounds++;
    }
    host.join();
    CHECK(answered > 0);
    // after the stop nothing is answered; the logs came once each
    CHECK_BYTES(r.talk(kModemPort, "AT\r"), "");
    CHECK_BYTES(r.talk(kUwbPort, kUciInit), "");
    CHECK_EQ(r.log.size(), 2u);
    CHECK(seen > 0 || answered > 0);
}
