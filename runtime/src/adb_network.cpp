// SPDX-License-Identifier: GPL-2.0-or-later
//
// adb on the network (adb_network.h).
#include "adb_network.h"

#include <arpa/inet.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <map>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "van/runtime/runtime.h"

namespace van::runtime::adbnet {

using Clock = std::chrono::steady_clock;

namespace {

#ifdef MSG_NOSIGNAL
constexpr int kNoSignal = MSG_NOSIGNAL;
#else
constexpr int kNoSignal = 0;
#endif

void configure(int fd, bool tcp)
{
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    const int one = 1;
#ifdef SO_NOSIGPIPE
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    if (tcp) ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

std::string ipv4(uint32_t addr)
{
    char text[INET_ADDRSTRLEN] = {};
    in_addr a{};
    a.s_addr = addr;
    ::inet_ntop(AF_INET, &a, text, sizeof(text));
    return text;
}

// One of this host's own addresses: the loopback, or an interface's (network order)
bool this_host(uint32_t addr)
{
    const uint32_t h = ntohl(addr);
    if ((h >> 24) == 127 || h == 0) return true;
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) return true;  // unknown: as this host's
    bool found = false;
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET &&
            reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr == addr)
            found = true;
    }
    ::freeifaddrs(list);
    return found;
}

