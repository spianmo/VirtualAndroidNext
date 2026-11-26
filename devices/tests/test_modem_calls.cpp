// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host modem's calls (van/devices/modem/calls.h) through the AT
// dialogue the radio HAL speaks (at_modem.h), on a clock the test turns:
// a simulated outgoing call (dialling, alerting, active), hung up from
// either side; a simulated incoming call (RING repeated, answered,
// rejected, unanswered); hold and unhold, a waiting call, a conference
// and its split; an incoming call's query beforehand (false while a call
// rings, dials or alerts, with 7 calls, without the network); calls handed
// to the host (the host's dialling, connected,
// ended and cancelled states, the guest's own end); emergency numbers
// always to the host, also with outgoing calls simulated and without a
// SIM, and never simulated without a host (the HAL's emergency dial
// counted and logged as such); the radio's off; the HAL's
// fire-and-forget commands without a result; every line one the HAL's
// parser reads; numbers left out of the trace.
#include <string>
#include <vector>

#include "check.h"
#include "van/devices/clock.h"
#include "van/devices/modem/at_modem.h"

using van::devices::modem::AtModem;
using van::devices::modem::Calls;

namespace {

constexpr uint64_t kSec = 1'000'000'000;

struct ManualClock final : van::devices::Clock {
    uint64_t t = 1000 * kSec;
    uint64_t now_ns() const override { return t; }
};

std::string esc(const std::string& s)
{
    std::string o;
    for (char c : s) {
        if (c == '\r') o += "\\r";
        else if (c == '\n') o += "\\n";
        else o += c;
    }
    return o;
}

#define CHECK_BYTES(a, b) CHECK_STR(esc(a), esc(b))

std::string feed(AtModem& m, const std::string& line)
{
    std::string out;
    const std::string bytes = line + "\r";
    m.receive(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), out);
    return out;
}

std::string advance(AtModem& m)
{
    std::string out;
    m.advance(out);
    return out;
}

// The modem of the virtual SIM, its radio on, numeric errors
struct Modem {
    ManualClock clock;
    AtModem m;
    explicit Modem(bool sim = true, bool host = false, bool outgoing_to_host = false)
        : m(AtModem::Options{sim, host, outgoing_to_host})
    {
        m.set_clock(&clock);
        feed(m, "AT+CMEE=1");
        feed(m, "AT+CFUN=1");
    }
    std::string clcc() { return feed(m, "AT+CLCC"); }
    void at(uint64_t s) { clock.t = 1000 * kSec + s; }
};

const std::string kRing = "\rRING\r";

// Every line of the modem's output is one the HAL's reader takes (RING,
// OK, +CME ERROR, +CLCC)
bool hal_lines(const std::string& r)
{
    for (size_t b = 0; b < r.size();) {
        size_t e = r.find('\r', b);
        if (e == std::string::npos) return false;  // a line without its CR
        const std::string l = r.substr(b, e - b);
        if (!l.empty() && l != "RING" && l != "OK" && l.rfind("+CME ERROR: ", 0) != 0 && l.rfind("+CLCC: ", 0) != 0)
            return false;
        b = e + 1;
    }
    return true;
}

}  // namespace

