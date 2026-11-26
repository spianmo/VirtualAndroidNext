// SPDX-License-Identifier: GPL-2.0-or-later
//
// The voice calls of the host modem (at_modem.h): the radio HAL's call
// dialogue (AOSP device/generic/goldfish hals/radio, read for the protocol
// only) on 3GPP TS 27.007's and 22.030's call model. Its own code.
//
// Calls are of two kinds by their other side:
//
//  - Simulated: an outgoing call to any number on the virtual SIM's network
//    is dialling (kDialing), then alerting (the other side rings,
//    kAlerting), then active until the guest or the host's remote hang-up
//    ends it; an incoming call comes from the host (incoming()) and rings
//    until the guest answers or rejects it, or kRingTimeout passes (the
//    caller gives up: a missed call). The other side is silent: no audio
//    reaches the guest's call.
//  - Handed to the host: an outgoing call to an emergency number (always,
//    whatever Options::outgoing_to_host says) or, with
//    Options::outgoing_to_host, to any number goes to the host (an Event
//    Dial with the call's id; the iPhone's own call): the guest's call is
//    dialling until the host's host_state() says Active (then active) or
//    Ended (then it ends; also a call the host's user did not confirm). The
//    guest's own end of such a call is an Event GuestEnded: the host's call,
//    if any, goes on (no host API ends a phone call). Without a host
//    (Options::host false) such a dial fails at once: an emergency call is
//    never simulated.
//
// Emergency numbers: the dialled address (its digits, as the HAL sends
// them) is one of kEmergencyNumbers, or the dial is the HAL's emergency
// form (ATD<address>@<categories>,#; the HAL's emergencyDial with
// emergency routing: every number Android takes for an emergency number,
// from its database, its defaults and the SIM).
//
// The AT side (the commands' arguments without "AT"):
//
//  - dial("<address>[I|G][@<categories>,#][;]", what follows ATD) answers
//    kOk (the call
//    listed as dialling) or a +CME error: kCmeNoNetwork without the
//    network (Options::network: the virtual SIM registered) for an ordinary
//    number, or without a host for one that goes to the host;
//    kCmeNotAllowed while a call is dialling, alerting or ringing, with no
//    room (kMaxCalls), or with both an active and a held call; kCmeBadNumber
//    for an address of other characters (digits, + first, * # A-D) or longer
//    than kMaxAddress. An active call is held first (the HAL holds it
//    itself before it dials).
//  - answer() (ATA), hang_up() (ATH), hold(args) (AT+CHLD=<args>) and
//    AT+VTS get no result at all: the HAL sends them without waiting for one,
//    and a result that comes later answers the HAL's next question (its
//    poll of the calls, which would then list none). ATA answers the
//    incoming call (a waiting one: the active calls held); ATH ends the
//    incoming or waiting call, else every call; CHLD 0 ends the incoming or
//    waiting call, else the held ones; 1 ends the active (and dialling,
//    alerting) calls and takes the waiting call, else the held ones; 1X ends
//    call X; 2 holds the active calls and takes the waiting call, else the
//    held ones; 2X keeps call X of the active conference and holds the
//    rest; 3 joins the held and active calls into one conference. Anything
//    else changes nothing.
//  - list() is AT+CLCC's lines: "+CLCC: <index>,<dir>,<stat>,0,<mpty>,
//    <number>,<type>" by index (1..kMaxCalls, the lowest free one for a new
//    call), the number unquoted (the HAL keeps quotes) without its '+',
//    type 145 for an international number (a leading '+'), else 129.
//
// The rest of the guest's world: the guest polls the calls after each of
// its own commands, but learns of a change it did not make (the alerting
// and the answer of a simulated call, an incoming call, the host's
// states, a caller who gives up) only from an unsolicited RING, the one
// call indication its HAL reads (it reads no +CRING, +CLIP, +CCWA or NO
// CARRIER line): every such change returns true from the call that made
// it (advance(), incoming(), remote_hangup(), host_state()) and the modem
// sends RING; a ringing call's RING also repeats every kRingRepeat.
// Times are the caller's monotonic now_ns; next_deadline() says when
// advance() has something to do.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace van::devices::modem {

class Calls {
public:
    // TS 27.007 +CLCC <stat>
    enum class State : uint8_t { Active = 0, Held = 1, Dialing = 2, Alerting = 3, Incoming = 4, Waiting = 5 };
    // The host's call of a hand-off (van/vm.h van_vm_handoff_state)
    enum class HostState : uint8_t { Dialing = 0, Active = 1, Ended = 2 };

    // What the modem tells its host, in order
    struct Event {
        enum class Kind : uint8_t {
            Dial = 0,        // a call handed to the host: the host's phone calls number
            GuestEnded = 1,  // the guest ended its side of a call handed to the host
        };
        Kind kind = Kind::Dial;
        uint32_t id = 0;
        std::string number;  // Dial: the dialled address
        bool emergency = false;
    };