// Sends what buf holds while the socket takes it; false when it broke
bool flush(int fd, std::string& buf)
{
    size_t sent = 0;
    while (sent < buf.size()) {
        const ssize_t n = ::send(fd, buf.data() + sent, buf.size() - sent, MSG_DONTWAIT | kNoSignal);
        if (n > 0) {
            sent += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        return false;
    }
    buf.erase(0, sent);
    return true;
}

// Reads into buf up to cap bytes: 1 read on, 0 nothing now, -1 closed or broken
int fill(int fd, std::string& buf, size_t cap)
{
    char tmp[16384];
    int got = 0;
    while (buf.size() < cap) {
        const ssize_t n = ::recv(fd, tmp, std::min(sizeof(tmp), cap - buf.size()), MSG_DONTWAIT);
        if (n > 0) {
            buf.append(tmp, static_cast<size_t>(n));
            got = 1;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return got;
        return -1;
    }
    return got;
}

const char* answer_name(Answer a)
{
    switch (a) {
    case Answer::Deny: return "denied";
    case Answer::AllowOnce: return "allowed once";
    case Answer::AllowAlways: return "allowed always";
    }
    return "?";
}

}  // namespace

struct Listener::Conn {
    // Connecting: in, its connection to the adb forward on the way
    enum class Phase { Handshake, Connecting, Relay, Held, Closed };
    uint64_t id = 0;
    int fd = -1;  // the computer
    int up = -1;  // the loopback adb forward, once in
    uint32_t addr = 0;
    std::string peer;
    Phase phase = Phase::Handshake;
    std::unique_ptr<AuthSession> auth;
    MessageReader reader{kMaxHandshakeData};
    std::string out;    // to the computer
    std::string to_up;  // to adbd
    Clock::time_point deadline = Clock::time_point::max();
    uint64_t request = 0;  // its key request in progress
    bool queued = false;   // its unknown key waits for its turn to be asked about
    bool answered = false;
    bool via_trust = false;  // let in by a trusted key, or allowed always
    PublicKey key;
    std::string fingerprint;
    std::string comment;  // as it asked
    Entry entry = Entry::TrustedKey;
};

struct Listener::Loop {
    struct Record {
        std::vector<Clock::time_point> times;
        Clock::time_point blocked_until{};
    };

    Listener& l;
    const Options& o;
    std::vector<std::unique_ptr<Conn>> conns;
    std::map<uint32_t, Record> failures;
    uint64_t next_request = 1;
    uint64_t next_conn = 1;
    uint64_t seen_generation = 0;

    explicit Loop(Listener& listener) : l(listener), o(listener.options_) {}

    void log(const std::string& line)
    {
        if (o.log) o.log("adb network: " + line);
    }

    uint16_t upstream() const { return o.upstream_port ? o.upstream_port() : 0; }

    unsigned handshakes() const
    {
        unsigned n = 0;
        for (const auto& c : conns) {
            n += c->phase == Conn::Phase::Handshake || c->phase == Conn::Phase::Connecting ||
                 c->phase == Conn::Phase::Held;
        }
        return n;
    }

    void publish()
    {
        std::vector<Connection> live;
        for (const auto& c : conns) {
            if (c->phase == Conn::Phase::Relay)
                live.push_back(Connection{c->id, c->peer, c->fingerprint, c->comment, c->entry});
        }
        const unsigned relay = static_cast<unsigned>(live.size());
        const unsigned hs = handshakes();
        bool changed = false;
        {
            std::lock_guard lock(l.mutex_);
            changed = l.connections_ != relay || l.handshakes_ != hs ||
                      !std::equal(live.begin(), live.end(), l.live_.begin(), l.live_.end(),
                                  [](const Connection& a, const Connection& b) { return a.id == b.id; });
            l.connections_ = relay;
            l.handshakes_ = hs;
            if (changed) l.live_ = std::move(live);
        }
        if (changed && o.changed) o.changed();
    }

    // ---- failed attempts per address ----

    bool blocked(uint32_t addr)
    {
        const auto it = failures.find(addr);
        return it != failures.end() && it->second.blocked_until > Clock::now();
    }

    void failure(uint32_t addr, unsigned weight)
    {
        const auto now = Clock::now();
        if (failures.size() >= 256 && !failures.count(addr)) {
            for (auto it = failures.begin(); it != failures.end();) {
                const bool idle = it->second.blocked_until <= now &&
                                  (it->second.times.empty() || it->second.times.back() + o.failure_window <= now);
                it = idle ? failures.erase(it) : std::next(it);
            }
            if (failures.size() >= 256) failures.erase(failures.begin());
        }
        Record& r = failures[addr];
        std::erase_if(r.times, [&](Clock::time_point t) { return t + o.failure_window <= now; });
        for (unsigned i = 0; i < weight; i++) r.times.push_back(now);
        if (r.times.size() >= o.failures_allowed) {
            r.times.clear();
            r.blocked_until = now + o.block_time;
            log("refusing " + ipv4(addr) + " for " + std::to_string(o.block_time.count()) +
                " ms: a denial or failed attempts");
        }
    }

    // ---- connections ----

    void end_request(Conn& c, RequestEnd end)
    {
        if (!c.request) return;
        const uint64_t id = c.request;
        c.request = 0;
        {
            std::lock_guard lock(l.mutex_);
            if (l.pending_request_ == id) l.pending_request_ = 0;
            std::erase_if(l.answers_, [id](const auto& a) { return a.first == id; });
        }
        if (o.request_ended) o.request_ended(id, end);
    }

    // weight: the failed attempts of its address it counts as (0: none);
    // end: how a question in progress ends
    void close(Conn& c, const std::string& why, unsigned weight, RequestEnd end = RequestEnd::Gone)
    {
        if (c.phase == Conn::Phase::Closed) return;
        if (weight) {
            failure(c.addr, weight);
            std::lock_guard lock(l.mutex_);
            l.refused_++;
        }
        end_request(c, end);
        if (c.fd >= 0) ::close(c.fd);
        if (c.up >= 0) ::close(c.up);
        c.fd = c.up = -1;
        c.phase = Conn::Phase::Closed;
        log(c.peer + " closed: " + why);
    }

    void accept_new()
    {
        for (;;) {
            sockaddr_in sa{};
            socklen_t len = sizeof(sa);
            const int fd = ::accept(l.listen_fd_, reinterpret_cast<sockaddr*>(&sa), &len);
            if (fd < 0) return;
            configure(fd, true);
            const uint32_t addr = sa.sin_addr.s_addr;
            const std::string peer = ipv4(addr) + ":" + std::to_string(ntohs(sa.sin_port));
            std::string why;
            unsigned open = 0;
            for (const auto& c : conns) open += c->phase != Conn::Phase::Closed;
            if (o.refuse_this_host && this_host(addr)) {
                why = "a connection from this host's own address";
            } else if (blocked(addr)) {
                why = "too many failed attempts";
            } else if (handshakes() >= o.max_handshakes || open >= o.max_connections) {
                why = "too many connections";
            } else if (!upstream()) {
                why = "Android is not running";
            }
            if (!why.empty()) {
                ::close(fd);
                {
                    std::lock_guard lock(l.mutex_);
                    l.refused_++;
                }
                log("refused " + peer + ": " + why);
                continue;
            }
            auto c = std::make_unique<Conn>();
            c->id = next_conn++;
            c->fd = fd;
            c->addr = addr;
            c->peer = peer;
            c->deadline = Clock::now() + o.handshake_timeout;
            c->auth = std::make_unique<AuthSession>(
                [this](const uint8_t* token, std::string_view sig, PublicKey* signer) {
                    std::lock_guard lock(l.mutex_);
                    for (const PublicKey& k : l.trusted_) {
                        if (verify_signature(k, token, kTokenSize, sig)) {
                            *signer = k;
                            return true;
                        }
                    }
                    return false;
                },
                [this](const PublicKey& key) {
                    std::lock_guard lock(l.mutex_);
                    return std::any_of(l.trusted_.begin(), l.trusted_.end(),
                                       [&](const PublicKey& k) { return same_key(k, key); });
                },
                o.max_tokens);
            log(peer + " connected: authenticating");
            conns.push_back(std::move(c));
        }
    }

    void let_in(Conn& c)
    {
        const uint16_t port = upstream();
        if (!port) {
            close(c, "Android is not running", 0);
            return;
        }
        c.key = c.auth->signer();
        c.fingerprint = fingerprint_md5(c.key);
        const bool trusted = c.auth->by_trusted_key();
        const Answer allowed = c.auth->allowed();
        c.entry = trusted                           ? Entry::TrustedKey
                  : allowed == Answer::AllowAlways ? Entry::AllowedAlways
                                                   : Entry::AllowedOnce;
        c.via_trust = c.entry != Entry::AllowedOnce;
        if (c.entry == Entry::AllowedAlways) {
            std::lock_guard lock(l.mutex_);
            const bool known = std::any_of(l.trusted_.begin(), l.trusted_.end(),
                                           [&](const PublicKey& k) { return same_key(k, c.key); });
            if (!known && l.trusted_.size() < o.max_trusted_keys) l.trusted_.push_back(c.key);
        }
        // its CNXN first, then whatever it sent after it
        c.to_up = c.auth->cnxn() + c.reader.rest();
        c.auth.reset();
        {
            std::lock_guard lock(l.mutex_);
            l.accepted_++;
        }
        log(c.peer + " in: " + (trusted ? "a trusted key" : answer_name(allowed)) + ", key " + c.fingerprint);
        end_request(c, RequestEnd::Connected);
        // the run's adb forward, without blocking this thread: Connecting
        // until the connection is up (connecting_io), handshake_timeout at most
        const int up = ::socket(AF_INET, SOCK_STREAM, 0);
        if (up < 0) {
            close(c, std::string("the adb forward did not take it: ") + std::strerror(errno), 0);
            return;
        }
        configure(up, true);
        c.up = up;
        c.phase = Conn::Phase::Connecting;
        c.deadline = Clock::now() + o.handshake_timeout;
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::connect(up, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0) {
            connected(c);
        } else if (errno != EINPROGRESS && errno != EINTR) {
            close(c, std::string("the adb forward did not take it: ") + std::strerror(errno), 0);
        }
    }

    void connected(Conn& c)
    {
        c.phase = Conn::Phase::Relay;
        c.deadline = Clock::time_point::max();
    }

    void connecting_io(Conn& c)
    {
        pollfd p{c.up, POLLOUT, 0};
        if (::poll(&p, 1, 0) <= 0) return;
        int err = 0;
        socklen_t len = sizeof(err);
        if (::getsockopt(c.up, SOL_SOCKET, SO_ERROR, &err, &len) != 0) err = errno;
        if (err) {
            close(c, std::string("the adb forward did not take it: ") + std::strerror(err), 0);
            return;
        }
        connected(c);
        relay_io(c);
    }

    // Asks about its key unless another question is in progress
    bool ask(Conn& c)
    {
        uint64_t id = 0;
        {
            std::lock_guard lock(l.mutex_);
            if (l.pending_request_) return false;
            id = next_request++;
            l.pending_request_ = id;
        }
        c.queued = false;
        c.request = id;
        c.deadline = Clock::now() + o.decision_timeout;
        const PublicKey& key = c.auth->asked();
        KeyRequest r;
        r.id = id;
        r.key = key.text();
        r.comment = c.comment;
        r.fingerprint_md5 = fingerprint_md5(key);
        r.fingerprint_sha256 = fingerprint_sha256(key);
        r.peer = c.peer;
        log(c.peer + " asks with the key " + r.fingerprint_md5);
        o.key_request(r);
        return true;
    }

    // The next computer waiting for its turn, once no question is in progress
    void ask_next()
    {
        for (auto& c : conns) {
            if (c->phase == Conn::Phase::Handshake && c->queued) {
                ask(*c);
                return;
            }
        }
    }

    void step(Conn& c, AuthSession::Step s)
    {
        for (const Message& m : s.send) c.out += encode(m);
        switch (s.kind) {
        case AuthSession::Step::Continue:
            break;
        case AuthSession::Step::Ask: {
            if (!o.key_request) {
                log(c.peer + " asks with an unknown key: nobody to ask");
                step(c, c.auth->answer(Answer::Deny));
                return;
            }
            // questions_per_address: asked, or waiting for their turn
            unsigned same = 0;
            for (const auto& other : conns) {
                same += other.get() != &c && other->phase == Conn::Phase::Handshake && other->addr == c.addr &&
                        (other->request || other->queued);
            }
            if (same >= o.questions_per_address) {
                close(c, "its address has a question already", 0);
                return;
            }
            c.comment = c.auth->comment();
            c.queued = true;
            c.answered = false;
            c.deadline = Clock::now() + o.decision_timeout;
            if (!ask(c)) log(c.peer + " waits for its turn to ask");
            break;
        }
        case AuthSession::Step::Accept:
            let_in(c);
            break;
        case AuthSession::Step::Hold:
            log(c.peer + " denied: held without an answer");
            failure(c.addr, o.failures_allowed);
            {
                std::lock_guard lock(l.mutex_);
                l.refused_++;
            }
            c.phase = Conn::Phase::Held;
            c.deadline = Clock::now() + o.hold_timeout;
            end_request(c, RequestEnd::Denied);
            break;
        case AuthSession::Step::Fail:
            close(c, s.why, 1);
            break;
        }
    }

    void handshake_io(Conn& c)
    {
        if (!flush(c.fd, c.out)) {
            close(c, "the connection broke", 1);
            return;
        }
        while (c.phase == Conn::Phase::Handshake) {
            Message m;
            std::string raw;
            const MessageReader::Result r = c.reader.next(m, &raw);
            if (r == MessageReader::Result::Message) {
                step(c, c.auth->on_message(m, raw));
                continue;
            }
            if (r == MessageReader::Result::Bad) {
                close(c, "a malformed or oversized message", 1);
                return;
            }
            uint8_t buf[4096];
            const size_t room = std::min(c.reader.room(), sizeof(buf));
            if (room == 0) {
                close(c, "a malformed or oversized message", 1);
                return;
            }
            const ssize_t n = ::recv(c.fd, buf, room, MSG_DONTWAIT);
            if (n > 0) {
                c.reader.feed(buf, static_cast<size_t>(n));
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            close(c, "the computer left during the handshake", 1);
            return;
        }
        if (c.phase == Conn::Phase::Relay) {
            relay_io(c);
        } else if (c.phase == Conn::Phase::Handshake && !flush(c.fd, c.out)) {
            close(c, "the connection broke", 1);
        }
    }

    void held_io(Conn& c)
    {
        char buf[4096];
        for (int i = 0; i < 16; i++) {
            const ssize_t n = ::recv(c.fd, buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0) continue;
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
            close(c, "denied, and it left", 0);
            return;
        }
    }

    void relay_io(Conn& c)
    {
        const size_t cap = o.relay_buffer;
        for (int round = 0; round < 2 && c.phase == Conn::Phase::Relay; round++) {
            if (!flush(c.up, c.to_up)) return close(c, "adbd's side broke", 0);
            if (!flush(c.fd, c.out)) return close(c, "the computer's side broke", 0);
            // an end: what the other side has not taken yet goes as far as it takes it now
            if (fill(c.fd, c.to_up, cap) < 0) {
                flush(c.up, c.to_up);
                return close(c, "the computer closed the connection", 0);
            }
            if (fill(c.up, c.out, cap) < 0) {
                flush(c.fd, c.out);
                return close(c, "adbd closed the connection", 0);
            }
        }
        if (c.phase == Conn::Phase::Relay) {
            if (!flush(c.up, c.to_up)) return close(c, "adbd's side broke", 0);
            if (!flush(c.fd, c.out)) return close(c, "the computer's side broke", 0);
        }
    }

    void take_answers()
    {
        std::vector<std::pair<uint64_t, Answer>> answers;
        {
            std::lock_guard lock(l.mutex_);
            answers.swap(l.answers_);
        }
        for (const auto& [id, a] : answers) {
            for (auto& c : conns) {
                if (c->phase != Conn::Phase::Handshake || c->request != id || c->answered) continue;
                c->answered = true;
                log(c->peer + ": " + answer_name(a) + (a == Answer::Deny ? "" : "; it signs with that key next"));
                c->deadline = Clock::now() + o.handshake_timeout;
                step(*c, c->auth->answer(a));
                if (c->phase == Conn::Phase::Handshake) handshake_io(*c);
            }
        }
    }

    void check_trusted()
    {
        std::vector<PublicKey> trusted;
        {
            std::lock_guard lock(l.mutex_);
            if (l.trusted_generation_ == seen_generation) return;
            seen_generation = l.trusted_generation_;
            trusted = l.trusted_;
        }
        for (auto& c : conns) {
            if (c->phase != Conn::Phase::Relay || !c->via_trust) continue;
            const bool kept =
                std::any_of(trusted.begin(), trusted.end(), [&](const PublicKey& k) { return same_key(k, c->key); });
            if (!kept) close(*c, "its key is no longer trusted", 0);
        }
    }

    void take_kicks()
    {
        std::vector<uint64_t> kicks;
        {
            std::lock_guard lock(l.mutex_);
            kicks.swap(l.kicks_);
        }
        for (const uint64_t id : kicks) {
            for (auto& c : conns) {
                if (c->id == id && c->phase == Conn::Phase::Relay) close(*c, "disconnected by the user", 0);
            }
        }
    }

    void check_deadlines()
    {
        const auto now = Clock::now();
        for (auto& c : conns) {
            if (now < c->deadline) continue;
            if (c->phase == Conn::Phase::Handshake && c->request) {
                // a question left without an answer counts as a denial
                close(*c, "no answer in time", o.failures_allowed, RequestEnd::Expired);
            } else if (c->phase == Conn::Phase::Handshake && c->queued) {
                close(*c, "no turn to ask in time", 0);
            } else if (c->phase == Conn::Phase::Handshake) {
                close(*c, "no handshake in time", 1);
            } else if (c->phase == Conn::Phase::Connecting) {
                close(*c, "the adb forward did not take it in time", 0);
            } else if (c->phase == Conn::Phase::Held) {
                close(*c, "denied", 0);
            }
        }
    }

    void run()
    {
        while (!l.stop_.load()) {
            std::vector<pollfd> fds;
            fds.push_back(pollfd{l.wake_[0], POLLIN, 0});
            fds.push_back(pollfd{l.listen_fd_, POLLIN, 0});
            auto next = Clock::now() + std::chrono::seconds(1);
            // a side whose buffer is full is left out until the other
            // side drained it (its hang-up would wake the loop for nothing)
            auto watch = [&fds](int fd, short ev) { fds.push_back(pollfd{ev ? fd : -1, ev, 0}); };
            for (const auto& c : conns) {
                next = std::min(next, c->deadline);
                if (c->phase == Conn::Phase::Connecting) {
                    // the computer's bytes wait in its socket until the relay
                    watch(c->up, POLLOUT);
                    watch(c->fd, c->out.empty() ? 0 : POLLOUT);
                    continue;
                }
                short ev = POLLIN;
                if (!c->out.empty()) ev |= POLLOUT;
                if (c->phase == Conn::Phase::Relay) {
                    if (c->to_up.size() >= o.relay_buffer) ev &= static_cast<short>(~POLLIN);
                    short up = c->out.size() < o.relay_buffer ? POLLIN : 0;
                    if (!c->to_up.empty()) up |= POLLOUT;
                    watch(c->up, up);
                }
                watch(c->fd, ev);
            }
            const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(next - Clock::now()).count();
            ::poll(fds.data(), fds.size(), static_cast<int>(std::clamp<long long>(wait + 1, 0, 1000)));
            if (fds[0].revents & POLLIN) {
                char drain[64];
                while (::read(l.wake_[0], drain, sizeof(drain)) > 0) {
                }
            }
            if (l.stop_.load()) break;
            take_answers();
            take_kicks();
            check_trusted();
            accept_new();
            for (size_t i = 0; i < conns.size(); i++) {
                Conn& c = *conns[i];
                switch (c.phase) {
                case Conn::Phase::Handshake: handshake_io(c); break;
                case Conn::Phase::Connecting: connecting_io(c); break;
                case Conn::Phase::Relay: relay_io(c); break;
                case Conn::Phase::Held: held_io(c); break;
                case Conn::Phase::Closed: break;
                }
            }
            check_deadlines();
            ask_next();
            std::erase_if(conns, [](const auto& c) { return c->phase == Conn::Phase::Closed; });
            publish();
        }
        for (auto& c : conns) close(*c, "the listener stopped", 0);
        conns.clear();
        publish();
    }
};

Listener::Listener(Options options) : options_(std::move(options)) {}

std::unique_ptr<Listener> Listener::start(Options options, std::string* error, StartError* code)
{
    if (code) *code = StartError::None;
    std::unique_ptr<Listener> l(new Listener(std::move(options)));
    if (!l->set_trusted(l->options_.trusted_keys, error)) {
        if (code) *code = StartError::Keys;
        return nullptr;
    }
    if (!l->bind(error, code)) return nullptr;
    if (l->options_.log) l->options_.log("adb network: listening on " + l->address_ + ":" + std::to_string(l->port_));
    l->thread_ = start_host_thread([p = l.get()] {
        Loop loop(*p);
        loop.run();
    });
    return l;
}

bool Listener::bind(std::string* error, StartError* code)
{
    auto fail = [&](const std::string& why, StartError kind = StartError::Other) {
        if (error) *error = why;
        if (code) *code = kind;
        return false;
    };
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    const std::string& a = options_.address;
    if (a.empty() || a == "0.0.0.0") {
        sa.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (::inet_pton(AF_INET, a.c_str(), &sa.sin_addr) != 1) {
        return fail(a + " is not an IPv4 address");
    }
    if (options_.first_port != 0 && options_.last_port < options_.first_port) return fail("no port to listen on");
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) return fail(std::string("socket: ") + std::strerror(errno));
    configure(listen_fd_, false);
    const int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    const unsigned first = options_.first_port;
    const unsigned last = first ? options_.last_port : 0;
    int err = 0;
    bool bound = false;
    for (unsigned p = first; p <= last && !bound; p++) {
        sa.sin_port = htons(static_cast<uint16_t>(p));
        bound = ::bind(listen_fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) == 0;
        if (!bound) {
            err = errno;
            if (err != EADDRINUSE) break;
        }
    }
    if (!bound) {
        return fail("cannot listen on " + (a.empty() ? std::string("0.0.0.0") : a) + " port " +
                        (first ? std::to_string(first) + (last > first ? ".." + std::to_string(last) : "") : "0") +
                        ": " + std::strerror(err),
                    err == EADDRINUSE      ? StartError::Ports
                    : err == EADDRNOTAVAIL ? StartError::Address
                                           : StartError::Other);
    }
    if (::listen(listen_fd_, 8) != 0) return fail(std::string("listen: ") + std::strerror(errno));
    socklen_t len = sizeof(sa);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&sa), &len) != 0)
        return fail(std::string("getsockname: ") + std::strerror(errno));
    port_ = ntohs(sa.sin_port);
    address_ = ipv4(sa.sin_addr.s_addr);
    if (::pipe(wake_) != 0) return fail(std::string("pipe: ") + std::strerror(errno));
    for (int fd : wake_) configure(fd, false);
    return true;
}