TEST(a_simulated_outgoing_call_dials_alerts_and_is_active)
{
    Modem x;
    x.at(0);
    CHECK_BYTES(feed(x.m, "ATD+12025550123;"), "\rOK\r");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,2,0,0,12025550123,145\rOK\r");
    CHECK_EQ(x.m.next_deadline(), x.clock.t + Calls::kDialing);
    // nothing before the deadline
    x.clock.t += Calls::kDialing - 1;
    CHECK_BYTES(advance(x.m), "");
    // the other side rings: RING, the guest polls
    x.clock.t += 1;
    CHECK_BYTES(advance(x.m), kRing);
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,3,0,0,12025550123,145\rOK\r");
    CHECK_EQ(x.m.next_deadline(), x.clock.t + Calls::kAlerting);
    // and answers
    x.clock.t += Calls::kAlerting;
    CHECK_BYTES(advance(x.m), kRing);
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,0,12025550123,145\rOK\r");
    CHECK_EQ(x.m.next_deadline(), uint64_t{0});
    // it stays active; mute and DTMF as the HAL sends them
    x.clock.t += 600 * kSec;
    CHECK_BYTES(advance(x.m), "");
    CHECK_BYTES(feed(x.m, "AT+CMUT=1"), "\rOK\r");
    CHECK_BYTES(feed(x.m, "AT+VTS=5"), "");
    // the guest hangs up (its hangup(): AT+CHLD=1<index>), no result
    CHECK_BYTES(feed(x.m, "AT+CHLD=11"), "");
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK_EQ(x.m.calls().counts().simulated, uint64_t{1});
    CHECK(x.m.take_call_events().empty());
}