    struct Options {
        bool network = false;           // ordinary calls reach a network (the virtual SIM registered)
        bool host = false;              // the host takes calls handed to it
        bool outgoing_to_host = false;  // every outgoing call goes to the host (with host)
    };

    struct Call {
        int index = 0;  // +CLCC <id>, 1..kMaxCalls
        bool incoming = false;
        State state = State::Dialing;
        bool mpty = false;
        bool to_host = false;  // handed to the host
        bool emergency = false;
        uint32_t id = 0;       // the host's (to_host), else 0
        std::string number;    // as dialled or as the host gave it
        uint64_t next_ns = 0;  // the next timed change (0: none)
    };

    static constexpr int kOk = 0;
    static constexpr int kCmeNotAllowed = 3;
    static constexpr int kCmeBadNumber = 50;  // incorrect parameters
    static constexpr int kCmeNoNetwork = 30;
    static constexpr int kMaxCalls = 7;
    static constexpr size_t kMaxAddress = 40;
    static constexpr size_t kMaxIncomingDigits = 20;
    static constexpr uint64_t kDialing = 1'000'000'000;       // a simulated call's dialling, ns
    static constexpr uint64_t kAlerting = 3'000'000'000;      // its other side's ringing
    static constexpr uint64_t kRingRepeat = 3'000'000'000;    // RING while a call rings
    static constexpr uint64_t kRingTimeout = 30'000'000'000;  // an unanswered incoming call ends
    static constexpr std::string_view kEmergencyNumbers[] = {"110", "119", "120", "122", "112",
                                                             "911", "999", "000", "08",  "118"};

    using Log = std::function<void(const std::string&)>;

    Calls() = default;
    explicit Calls(Options options) : options_(options) {}

    void set_options(Options options) { options_ = options; }
    const Options& options() const { return options_; }
    void set_outgoing_to_host(bool on) { options_.outgoing_to_host = on; }
    // A line per call change (no numbers: "call 1 (outgoing, simulated): active";
    // a dial in the HAL's emergency form "...: dialling (the HAL's emergency dial)")
    void set_log(Log log) { log_ = std::move(log); }

    // ---- the AT side (see above) ----
    int dial(std::string_view args, uint64_t now_ns);
    void answer();
    void hang_up();
    void hold(std::string_view args);
    std::vector<std::string> list() const;

    // ---- the network's and the host's side ----
    // A simulated incoming call from number ("" unknown, or + and up to
    // kMaxIncomingDigits digits): false (nothing changed) without the
    // network, with a call that rings, dials or alerts already, with no
    // room, or for a bad number; true: RING
    bool incoming(std::string_view number, uint64_t now_ns);
    // incoming() of a good number with the network would ring now: no
    // call that rings, dials or alerts, room for one more
    bool room_for_incoming() const;
    // Every simulated call's other side hangs up: true (RING) when one ended
    bool remote_hangup();
    // The host's call of hand-off id: 1 (RING) when the guest's call
    // changed, 0 when it did not, -1 for an id the guest has no call of
    // (ended, or never)
    int host_state(uint32_t id, HostState state);
    // The radio went off (AT+CFUN=0): every call ends (hand-offs: GuestEnded)
    void radio_off();
    // The time of the next timed change (0: none)
    uint64_t next_deadline() const;
    // The timed changes due at now_ns: true when RING is due (a change, or
    // a ringing call's repeat)
    bool advance(uint64_t now_ns);
    std::vector<Event> take_events();

    static bool is_emergency_number(std::string_view address);
    // The call ids handed to the host whose guest side is open
    std::vector<uint32_t> open_handoffs() const;
    const std::vector<Call>& calls() const { return calls_; }

    // Counts since construction
    struct Counts {
        uint64_t simulated = 0;  // outgoing simulated calls placed
        uint64_t handed = 0;     // calls handed to the host
        uint64_t emergency = 0;  // of them, to an emergency number
        uint64_t emergency_form = 0;  // of those, in the HAL's emergency form (ATD...@)
        uint64_t refused = 0;    // dials that failed
        uint64_t incoming = 0;   // incoming calls offered
        uint64_t answered = 0;   // of them answered
    };
    const Counts& counts() const { return counts_; }

private:
    Call* find_index(int index);
    Call* find_id(uint32_t id);
    Call* ringing();  // the incoming or waiting call
    bool any(State s) const;
    int free_index() const;
    void set_state(Call& c, State s, const char* why);
    // ends calls[i]; a hand-off's guest side: GuestEnded (by_guest)
    void end(size_t i, const char* why, bool by_guest);
    void end_where(const std::function<bool(const Call&)>& pred, const char* why, bool by_guest);
    void fix_mpty();
    void note(const Call& c, const std::string& what);

    Options options_;
    Log log_;
    std::vector<Call> calls_;  // by index
    std::vector<Event> events_;
    uint32_t next_id_ = 1;
    uint64_t ring_next_ns_ = 0;  // the next RING of a ringing call (0: none)
    Counts counts_;
};

}  // namespace van::devices::modem
