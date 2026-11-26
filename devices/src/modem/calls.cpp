// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/modem/calls.h"

#include <algorithm>
#include <cctype>

namespace van::devices::modem {

namespace {

const char* state_name(Calls::State s)
{
    switch (s) {
    case Calls::State::Active:
        return "active";
    case Calls::State::Held:
        return "held";
    case Calls::State::Dialing:
        return "dialling";
    case Calls::State::Alerting:
        return "alerting";
    case Calls::State::Incoming:
        return "incoming";
    case Calls::State::Waiting:
        return "waiting";
    }
    return "?";
}

bool ringing_state(Calls::State s) { return s == Calls::State::Incoming || s == Calls::State::Waiting; }

// A dialled address: digits, '+' first only, * # A-D
bool valid_address(std::string_view a)
{
    if (a.empty() || a.size() > Calls::kMaxAddress) return false;
    for (size_t i = 0; i < a.size(); i++) {
        const char c = a[i];
        if (c == '+') {
            if (i != 0 || a.size() == 1) return false;
        } else if (!std::isdigit(static_cast<unsigned char>(c)) && c != '*' && c != '#' && !(c >= 'A' && c <= 'D')) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool Calls::is_emergency_number(std::string_view address)
{
    for (std::string_view n : kEmergencyNumbers)
        if (address == n) return true;
    return false;
}

Calls::Call* Calls::find_index(int index)
{
    for (Call& c : calls_)
        if (c.index == index) return &c;
    return nullptr;
}

Calls::Call* Calls::find_id(uint32_t id)
{
    if (id == 0) return nullptr;
    for (Call& c : calls_)
        if (c.to_host && c.id == id) return &c;
    return nullptr;
}

Calls::Call* Calls::ringing()
{
    for (Call& c : calls_)
        if (ringing_state(c.state)) return &c;
    return nullptr;
}

bool Calls::any(State s) const
{
    return std::any_of(calls_.begin(), calls_.end(), [s](const Call& c) { return c.state == s; });
}

int Calls::free_index() const
{
    for (int i = 1; i <= kMaxCalls; i++) {
        if (std::none_of(calls_.begin(), calls_.end(), [i](const Call& c) { return c.index == i; })) return i;
    }
    return 0;
}

void Calls::note(const Call& c, const std::string& what)
{
    if (!log_) return;
    std::string kind = c.incoming ? "incoming" : "outgoing";
    kind += c.to_host ? ", to the host" : ", simulated";
    if (c.emergency) kind += ", emergency";
    log_("call " + std::to_string(c.index) + " (" + kind + "): " + what);
}

void Calls::set_state(Call& c, State s, const char* why)
{
    if (c.state == s) return;
    c.state = s;
    std::string what = state_name(s);
    if (why && *why) what += std::string(" (") + why + ")";
    note(c, what);
}

void Calls::end(size_t i, const char* why, bool by_guest)
{
    if (i >= calls_.size()) return;
    const Call c = calls_[i];
    calls_.erase(calls_.begin() + static_cast<std::ptrdiff_t>(i));
    note(c, std::string("ended (") + why + ")");
    if (c.to_host && by_guest) {
        Event e;
        e.kind = Event::Kind::GuestEnded;
        e.id = c.id;
        e.emergency = c.emergency;
        events_.push_back(std::move(e));
    }
    if (!ringing()) ring_next_ns_ = 0;
}

void Calls::end_where(const std::function<bool(const Call&)>& pred, const char* why, bool by_guest)
{
    for (size_t i = calls_.size(); i-- > 0;) {
        if (pred(calls_[i])) end(i, why, by_guest);
    }
    fix_mpty();
}

// A conference of fewer than two calls (of one state) is none
void Calls::fix_mpty()
{
    for (State s : {State::Active, State::Held}) {
        const auto n = std::count_if(calls_.begin(), calls_.end(),
                                     [s](const Call& c) { return c.state == s && c.mpty; });
        if (n < 2) {
            for (Call& c : calls_)
                if (c.state == s) c.mpty = false;
        }
    }
    for (Call& c : calls_)
        if (c.state != State::Active && c.state != State::Held) c.mpty = false;
}

int Calls::dial(std::string_view args, uint64_t now_ns)
{
    std::string_view a = args;
    if (!a.empty() && a.back() == ';') a.remove_suffix(1);  // a voice call
    // the HAL's emergency form: <address>@<categories>,#[I|i]
    bool emergency = false;
    const size_t at = a.find('@');
    const bool form = at != std::string_view::npos;
    if (form) {
        emergency = true;
        a = a.substr(0, at);
    } else {
        // CLIR (I invocation, i suppression) and CUG (G) modifiers
        while (!a.empty() && (a.back() == 'I' || a.back() == 'i' || a.back() == 'G' || a.back() == 'g'))
            a.remove_suffix(1);
    }
    if (!valid_address(a)) {
        counts_.refused++;
        if (log_) log_("a dial refused: not a number");
        return kCmeBadNumber;
    }
    emergency = emergency || is_emergency_number(a);
    const bool to_host = emergency || options_.outgoing_to_host;
    if (!emergency && !options_.network) {
        counts_.refused++;
        if (log_) log_("a dial refused: no network");
        return kCmeNoNetwork;
    }
    if (to_host && !options_.host) {
        counts_.refused++;
        if (log_) log_(emergency ? "an emergency dial refused: no host to take it (never simulated)"
                                 : "a dial refused: no host to take it");
        return kCmeNoNetwork;
    }
    // an emergency call is placed whatever else is going on (the active
    // calls held); another waits for the call being set up or ringing
    const bool active = any(State::Active), held = any(State::Held);
    if (!emergency && (any(State::Dialing) || any(State::Alerting) || ringing() || (active && held))) {
        counts_.refused++;
        if (log_) log_("a dial refused: another call is being set up, rings, or is active with one held");
        return kCmeNotAllowed;
    }
    const int index = free_index();
    if (index == 0) {
        counts_.refused++;
        if (log_) log_("a dial refused: no room for another call");
        return kCmeNotAllowed;
    }
    for (Call& c : calls_)
        if (c.state == State::Active) set_state(c, State::Held, "a new call");
    Call c;
    c.index = index;
    c.incoming = false;
    c.state = State::Dialing;
    c.to_host = to_host;
    c.emergency = emergency;
    c.number = std::string(a);
    if (to_host) {
        c.id = next_id_++;
        if (next_id_ == 0) next_id_ = 1;
        counts_.handed++;
        if (emergency) counts_.emergency++;
        if (form) counts_.emergency_form++;
        Event e;
        e.kind = Event::Kind::Dial;
        e.id = c.id;
        e.number = c.number;
        e.emergency = emergency;
        events_.push_back(std::move(e));
    } else {
        c.next_ns = now_ns + kDialing;
        counts_.simulated++;
    }
    note(c, form ? "dialling (the HAL's emergency dial)" : "dialling");
    calls_.push_back(std::move(c));
    std::sort(calls_.begin(), calls_.end(), [](const Call& x, const Call& y) { return x.index < y.index; });
    fix_mpty();
    return kOk;
}

void Calls::answer()
{
    Call* r = ringing();
    if (!r) return;
    if (r->state == State::Waiting) {
        if (any(State::Active) && any(State::Held)) return;  // no room to hold the active calls
        for (Call& c : calls_)
            if (c.state == State::Active) set_state(c, State::Held, "the waiting call answered");
    }
    r = ringing();
    set_state(*r, State::Active, "answered");
    r->next_ns = 0;
    counts_.answered++;
    if (!ringing()) ring_next_ns_ = 0;
    fix_mpty();
}

void Calls::hang_up()
{
    // ATH: the incoming or waiting call rejected, else every call ended
    for (size_t i = 0; i < calls_.size(); i++) {
        if (ringing_state(calls_[i].state)) {
            end(i, "rejected", true);
            fix_mpty();
            return;
        }
    }
    end_where([](const Call&) { return true; }, "the guest hung up", true);
}

void Calls::hold(std::string_view args)
{
    if (args.empty() || !std::isdigit(static_cast<unsigned char>(args[0]))) return;
    const int op = args[0] - '0';
    int x = 0;
    if (args.size() > 1) {
        for (char ch : args.substr(1)) {
            if (!std::isdigit(static_cast<unsigned char>(ch))) return;
            x = x * 10 + (ch - '0');
            if (x > kMaxCalls) return;
        }
        if (x == 0) return;
    }
    const auto is = [](State s) { return [s](const Call& c) { return c.state == s; }; };
    switch (op) {
    case 0:
        if (x) return;
        // the incoming or waiting call rejected (UDUB), else the held calls ended
        if (ringing()) {
            end_where([](const Call& c) { return ringing_state(c.state); }, "rejected", true);
        } else {
            end_where(is(State::Held), "the guest hung up the held calls", true);
        }
        return;
    case 1:
        if (x) {
            // call X ended, whatever its state
            end_where([x](const Call& c) { return c.index == x; }, "the guest hung up", true);
            return;
        }
        // the active calls (and one being set up) ended; the waiting call
        // taken, else the held ones
        end_where(
            [](const Call& c) {
                return c.state == State::Active || c.state == State::Dialing || c.state == State::Alerting;
            },
            "the guest hung up", true);
        if (Call* r = ringing()) {
            set_state(*r, State::Active, "answered");
            r->next_ns = 0;
            counts_.answered++;
            ring_next_ns_ = 0;
        } else {
            for (Call& c : calls_)
                if (c.state == State::Held) set_state(c, State::Active, "resumed");
        }
        fix_mpty();
        return;
    case 2:
        if (x) {
            // split: call X of the active conference kept, the rest held
            Call* k = find_index(x);
            if (!k || k->state != State::Active || !k->mpty || any(State::Held)) return;
            for (Call& c : calls_) {
                if (c.state == State::Active && c.index != x) set_state(c, State::Held, "split from the conference");
            }
            k->mpty = false;
            fix_mpty();
            return;
        }
        if (Call* r = ringing()) {
            // the active calls held, the waiting call taken
            if (any(State::Active) && any(State::Held)) return;
            for (Call& c : calls_)
                if (c.state == State::Active) set_state(c, State::Held, "the waiting call answered");
            r = ringing();
            set_state(*r, State::Active, "answered");
            r->next_ns = 0;
            counts_.answered++;
            ring_next_ns_ = 0;
        } else {
            // swap the active and the held calls
            if (any(State::Dialing) || any(State::Alerting)) return;
            for (Call& c : calls_) {
                if (c.state == State::Active) {
                    set_state(c, State::Held, "held");
                } else if (c.state == State::Held) {
                    set_state(c, State::Active, "resumed");
                }
            }
        }
        fix_mpty();
        return;
    case 3:
        // the held and the active calls in one conference
        if (x || !any(State::Active) || !any(State::Held)) return;
        for (Call& c : calls_) {
            if (c.state == State::Held) set_state(c, State::Active, "joined the conference");
            if (c.state == State::Active) c.mpty = true;
        }
        if (log_) log_("a conference of " + std::to_string(std::count_if(calls_.begin(), calls_.end(), is(State::Active))) +
                       " calls");
        fix_mpty();
        return;
    default:
        return;  // 4 (explicit call transfer) and the rest: not supported
    }
}

std::vector<std::string> Calls::list() const
{
    std::vector<std::string> out;
    for (const Call& c : calls_) {
        const bool intl = !c.number.empty() && c.number[0] == '+';
        const std::string number = intl ? c.number.substr(1) : c.number;
        out.push_back("+CLCC: " + std::to_string(c.index) + "," + (c.incoming ? "1" : "0") + "," +
                      std::to_string(static_cast<int>(c.state)) + ",0," + (c.mpty ? "1" : "0") + "," + number + "," +
                      (intl ? "145" : "129"));
    }
    return out;
}

bool Calls::incoming(std::string_view number, uint64_t now_ns)
{
    if (!options_.network) return false;
    std::string_view digits = number;
    if (!digits.empty() && digits[0] == '+') {
        digits.remove_prefix(1);
        if (digits.empty()) return false;
    }
    if (digits.size() > kMaxIncomingDigits) return false;
    for (char ch : digits)
        if (!std::isdigit(static_cast<unsigned char>(ch))) return false;
    if (!room_for_incoming()) return false;
    const int index = free_index();
    Call c;
    c.index = index;
    c.incoming = true;
    c.state = calls_.empty() ? State::Incoming : State::Waiting;
    c.number = std::string(number);
    c.next_ns = now_ns + kRingTimeout;
    counts_.incoming++;
    note(c, state_name(c.state));
    calls_.push_back(std::move(c));
    std::sort(calls_.begin(), calls_.end(), [](const Call& x, const Call& y) { return x.index < y.index; });
    ring_next_ns_ = now_ns + kRingRepeat;
    return true;
}

bool Calls::room_for_incoming() const
{
    return !any(State::Incoming) && !any(State::Waiting) && !any(State::Dialing) && !any(State::Alerting) &&
           free_index() != 0;
}

bool Calls::remote_hangup()
{
    const size_t before = calls_.size();
    end_where([](const Call& c) { return !c.to_host; }, "the other side hung up", false);
    return calls_.size() != before;
}

int Calls::host_state(uint32_t id, HostState state)
{
    Call* c = find_id(id);
    if (!c) return -1;
    switch (state) {
    case HostState::Dialing:
        note(*c, "the host's call is dialling");
        return 0;
    case HostState::Active:
        if (c->state != State::Dialing && c->state != State::Alerting) return 0;
        set_state(*c, State::Active, "the host's call connected");
        return 1;
    case HostState::Ended: {
        const uint32_t want = id;
        end_where([want](const Call& k) { return k.to_host && k.id == want; }, "the host's call ended", false);
        return 1;
    }
    }
    return 0;
}

void Calls::radio_off()
{
    if (calls_.empty()) return;
    end_where([](const Call&) { return true; }, "the radio went off", true);
}

uint64_t Calls::next_deadline() const
{
    uint64_t t = ring_next_ns_;
    for (const Call& c : calls_) {
        if (c.next_ns && (t == 0 || c.next_ns < t)) t = c.next_ns;
    }
    return t;
}

bool Calls::advance(uint64_t now_ns)
{
    bool ring = false;
    for (size_t i = calls_.size(); i-- > 0;) {
        Call& c = calls_[i];
        if (!c.next_ns || c.next_ns > now_ns) continue;
        ring = true;
        if (c.state == State::Dialing) {
            set_state(c, State::Alerting, "the other side rings");
            c.next_ns = now_ns + kAlerting;
        } else if (c.state == State::Alerting) {
            set_state(c, State::Active, "the other side answered");
            c.next_ns = 0;
        } else if (ringing_state(c.state)) {
            end(i, "not answered: the caller gave up", false);
        } else {
            c.next_ns = 0;
        }
    }
    fix_mpty();
    if (!ringing()) {
        ring_next_ns_ = 0;
    } else if (ring_next_ns_ && ring_next_ns_ <= now_ns) {
        ring = true;
        ring_next_ns_ = now_ns + kRingRepeat;
    }
    return ring;
}

std::vector<Calls::Event> Calls::take_events()
{
    std::vector<Event> out;
    out.swap(events_);
    return out;
}

std::vector<uint32_t> Calls::open_handoffs() const
{
    std::vector<uint32_t> out;
    for (const Call& c : calls_)
        if (c.to_host) out.push_back(c.id);
    return out;
}

}  // namespace van::devices::modem