TEST(a_simulated_call_ended_by_the_other_side_and_while_dialling)
{
    Modem x;
    CHECK_BYTES(feed(x.m, "ATD5555550123;"), "\rOK\r");
    x.clock.t += Calls::kDialing;
    advance(x.m);
    x.clock.t += Calls::kAlerting;
    advance(x.m);
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,0,5555550123,129\rOK\r");
    std::string out;
    CHECK(x.m.remote_hangup(out));
    CHECK_BYTES(out, kRing);
    CHECK_BYTES(x.clcc(), "\rOK\r");
    out.clear();
    CHECK(!x.m.remote_hangup(out));
    CHECK_BYTES(out, "");
    // hung up by the guest while dialling and while alerting
    CHECK_BYTES(feed(x.m, "ATD5555550123;"), "\rOK\r");
    CHECK_BYTES(feed(x.m, "AT+CHLD=11"), "");
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK_EQ(x.m.next_deadline(), uint64_t{0});
    CHECK_BYTES(feed(x.m, "ATD5555550123;"), "\rOK\r");
    x.clock.t += Calls::kDialing;
    CHECK_BYTES(advance(x.m), kRing);
    CHECK_BYTES(feed(x.m, "ATH"), "");
    CHECK_BYTES(x.clcc(), "\rOK\r");
    // a dial while one is set up waits (+CME ERROR: 3); bad addresses
    CHECK_BYTES(feed(x.m, "ATD5555550123;"), "\rOK\r");
    CHECK_BYTES(feed(x.m, "ATD5555550124;"), "\r+CME ERROR: 3\r");
    CHECK_BYTES(feed(x.m, "ATD;"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(x.m, "ATD555,1;"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(x.m, "ATD5+55;"), "\r+CME ERROR: 50\r");
    CHECK_BYTES(feed(x.m, "ATD" + std::string(41, '5') + ";"), "\r+CME ERROR: 50\r");
}

TEST(a_simulated_incoming_call_rings_and_is_answered_and_ended)
{
    Modem x;
    std::string out;
    CHECK(x.m.incoming_call("+15555550199", out));
    CHECK_BYTES(out, kRing);
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,1,4,0,0,15555550199,145\rOK\r");
    // RING every kRingRepeat while it rings
    x.clock.t += Calls::kRingRepeat;
    CHECK_BYTES(advance(x.m), kRing);
    x.clock.t += Calls::kRingRepeat - 1;
    CHECK_BYTES(advance(x.m), "");
    x.clock.t += 1;
    CHECK_BYTES(advance(x.m), kRing);
    // a second incoming call, or a dial, while it rings: refused
    out.clear();
    CHECK(!x.m.incoming_call("+15555550198", out));
    CHECK_BYTES(feed(x.m, "ATD5555550123;"), "\r+CME ERROR: 3\r");
    // answered (ATA, no result): active, no more RING
    CHECK_BYTES(feed(x.m, "ATA"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,1,0,0,0,15555550199,145\rOK\r");
    x.clock.t += 60 * kSec;
    CHECK_BYTES(advance(x.m), "");
    CHECK_EQ(x.m.next_deadline(), uint64_t{0});
    // the guest ends it (hangupForegroundResumeBackground: AT+CHLD=1)
    CHECK_BYTES(feed(x.m, "AT+CHLD=1"), "");
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK_EQ(x.m.calls().counts().incoming, uint64_t{1});
    CHECK_EQ(x.m.calls().counts().answered, uint64_t{1});
}

TEST(an_incoming_call_rejected_unanswered_or_refused)
{
    Modem x;
    std::string out;
    // rejected: a ringing call's hangup (AT+CHLD=0), or rejectCall (ATH)
    CHECK(x.m.incoming_call("5555550199", out));
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,1,4,0,0,5555550199,129\rOK\r");
    CHECK_BYTES(feed(x.m, "AT+CHLD=0"), "");
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK(x.m.incoming_call("", out));  // an unknown caller
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,1,4,0,0,,129\rOK\r");
    CHECK_BYTES(feed(x.m, "ATH"), "");
    CHECK_BYTES(x.clcc(), "\rOK\r");
    // unanswered: the caller gives up after kRingTimeout (RING: the guest
    // polls and finds it gone, a missed call)
    out.clear();
    const uint64_t t0 = x.clock.t;
    CHECK(x.m.incoming_call("+15555550199", out));
    for (uint64_t i = 1; i * Calls::kRingRepeat < Calls::kRingTimeout; i++) {
        x.clock.t = t0 + i * Calls::kRingRepeat;
        CHECK_BYTES(advance(x.m), kRing);
        CHECK_BYTES(x.clcc(), "\r+CLCC: 1,1,4,0,0,15555550199,145\rOK\r");
    }
    x.clock.t = t0 + Calls::kRingTimeout;
    CHECK_BYTES(advance(x.m), kRing);
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK_EQ(x.m.next_deadline(), uint64_t{0});
    // refused: bad numbers, the radio off, no SIM
    out.clear();
    CHECK(!x.m.incoming_call("+", out));
    CHECK(!x.m.incoming_call("12ab", out));
    CHECK(!x.m.incoming_call(std::string(21, '1'), out));
    CHECK(x.m.incoming_call(std::string(20, '1'), out));
    feed(x.m, "ATH");
    feed(x.m, "AT+CFUN=0");
    out.clear();
    CHECK(!x.m.incoming_call("+15555550199", out));
    CHECK_BYTES(out, "");
    Modem none(false);
    CHECK(!none.m.incoming_call("+15555550199", out));
    CHECK_BYTES(out, "");
}

// can_take_incoming_call() says beforehand what incoming_call() of a good
// number does: false while a call rings, dials or alerts, with 7 calls,
// with the radio off or without the SIM; true beside an active or a held
// call (a waiting call)
TEST(the_incoming_calls_query_matches_the_call)
{
    Modem x(true, true, false);
    std::string out;
    auto agree = [&](bool want) {
        CHECK_EQ(x.m.can_take_incoming_call(), want);
        out.clear();
        const bool rang = x.m.incoming_call("+15555550198", out);
        CHECK_EQ(rang, want);
        if (rang) feed(x.m, "AT+CHLD=0");  // rejected again
    };
    agree(true);
    feed(x.m, "ATD5555550101;");  // dialling
    agree(false);
    x.clock.t += Calls::kDialing;
    advance(x.m);  // alerting
    agree(false);
    x.clock.t += Calls::kAlerting;
    advance(x.m);  // active: a waiting call fits
    agree(true);
    CHECK(x.m.incoming_call("+15555550197", out));  // ringing
    agree(false);
    feed(x.m, "AT+CHLD=0");
    feed(x.m, "ATH");
    // 7 calls (the host's, each connected: none dials)
    for (int i = 0; i < Calls::kMaxCalls; i++) {
        CHECK_BYTES(feed(x.m, "ATD112;"), "\rOK\r");
        for (const auto& e : x.m.take_call_events()) x.m.handoff_state(e.id, Calls::HostState::Active, out);
    }
    CHECK_EQ(x.m.calls().calls().size(), size_t{Calls::kMaxCalls});
    agree(false);
    feed(x.m, "ATH");
    agree(true);
    feed(x.m, "AT+CFUN=0");
    agree(false);
    Modem none(false);
    CHECK(!none.m.can_take_incoming_call());
}

TEST(hold_unhold_a_waiting_call_a_conference_and_its_split)
{
    Modem x;
    std::string out;
    // call 1 active (simulated, outgoing)
    feed(x.m, "ATD5555550101;");
    x.clock.t += Calls::kDialing;
    advance(x.m);
    x.clock.t += Calls::kAlerting;
    advance(x.m);
    // hold and unhold (switchWaitingOrHoldingAndActive: AT+CHLD=2)
    CHECK_BYTES(feed(x.m, "AT+CHLD=2"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,1,0,0,5555550101,129\rOK\r");
    CHECK_BYTES(feed(x.m, "AT+CHLD=2"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,0,5555550101,129\rOK\r");
    // a waiting call (call 2), taken with AT+CHLD=2: call 1 held
    CHECK(x.m.incoming_call("5555550102", out));
    CHECK_BYTES(out, kRing);
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,0,5555550101,129\r+CLCC: 2,1,5,0,0,5555550102,129\rOK\r");
    CHECK_BYTES(feed(x.m, "AT+CHLD=2"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,1,0,0,5555550101,129\r+CLCC: 2,1,0,0,0,5555550102,129\rOK\r");
    // swap, and back
    CHECK_BYTES(feed(x.m, "AT+CHLD=2"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,0,5555550101,129\r+CLCC: 2,1,1,0,0,5555550102,129\rOK\r");
    // a dial with one active and one held: refused
    CHECK_BYTES(feed(x.m, "ATD5555550103;"), "\r+CME ERROR: 3\r");
    // the conference (AT+CHLD=3), then call 2 split off (AT+CHLD=22)
    CHECK_BYTES(feed(x.m, "AT+CHLD=3"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,1,5555550101,129\r+CLCC: 2,1,0,0,1,5555550102,129\rOK\r");
    CHECK_BYTES(feed(x.m, "AT+CHLD=22"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,1,0,0,5555550101,129\r+CLCC: 2,1,0,0,0,5555550102,129\rOK\r");
    // the active call ended and the held one resumed (AT+CHLD=1)
    CHECK_BYTES(feed(x.m, "AT+CHLD=1"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,0,5555550101,129\rOK\r");
    // a dial with the call active: the active call held first
    CHECK_BYTES(feed(x.m, "ATD5555550103;"), "\rOK\r");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,1,0,0,5555550101,129\r+CLCC: 2,0,2,0,0,5555550103,129\rOK\r");
    // the held calls ended (AT+CHLD=0 without a waiting call)
    CHECK_BYTES(feed(x.m, "AT+CHLD=0"), "");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 2,0,2,0,0,5555550103,129\rOK\r");
    // anything else changes nothing
    for (const char* c : {"AT+CHLD=4", "AT+CHLD=9", "AT+CHLD=1x", "AT+CHLD=18", "AT+CHLD", "AT+CHLD=03"})
        CHECK_BYTES(feed(x.m, c), "");
    CHECK_BYTES(feed(x.m, "AT+CHLD=?"), "\rOK\r");
    CHECK_BYTES(x.clcc(), "\r+CLCC: 2,0,2,0,0,5555550103,129\rOK\r");
}

TEST(a_call_handed_to_the_host_follows_the_hosts_states)
{
    Modem x(true, true, true);
    CHECK_BYTES(feed(x.m, "ATD+12025550123;"), "\rOK\r");
    std::vector<Calls::Event> ev = x.m.take_call_events();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == Calls::Event::Kind::Dial);
    CHECK_EQ(ev[0].id, uint32_t{1});
    CHECK_STR(ev[0].number, std::string("+12025550123"));
    CHECK(!ev[0].emergency);
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,2,0,0,12025550123,145\rOK\r");
    // no timed change: dialling until the host says
    CHECK_EQ(x.m.next_deadline(), uint64_t{0});
    x.clock.t += 600 * kSec;
    CHECK_BYTES(advance(x.m), "");
    std::string out;
    CHECK_EQ(x.m.handoff_state(1, Calls::HostState::Dialing, out), 0);
    CHECK_BYTES(out, "");
    CHECK_EQ(x.m.handoff_state(1, Calls::HostState::Active, out), 1);
    CHECK_BYTES(out, kRing);
    CHECK_BYTES(x.clcc(), "\r+CLCC: 1,0,0,0,0,12025550123,145\rOK\r");
    out.clear();
    CHECK_EQ(x.m.handoff_state(1, Calls::HostState::Active, out), 0);
    CHECK_EQ(x.m.handoff_state(2, Calls::HostState::Active, out), -1);
    CHECK_BYTES(out, "");
    // the guest hangs up its side: GuestEnded (the host's call goes on)
    CHECK_BYTES(feed(x.m, "AT+CHLD=11"), "");
    ev = x.m.take_call_events();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == Calls::Event::Kind::GuestEnded);
    CHECK_EQ(ev[0].id, uint32_t{1});
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK_EQ(x.m.handoff_state(1, Calls::HostState::Ended, out), -1);
    // the host's call ends first: RING, gone, no GuestEnded
    CHECK_BYTES(feed(x.m, "ATD+12025550123;"), "\rOK\r");
    ev = x.m.take_call_events();
    REQUIRE(ev.size() == 1);
    CHECK_EQ(ev[0].id, uint32_t{2});
    CHECK_EQ(x.m.handoff_state(2, Calls::HostState::Active, out), 1);
    out.clear();
    CHECK_EQ(x.m.handoff_state(2, Calls::HostState::Ended, out), 1);
    CHECK_BYTES(out, kRing);
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK(x.m.take_call_events().empty());
    CHECK_EQ(x.m.calls().counts().handed, uint64_t{2});
    CHECK_EQ(x.m.calls().counts().simulated, uint64_t{0});
}

TEST(a_handoff_the_user_cancels_ends_in_the_guest)
{
    // the host's user cancels iOS's prompt: the host says Ended while the
    // guest's call dials; the guest's poll (after the RING) finds none
    Modem x(true, true, true);
    CHECK_BYTES(feed(x.m, "ATD+12025550123;"), "\rOK\r");
    const auto ev = x.m.take_call_events();
    REQUIRE(ev.size() == 1);
    std::string out;
    CHECK_EQ(x.m.handoff_state(ev[0].id, Calls::HostState::Ended, out), 1);
    CHECK_BYTES(out, kRing);
    CHECK_BYTES(x.clcc(), "\rOK\r");
    CHECK(x.m.take_call_events().empty());
    CHECK(x.m.calls().open_handoffs().empty());
    // with the outgoing calls simulated again (a live change), a dial is
    // simulated
    x.m.set_outgoing_to_host(false);
    CHECK_BYTES(feed(x.m, "ATD+12025550123;"), "\rOK\r");
    CHECK(x.m.take_call_events().empty());
    CHECK_EQ(x.m.next_deadline(), x.clock.t + Calls::kDialing);
}

TEST(emergency_numbers_always_go_to_the_host)
{
    // the outgoing calls simulated: every emergency number, as dialled or in
    // the HAL's emergency form, goes to the host
    Modem x(true, true, false);
    uint32_t id = 0;
    for (std::string_view n : Calls::kEmergencyNumbers) {
        for (const std::string& form : {std::string(n) + ";", std::string(n) + "@,#;", std::string(n) + "@3,#i;"}) {
            CHECK_BYTES(feed(x.m, "ATD" + form), "\rOK\r");
            const auto ev = x.m.take_call_events();
            REQUIRE(ev.size() == 1);
            CHECK(ev[0].kind == Calls::Event::Kind::Dial);
            CHECK(ev[0].emergency);
            CHECK_STR(ev[0].number, std::string(n));
            CHECK_EQ(ev[0].id, ++id);
            CHECK_EQ(x.m.next_deadline(), uint64_t{0});  // never simulated
            CHECK_BYTES(feed(x.m, "ATH"), "");
            CHECK_EQ(x.m.take_call_events().size(), size_t{1});
        }
    }
    // Android's own emergency number (any, in the emergency form) too
    CHECK_BYTES(feed(x.m, "ATD12345@,#;"), "\rOK\r");
    auto ev = x.m.take_call_events();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].emergency);
    CHECK_STR(ev[0].number, std::string("12345"));
    // and while another call is being set up
    CHECK_BYTES(feed(x.m, "ATD110;"), "\rOK\r");
    CHECK_EQ(x.m.take_call_events().size(), size_t{1});
    feed(x.m, "ATH");
    x.m.take_call_events();
    // not emergency: 1100, +110, 0110, 911 with a prefix: simulated
    for (const char* n : {"1100", "+110", "0110", "*31#911", "11"}) {
        CHECK_BYTES(feed(x.m, std::string("ATD") + n + ";"), "\rOK\r");
        CHECK(x.m.take_call_events().empty());
        feed(x.m, "ATH");
    }
    CHECK_EQ(x.m.calls().counts().emergency, uint64_t{3 * std::size(Calls::kEmergencyNumbers) + 2});
    // of them in the HAL's emergency form: two of each listed number, 12345
    CHECK_EQ(x.m.calls().counts().emergency_form, uint64_t{2 * std::size(Calls::kEmergencyNumbers) + 1});
}

// The call log tells the HAL's emergency dial from a dial of a listed
// number (no number in either)
TEST(the_log_tells_the_hals_emergency_dial)
{
    Modem x(true, true, false);
    std::vector<std::string> lines;
    x.m.set_call_log([&](const std::string& l) { lines.push_back(l); });
    CHECK_BYTES(feed(x.m, "ATD112;"), "\rOK\r");
    CHECK_BYTES(feed(x.m, "ATD112@,#;"), "\rOK\r");
    REQUIRE(lines.size() == 2);
    CHECK_STR(lines[0], std::string("call 1 (outgoing, to the host, emergency): dialling"));
    CHECK_STR(lines[1], std::string("call 2 (outgoing, to the host, emergency): dialling (the HAL's emergency dial)"));
    CHECK_EQ(x.m.calls().counts().emergency, uint64_t{2});
    CHECK_EQ(x.m.calls().counts().emergency_form, uint64_t{1});
}

TEST(emergency_numbers_without_a_sim_and_without_a_host)
{
    // no SIM: an ordinary dial has no network; an emergency one goes to the host
    Modem nosim(false, true, false);
    CHECK_BYTES(feed(nosim.m, "ATD+12025550123;"), "\r+CME ERROR: 30\r");
    CHECK_BYTES(feed(nosim.m, "ATD112@,#;"), "\rOK\r");
    auto ev = nosim.m.take_call_events();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].emergency);
    CHECK_BYTES(nosim.clcc(), "\r+CLCC: 1,0,2,0,0,112,129\rOK\r");
    std::string out;
    CHECK_EQ(nosim.m.handoff_state(ev[0].id, Calls::HostState::Active, out), 1);
    CHECK_BYTES(nosim.clcc(), "\r+CLCC: 1,0,0,0,0,112,129\rOK\r");
    CHECK_EQ(nosim.m.handoff_state(ev[0].id, Calls::HostState::Ended, out), 1);
    CHECK_BYTES(nosim.clcc(), "\rOK\r");
    // no host: an emergency dial fails at once and is never listed
    // (never simulated), with the SIM or without
    for (bool sim : {true, false}) {
        Modem x(sim, false, false);
        for (const char* d : {"ATD112;", "ATD911@,#;", "ATD110;", "ATD120;"}) {
            CHECK_BYTES(feed(x.m, d), "\r+CME ERROR: 30\r");
            CHECK_BYTES(x.clcc(), "\rOK\r");
            CHECK_EQ(x.m.next_deadline(), uint64_t{0});
        }
        CHECK(x.m.take_call_events().empty());
    }
}

TEST(the_radio_off_ends_every_call)
{
    Modem x(true, true, false);
    std::string out;
    feed(x.m, "ATD5555550101;");
    x.clock.t += Calls::kDialing;
    advance(x.m);
    x.clock.t += Calls::kAlerting;
    advance(x.m);
    feed(x.m, "ATD112;");
    CHECK_EQ(x.m.take_call_events().size(), size_t{1});
    CHECK_BYTES(feed(x.m, "AT+CFUN=4"), "\rOK\r");
    CHECK_BYTES(x.clcc(), "\rOK\r");
    const auto ev = x.m.take_call_events();
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == Calls::Event::Kind::GuestEnded);
    // with the radio off a dial has no network but an emergency one
    CHECK_BYTES(feed(x.m, "ATD5555550101;"), "\r+CME ERROR: 30\r");
    CHECK_BYTES(feed(x.m, "ATD911;"), "\rOK\r");
}

TEST(seven_calls_at_most)
{
    Calls c(Calls::Options{true, true, false});
    for (int i = 0; i < Calls::kMaxCalls; i++) CHECK_EQ(c.dial("112;", 0), Calls::kOk);
    CHECK_EQ(c.dial("112;", 0), Calls::kCmeNotAllowed);
    CHECK(!c.incoming("5555550101", 0));
    CHECK_EQ(c.list().size(), size_t{Calls::kMaxCalls});
    CHECK_EQ(c.counts().refused, uint64_t{1});
}

TEST(every_line_is_the_hals_and_the_trace_has_no_number)
{
    Modem x(true, true, false);
    std::vector<std::pair<std::string, std::string>> seen;
    x.m.set_trace([&](std::string_view line, std::string_view reply) { seen.emplace_back(line, reply); });
    std::string all;
    all += feed(x.m, "ATD+12025550123;");
    all += x.clcc();
    std::string out;
    x.m.incoming_call("+15555550199", out);
    all += out;
    x.clock.t += Calls::kDialing;
    all += advance(x.m);
    all += x.clcc();
    all += feed(x.m, "ATD911;");
    all += x.clcc();
    CHECK(hal_lines(all));
    for (const auto& [l, r] : seen) {
        CHECK(l.find("2025550123") == std::string::npos && r.find("2025550123") == std::string::npos);
        CHECK(r.find("5555550199") == std::string::npos);
    }
    bool redacted = false;
    for (const auto& [l, r] : seen) redacted = redacted || r.find("+CLCC: 1,0,2,0,0,<number>,145") != std::string::npos;
    CHECK(redacted);
    // the call log names no number either
    Calls c(Calls::Options{true, true, false});
    std::vector<std::string> log;
    c.set_log([&](const std::string& l) { log.push_back(l); });
    c.dial("+12025550123;", 0);
    c.dial("112;", 0);
    c.advance(Calls::kDialing);
    c.hang_up();
    REQUIRE(!log.empty());
    for (const auto& l : log) CHECK(l.find("2025550123") == std::string::npos && l.find("112") == std::string::npos);
    CHECK_STR(log[0], std::string("call 1 (outgoing, simulated): dialling"));
}