Listener::~Listener()
{
    stop();
    if (listen_fd_ >= 0) ::close(listen_fd_);
    for (int fd : wake_) {
        if (fd >= 0) ::close(fd);
    }
}

void Listener::stop()
{
    if (!thread_.joinable()) return;
    stop_ = true;
    wake();
    thread_.join();
}

void Listener::wake()
{
    if (wake_[1] < 0) return;
    const char b = 1;
    [[maybe_unused]] const ssize_t n = ::write(wake_[1], &b, 1);
}

bool Listener::answer(uint64_t id, Answer answer)
{
    {
        std::lock_guard lock(mutex_);
        if (!id || id != pending_request_) return false;
        for (const auto& a : answers_) {
            if (a.first == id) return false;
        }
        answers_.emplace_back(id, answer);
    }
    wake();
    return true;
}

bool Listener::set_trusted(const std::vector<std::string>& keys, std::string* error)
{
    std::vector<PublicKey> parsed;
    for (const std::string& line : keys) {
        PublicKey k;
        std::string why;
        if (!parse_public_key(line, &k, nullptr, &why)) {
            if (error) *error = "a trusted key: " + why;
            return false;
        }
        if (std::none_of(parsed.begin(), parsed.end(), [&](const PublicKey& p) { return same_key(p, k); }))
            parsed.push_back(k);
    }
    if (parsed.size() > options_.max_trusted_keys) {
        if (error) *error = "more than " + std::to_string(options_.max_trusted_keys) + " trusted keys";
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        trusted_ = std::move(parsed);
        trusted_generation_++;
    }
    wake();
    return true;
}

std::vector<Connection> Listener::connections() const
{
    std::lock_guard lock(mutex_);
    return live_;
}

bool Listener::disconnect(uint64_t id)
{
    {
        std::lock_guard lock(mutex_);
        if (std::none_of(live_.begin(), live_.end(), [id](const Connection& c) { return c.id == id; })) return false;
        kicks_.push_back(id);
    }
    wake();
    return true;
}

Listener::Info Listener::info() const
{
    std::lock_guard lock(mutex_);
    Info i;
    i.address = address_;
    i.port = port_;
    i.connections = connections_;
    i.handshakes = handshakes_;
    i.accepted = accepted_;
    i.refused = refused_;
    return i;
}

}  // namespace van::runtime::adbnet
