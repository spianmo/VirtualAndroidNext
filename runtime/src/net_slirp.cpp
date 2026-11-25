// SPDX-License-Identifier: GPL-2.0-or-later
#include "net_slirp.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

#include "libslirp.h"
#include "slirp_glib/van_slirp_glib.h"

namespace van::runtime {

namespace {

namespace virtio = van::devices::virtio;

constexpr int kMaxPollMs = 1000;
constexpr unsigned kMaxLookups = 16;
constexpr uint32_t kDnsTtl = 60;
constexpr size_t kMaxDnsAnswers = 16;
constexpr size_t kMaxDnsUdp = 512;  // a reply without EDNS
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypeAAAA = 28;
constexpr int kRcodeServFail = 2;
constexpr int kRcodeNxDomain = 3;
constexpr size_t kEthHeader = 14;

// libslirp's process-wide state: every call into it holds this
std::mutex& slirp_lock()
{
    static std::mutex m;
    return m;
}

int64_t now_ns()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string ipv4(uint32_t a)
{
    char s[16];
    std::snprintf(s, sizeof(s), "%u.%u.%u.%u", a >> 24, (a >> 16) & 0xff, (a >> 8) & 0xff, a & 0xff);
    return s;
}

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
uint32_t rd32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 |
           p[3];
}
void wr16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}
void wr32(uint8_t* p, uint32_t v)
{
    wr16(p, static_cast<uint16_t>(v >> 16));
    wr16(p + 2, static_cast<uint16_t>(v));
}

uint32_t checksum_add(uint32_t sum, const uint8_t* data, size_t len)
{
    for (size_t i = 0; i + 1 < len; i += 2) sum += rd16(data + i);
    if (len & 1) sum += static_cast<uint32_t>(data[len - 1]) << 8;
    return sum;
}

uint16_t checksum_fold(uint32_t sum)
{
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

// ---------------------------------------------------------------------------
// DNS: the guest's A and AAAA queries, answered from the host's resolver

struct DnsQuery {
    uint8_t guest_mac[6];
    uint8_t server_mac[6];
    uint32_t guest_ip = 0;  // host byte order
    uint32_t server_ip = 0;
    uint16_t guest_port = 0;
    uint16_t id = 0;
    uint16_t flags = 0;
    uint16_t qtype = 0;
    std::vector<uint8_t> question;  // QNAME QTYPE QCLASS as the guest sent them
    std::string name;
};

// A frame that is one DNS query this backend answers: IPv4 (not a
// fragment), UDP to port 53 of the DNS or host address, a standard query
// with one question of class IN and type A or AAAA, a name of letters,
// digits, '-' and '_'. Anything else goes to libslirp.
std::optional<DnsQuery> parse_dns_query(std::span<const uint8_t> f, uint32_t dns, uint32_t host)
{
    if (f.size() < kEthHeader + 20 + 8 + 12 || rd16(&f[12]) != 0x0800) return std::nullopt;
    const uint8_t* ip = f.data() + kEthHeader;
    const size_t ihl = static_cast<size_t>(ip[0] & 0xf) * 4;
    const size_t total = rd16(ip + 2);
    if ((ip[0] >> 4) != 4 || ihl < 20 || total < ihl + 8 || kEthHeader + total > f.size()) return std::nullopt;
    if ((rd16(ip + 6) & 0x3fff) != 0 || ip[9] != IPPROTO_UDP) return std::nullopt;
    const uint32_t dst = rd32(ip + 16);
    if (dst != dns && dst != host) return std::nullopt;
    const uint8_t* udp = ip + ihl;
    const size_t ulen = rd16(udp + 4);
    if (rd16(udp + 2) != 53 || ulen < 8 + 12 || ulen > total - ihl) return std::nullopt;
    const uint8_t* m = udp + 8;
    const size_t mlen = ulen - 8;
    const uint16_t flags = rd16(m + 2);
    if ((flags & 0x8000) != 0 || ((flags >> 11) & 0xf) != 0) return std::nullopt;  // a response, not QUERY
    if (rd16(m + 4) != 1 || rd16(m + 6) != 0 || rd16(m + 8) != 0 || rd16(m + 10) > 1) return std::nullopt;
    size_t off = 12;
    std::string name;
    for (;;) {
        if (off >= mlen) return std::nullopt;
        const uint8_t len = m[off++];
        if (len == 0) break;
        if (len > 63 || off + len > mlen) return std::nullopt;  // no compression in the question
        if (!name.empty()) name += '.';
        for (size_t i = 0; i < len; i++) {
            const char c = static_cast<char>(m[off + i]);
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                            c == '_';
            if (!ok) return std::nullopt;
            name += c;
        }
        off += len;
        if (name.size() > 253) return std::nullopt;
    }
    if (name.empty() || off + 4 > mlen) return std::nullopt;
    const uint16_t qtype = rd16(m + off);
    if (rd16(m + off + 2) != 1 || (qtype != kTypeA && qtype != kTypeAAAA)) return std::nullopt;
    off += 4;
    DnsQuery q;
    std::memcpy(q.guest_mac, f.data() + 6, 6);
    std::memcpy(q.server_mac, f.data(), 6);
    q.guest_ip = rd32(ip + 12);
    q.server_ip = dst;
    q.guest_port = rd16(udp);
    q.id = rd16(m);
    q.flags = flags;
    q.qtype = qtype;
    q.question.assign(m + 12, m + off);
    q.name = std::move(name);
    return q;
}

// The reply as an Ethernet frame to the guest, from the address it asked
std::vector<uint8_t> dns_reply_frame(const DnsQuery& q, int rcode, const std::vector<uint32_t>& addrs)
{
    std::vector<uint8_t> msg(12, 0);
    wr16(&msg[0], q.id);
    // QR, the guest's RD, RA, the rcode
    wr16(&msg[2], static_cast<uint16_t>(0x8000 | (q.flags & 0x0100) | 0x0080 | (rcode & 0xf)));
    wr16(&msg[4], 1);
    msg.insert(msg.end(), q.question.begin(), q.question.end());
    uint16_t answers = 0;
    for (uint32_t a : addrs) {
        if (answers == kMaxDnsAnswers || msg.size() + 16 > kMaxDnsUdp) break;
        uint8_t rr[16] = {0xc0, 0x0c};  // the question's name
        wr16(rr + 2, kTypeA);
        wr16(rr + 4, 1);
        wr32(rr + 6, kDnsTtl);
        wr16(rr + 10, 4);
        wr32(rr + 12, a);
        msg.insert(msg.end(), rr, rr + sizeof(rr));
        answers++;
    }
    wr16(&msg[6], answers);

    const size_t udp_len = 8 + msg.size();
    const size_t ip_len = 20 + udp_len;
    std::vector<uint8_t> f(kEthHeader + ip_len, 0);
    std::memcpy(&f[0], q.guest_mac, 6);
    std::memcpy(&f[6], q.server_mac, 6);
    wr16(&f[12], 0x0800);
    uint8_t* ip = &f[kEthHeader];
    ip[0] = 0x45;
    wr16(ip + 2, static_cast<uint16_t>(ip_len));
    ip[8] = 64;
    ip[9] = IPPROTO_UDP;
    wr32(ip + 12, q.server_ip);
    wr32(ip + 16, q.guest_ip);
    wr16(ip + 10, checksum_fold(checksum_add(0, ip, 20)));
    uint8_t* udp = ip + 20;
    wr16(udp, 53);
    wr16(udp + 2, q.guest_port);
    wr16(udp + 4, static_cast<uint16_t>(udp_len));
    std::memcpy(udp + 8, msg.data(), msg.size());
    uint8_t pseudo[12];
    wr32(pseudo, q.server_ip);
    wr32(pseudo + 4, q.guest_ip);
    pseudo[8] = 0;
    pseudo[9] = IPPROTO_UDP;
    wr16(pseudo + 10, static_cast<uint16_t>(udp_len));
    uint16_t sum = checksum_fold(checksum_add(checksum_add(0, pseudo, sizeof(pseudo)), udp, udp_len));
    wr16(udp + 6, sum == 0 ? 0xffff : sum);
    return f;
}

// getaddrinfo() for IPv4: the DNS rcode, the addresses (host byte order,
// loopback ones as the host's address)
int resolve(const std::string& name, uint32_t host, std::vector<uint32_t>& out)
{
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    const int r = ::getaddrinfo(name.c_str(), nullptr, &hints, &res);
    if (r != 0) {
        if (r == EAI_NONAME) return kRcodeNxDomain;
#ifdef EAI_NODATA
        if (r == EAI_NODATA) return 0;
#endif
        return kRcodeServFail;
    }
    for (const addrinfo* p = res; p; p = p->ai_next) {
        if (p->ai_family != AF_INET || !p->ai_addr) continue;
        uint32_t a = ntohl(reinterpret_cast<const sockaddr_in*>(p->ai_addr)->sin_addr.s_addr);
        if ((a >> 24) == 127) a = host;
        if (std::find(out.begin(), out.end(), a) == out.end()) out.push_back(a);
    }
    ::freeaddrinfo(res);
    return 0;
}

// A detached thread with the host threads' signal mask; false if the
// system has none to give
bool start_detached(std::function<void()> fn)
{
    auto* heap = new std::function<void()>(std::move(fn));
    sigset_t mask, old;
    host_thread_signal_mask(&mask);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_sigmask(SIG_SETMASK, &mask, &old);
    pthread_t t;
    const int r = pthread_create(
        &t, &attr,
        [](void* arg) -> void* {
            auto* f = static_cast<std::function<void()>*>(arg);
            (*f)();
            delete f;
            return nullptr;
        },
        heap);
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    pthread_attr_destroy(&attr);
    if (r != 0) {
        delete heap;
        return false;
    }
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// What the backend shares with its DNS lookups, which may outlive it

namespace {

void raise_max(std::atomic<uint64_t>& m, uint64_t v)
{
    uint64_t cur = m.load(std::memory_order_relaxed);
    while (v > cur && !m.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
    }
}

struct Shared {
    std::mutex mutex;
    std::condition_variable idle;
    virtio::NetReceiver* receiver = nullptr;  // under mutex
    bool closed = false;                      // stop(): nothing more reaches the guest
    unsigned delivering = 0;                  // receive() calls in progress
    unsigned lookups = 0;                     // DNS lookups running
    std::atomic<uint64_t> to_guest{0};
    std::atomic<uint64_t> bytes_to_guest{0};
    std::atomic<uint64_t> guest_dropped{0};
    std::atomic<uint64_t> dns_answered{0};
    std::atomic<uint64_t> late_deliveries{0};
    std::atomic<uint64_t> max_delivery_us{0};

    void deliver(std::span<const uint8_t> frame)
    {
        virtio::NetReceiver* r = nullptr;
        {
            std::lock_guard lock(mutex);
            if (closed || !receiver) {
                guest_dropped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            r = receiver;
            delivering++;
        }
        // Outside the lock: receive() takes the transport lock, under which
        // send() runs (send() takes none of ours but the queue's)
        const int64_t t0 = now_ns();
        const bool ok = r->receive(frame);
        const uint64_t us = static_cast<uint64_t>(std::max<int64_t>(now_ns() - t0, 0)) / 1000;
        if (us > SlirpNetBackend::kLateUs) late_deliveries.fetch_add(1, std::memory_order_relaxed);
        raise_max(max_delivery_us, us);
        (ok ? to_guest : guest_dropped).fetch_add(1, std::memory_order_relaxed);
        if (ok) bytes_to_guest.fetch_add(frame.size(), std::memory_order_relaxed);
        std::lock_guard lock(mutex);
        if (--delivering == 0) idle.notify_all();
    }
};

}  // namespace

struct SlirpNetBackend::Impl {
    struct Timer {
        SlirpTimerId id;
        void* cb_opaque;
        int64_t expire_ms = -1;  // -1: not armed
    };

    // A guest frame and when send() queued it
    struct Queued {
        std::vector<uint8_t> frame;
        int64_t at_ns = 0;
    };

    explicit Impl(SlirpOptions o) : options(std::move(o)), shared(std::make_shared<Shared>()) {}

    // The log lines' tag: "<name>: slirp"
    std::string tag() const { return options.name + ": slirp"; }

    void log(bool debug, const std::string& line) const
    {
        if (options.log) {
            options.log(debug, line);
        } else if (!debug) {
            std::fprintf(stderr, "%s\n", line.c_str());
        }
    }

    void wake()
    {
        if (wake_fd[1] < 0) return;
        const char b = 1;
        [[maybe_unused]] const ssize_t n = ::write(wake_fd[1], &b, 1);
    }

    // The guest's frames since the last call (the slirp thread). The pipe
    // is drained before wake_pending is cleared: a send() whose wake byte
    // this drain eats queued its frame before it, so the swap below takes
    // that frame; cleared the other way round, the drain could eat the
    // byte of a send() that set wake_pending after the clear, leave the
    // flag set with an empty pipe, and every later send() would skip its
    // wake until the poll's timeout.
    void take_frames(std::vector<Queued>& batch)
    {
        char buf[64];
        while (::read(wake_fd[0], buf, sizeof(buf)) > 0) {
        }
        wake_pending.store(false);
        batch.clear();
        std::lock_guard lock(queue_mutex);
        batch.swap(queue);
    }

    bool start_lookup(DnsQuery q)
    {
        {
            std::lock_guard lock(shared->mutex);
            if (shared->closed || shared->lookups >= kMaxLookups) return false;
            shared->lookups++;
        }
        const uint32_t host = options.host;
        std::shared_ptr<Shared> s = shared;
        const bool ok = start_detached([s, host, q = std::move(q)] {
            std::vector<uint32_t> addrs;
            const int rcode = resolve(q.name, host, addrs);
            // counted before the guest can see the answer
            s->dns_answered.fetch_add(1, std::memory_order_relaxed);
            s->deliver(dns_reply_frame(q, rcode, addrs));
            std::lock_guard lock(s->mutex);
            if (--s->lookups == 0) s->idle.notify_all();
        });
        if (!ok) {
            std::lock_guard lock(shared->mutex);
            if (--shared->lookups == 0) shared->idle.notify_all();
        }
        return ok;
    }

    // A frame from the guest (the slirp thread, under the slirp lock)
    void handle(const Queued& q)
    {
        const uint64_t waited = static_cast<uint64_t>(std::max<int64_t>(now_ns() - q.at_ns, 0)) / 1000;
        if (waited > SlirpNetBackend::kLateUs) late_frames.fetch_add(1, std::memory_order_relaxed);
        raise_max(max_frame_wait_us, waited);
        const std::span<const uint8_t> frame(q.frame);
        if (const int port = refused_syn(frame); port >= 0) {
            if (refused_count.fetch_add(1, std::memory_order_relaxed) == 0) {
                log(false, tag() + ": refused the guest's connection to the host's port " + std::to_string(port) +
                               " (a port of the runtime's own)");
            }
            return;
        }
        if (auto q = parse_dns_query(frame, options.dns, options.host)) {
            if (q->qtype == kTypeAAAA) {
                shared->dns_answered.fetch_add(1, std::memory_order_relaxed);
                shared->deliver(dns_reply_frame(*q, 0, {}));
                return;
            }
            if (start_lookup(std::move(*q))) return;
            dns_forwarded.fetch_add(1, std::memory_order_relaxed);
        }
        slirp_input(slirp, frame.data(), static_cast<int>(frame.size()));
        to_network.fetch_add(1, std::memory_order_relaxed);
        bytes_to_network.fetch_add(frame.size(), std::memory_order_relaxed);
    }

    void run();

    // libslirp's callbacks: on the slirp thread, under the slirp lock
    static slirp_ssize_t cb_send_packet(const void* buf, size_t len, void* opaque)
    {
        static_cast<Impl*>(opaque)->shared->deliver(std::span<const uint8_t>(static_cast<const uint8_t*>(buf), len));
        return static_cast<slirp_ssize_t>(len);
    }
    static void cb_guest_error(const char* msg, void* opaque)
    {
        auto* self = static_cast<Impl*>(opaque);
        self->log(false, self->tag() + ": guest error: " + msg);
    }
    static int64_t cb_clock_ns(void* opaque)
    {
        (void)opaque;
        return now_ns();
    }
    static void* cb_timer_new(SlirpTimerId id, void* cb_opaque, void* opaque)
    {
        auto* self = static_cast<Impl*>(opaque);
        self->timers.push_back(std::make_unique<Timer>(Timer{id, cb_opaque, -1}));
        return self->timers.back().get();
    }
    static void cb_timer_free(void* timer, void* opaque)
    {
        auto& timers = static_cast<Impl*>(opaque)->timers;
        timers.erase(std::remove_if(timers.begin(), timers.end(), [&](const auto& t) { return t.get() == timer; }),
                     timers.end());
    }
    static void cb_timer_mod(void* timer, int64_t expire_ms, void* opaque)
    {
        (void)opaque;
        static_cast<Timer*>(timer)->expire_ms = expire_ms;
    }
    static void cb_notify(void* opaque) { static_cast<Impl*>(opaque)->wake(); }
    // Every socket libslirp opens: a write to a socket the peer closed
    // fails with EPIPE instead of raising SIGPIPE (on Linux the signal is
    // the writing thread's, which blocks it)
    static void cb_register_socket(slirp_os_socket socket, void* opaque)
    {
#ifdef SO_NOSIGPIPE
        const int one = 1;
        ::setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        static_cast<Impl*>(opaque)->host_connection_opened(socket);
    }
    static void cb_unregister_socket(slirp_os_socket socket, void* opaque)
    {
        static_cast<Impl*>(opaque)->host_connection_closed(socket);
    }

    // The host side of a guest's TCP connection (the slirp thread): when
    // its bytes arrived (the polls that saw its received count grow), its
    // receive window and RTT sampled each second, and at its close a
    // summary when it lasted kSummaryNs or received kSummaryBytes
    struct HostConnection {
        int64_t opened_ns = 0;
        uint64_t rx = 0;            // the bytes received, as last seen
        uint64_t rx_first = 0;      // ... at the first arrival seen
        int64_t first_rx_ns = 0;    // the first poll that saw bytes arrive (0: none yet)
        int64_t last_rx_ns = 0;     // the last one
        uint64_t samples = 0, rcv_wnd_sum = 0, rcv_wnd_small = 0;
        uint32_t srtt_max_ms = 0;
    };
    static constexpr uint64_t kSummaryBytes = 256 << 10;
    static constexpr int64_t kSummaryNs = 5'000'000'000;
    static constexpr int64_t kSampleNs = 1'000'000'000;

    void host_connection_opened(int fd)
    {
#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
        int type = 0;
        socklen_t len = sizeof(type);
        if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) == 0 && type == SOCK_STREAM)
            host_connections[fd] = HostConnection{now_ns()};
#else
        (void)fd;
#endif
    }

#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
    static bool host_info(int fd, tcp_connection_info& info)
    {
        socklen_t len = sizeof(info);
        return ::getsockopt(fd, IPPROTO_TCP, TCP_CONNECTION_INFO, &info, &len) == 0;
    }
    // The socket's received count seen at `now`: bytes that arrived since
    // it was last seen arrived then
    static void arrived(HostConnection& c, uint64_t rx, int64_t now)
    {
        if (rx <= c.rx) return;
        if (c.first_rx_ns == 0) {
            c.first_rx_ns = now;
            c.rx_first = rx;
        }
        c.last_rx_ns = now;
        c.rx = rx;
    }
    static void sample(HostConnection& c, const tcp_connection_info& info)
    {
        c.samples++;
        c.rcv_wnd_sum += info.tcpi_rcv_wnd;
        // less than two segments' room: the guest's side (slirp's buffer
        // or the guest's reading) held the remote back
        if (info.tcpi_rcv_wnd < 2 * std::max<uint32_t>(info.tcpi_maxseg, 536)) c.rcv_wnd_small++;
        c.srtt_max_ms = std::max(c.srtt_max_ms, info.tcpi_srtt);
    }
#endif

    // After each poll (the slirp thread, before libslirp reads): the host
    // connections the poll found readable have their arrivals timed; once
    // a second every one has its window and RTT sampled, and its arrivals
    // timed too (a socket libslirp does not poll for reading while the
    // guest's side is full still receives)
    void watch_host_connections()
    {
#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
        if (host_connections.empty()) return;
        const int64_t now = now_ns();
        for (const pollfd& p : pollfds) {
            if (!(p.revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const auto it = host_connections.find(p.fd);
            tcp_connection_info info{};
            if (it != host_connections.end() && host_info(p.fd, info)) arrived(it->second, info.tcpi_rxbytes, now);
        }
        if (now - last_sample_ns < kSampleNs) return;
        last_sample_ns = now;
        for (auto& [fd, c] : host_connections) {
            tcp_connection_info info{};
            if (!host_info(fd, info) || info.tcpi_rxbytes == 0) continue;
            arrived(c, info.tcpi_rxbytes, now);
            sample(c, info);
        }
#endif
    }

    // A byte count for the summary: KiB under 1 MiB, else MiB
    static std::string amount(uint64_t bytes)
    {
        char b[32];
        if (bytes < (1 << 20)) std::snprintf(b, sizeof(b), "%.0f KiB", static_cast<double>(bytes) / 1024);
        else std::snprintf(b, sizeof(b), "%.1f MiB", static_cast<double>(bytes) / (1 << 20));
        return b;
    }

    void host_connection_closed(int fd)
    {
#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
        const auto it = host_connections.find(fd);
        if (it == host_connections.end()) return;
        HostConnection c = it->second;
        host_connections.erase(it);
        tcp_connection_info info{};
        if (!host_info(fd, info)) return;
        const int64_t now = now_ns();
        // (bytes no poll saw arrive came with the reads just before the close)
        arrived(c, info.tcpi_rxbytes, now);
        if (info.tcpi_rxbytes < kSummaryBytes && now - c.opened_ns < kSummaryNs) return;
        sample(c, info);
        // the rate over the time its bytes arrived: from the first poll that
        // saw some to the last, of the bytes after the first
        std::string arrival = "no bytes arrived";
        if (c.last_rx_ns - c.first_rx_ns >= 1'000'000) {
            const double secs = static_cast<double>(c.last_rx_ns - c.first_rx_ns) / 1e9;
            char b[96];
            std::snprintf(b, sizeof(b), "its bytes arriving over %.3f s (%.0f KB/s)", secs,
                          static_cast<double>(c.rx - c.rx_first) / secs / 1000);
            arrival = b;
        } else if (c.first_rx_ns) {
            arrival = "its bytes arriving within 1 ms";
        }
        char line[320];
        std::snprintf(line, sizeof(line),
                      " %.1f s; RTT %u ms (at most %u ms); receive window %.0f KiB on average, under two "
                      "segments in %llu of %llu samples; %s out of order, %s sent again",
                      static_cast<double>(now - c.opened_ns) / 1e9, info.tcpi_srtt, c.srtt_max_ms,
                      static_cast<double>(c.rcv_wnd_sum) / static_cast<double>(c.samples) / 1024,
                      static_cast<unsigned long long>(c.rcv_wnd_small), static_cast<unsigned long long>(c.samples),
                      amount(info.tcpi_rxoutoforderbytes).c_str(), amount(info.tcpi_txretransmitbytes).c_str());
        log(false, tag() + ": a host connection received " + amount(info.tcpi_rxbytes) + ", " + arrival + "; open" +
                       line);
        host_summaries.fetch_add(1, std::memory_order_relaxed);
#else
        (void)fd;
#endif
    }
    static int cb_add_poll(slirp_os_socket fd, int events, void* opaque)
    {
        auto* self = static_cast<Impl*>(opaque);
        short ev = 0;
        if (events & SLIRP_POLL_IN) ev |= POLLIN;
        if (events & SLIRP_POLL_OUT) ev |= POLLOUT;
        if (events & SLIRP_POLL_PRI) ev |= POLLPRI;
        self->pollfds.push_back(pollfd{fd, ev, 0});
        return static_cast<int>(self->pollfds.size() - 1);
    }
    static int cb_get_revents(int idx, void* opaque)
    {
        auto* self = static_cast<Impl*>(opaque);
        if (idx < 0 || static_cast<size_t>(idx) >= self->pollfds.size()) return 0;
        const short r = self->pollfds[static_cast<size_t>(idx)].revents;
        int out = 0;
        if (r & POLLIN) out |= SLIRP_POLL_IN;
        if (r & POLLOUT) out |= SLIRP_POLL_OUT;
        if (r & POLLPRI) out |= SLIRP_POLL_PRI;
        if (r & POLLERR) out |= SLIRP_POLL_ERR;
        if (r & POLLHUP) out |= SLIRP_POLL_HUP;
        return out;
    }

    const SlirpOptions options;
    std::shared_ptr<Shared> shared;
    SlirpCb callbacks{};
    Slirp* slirp = nullptr;  // used under the slirp lock only
    int wake_fd[2] = {-1, -1};
    std::atomic<bool> wake_pending{false};
    std::atomic<bool> stopping{false};
    bool started = false;
    bool stopped = false;
    std::thread thread;
    std::mutex queue_mutex;
    std::vector<Queued> queue;  // under queue_mutex
    std::atomic<uint64_t> to_network{0};
    std::atomic<uint64_t> bytes_to_network{0};
    std::atomic<uint64_t> polls{0};
    std::atomic<uint64_t> poll_timeouts{0};
    std::atomic<uint64_t> late_frames{0};
    std::atomic<uint64_t> max_frame_wait_us{0};
    std::atomic<uint64_t> queue_dropped{0};
    std::atomic<uint64_t> dns_forwarded{0};
    std::atomic<uint64_t> refused_count{0};
    // the slirp thread's
    std::vector<std::unique_ptr<Timer>> timers;
    std::vector<pollfd> pollfds;
    std::vector<uint16_t> refused_ports;  // set at start()
    std::unordered_map<int, HostConnection> host_connections;
    int64_t last_sample_ns = 0;
    std::atomic<uint64_t> host_summaries{0};
    std::atomic<unsigned> thread_qos{0};  // Apple: the slirp thread's QoS class

    // The TCP port of a connection the guest opens (a SYN without ACK, IPv4,
    // not a fragment) to a refused port of the host's address; -1 otherwise
    int refused_syn(std::span<const uint8_t> f) const
    {
        if (refused_ports.empty() || f.size() < kEthHeader + 20 + 20 || rd16(&f[12]) != 0x0800) return -1;
        const uint8_t* ip = f.data() + kEthHeader;
        const size_t ihl = static_cast<size_t>(ip[0] & 0xf) * 4;
        if ((ip[0] >> 4) != 4 || ihl < 20 || f.size() < kEthHeader + ihl + 20 || ip[9] != IPPROTO_TCP) return -1;
        if ((rd16(ip + 6) & 0x1fff) != 0 || rd32(ip + 16) != options.host) return -1;
        const uint8_t* tcp = ip + ihl;
        if ((tcp[13] & 0x12) != 0x02) return -1;  // SYN, not SYN|ACK
        const uint16_t port = rd16(tcp + 2);
        return std::find(refused_ports.begin(), refused_ports.end(), port) != refused_ports.end() ? port : -1;
    }
};

namespace {

// libslirp's messages (the GLib shim) go to the log of the backend whose
// thread made the call
thread_local const SlirpNetBackend::Impl* t_current = nullptr;

void glib_log(int level, const char* domain, const char* message)
{
    static const char* const kLevels[] = {"debug", "info", "warning", "critical", "error"};
    const char* what = level >= 0 && level <= VAN_SLIRP_GLIB_ERROR ? kLevels[level] : "warning";
    const auto* impl = t_current;
    const std::string line = (impl ? impl->tag() : std::string("net: slirp")) + ": " + (domain ? domain : "slirp") +
                             " " + what + ": " + message;
    const bool debug = level <= VAN_SLIRP_GLIB_INFO;
    if (impl) {
        impl->log(debug, line);
    } else if (!debug) {
        std::fprintf(stderr, "%s\n", line.c_str());
    }
}

struct CurrentBackend {
    explicit CurrentBackend(const SlirpNetBackend::Impl* impl) : saved(t_current) { t_current = impl; }
    ~CurrentBackend() { t_current = saved; }
    const SlirpNetBackend::Impl* saved;
};

in_addr in4(uint32_t host_order)
{
    in_addr a{};
    a.s_addr = htonl(host_order);
    return a;
}

}  // namespace

void SlirpNetBackend::Impl::run()
{
    CurrentBackend current(this);
#ifdef __APPLE__
    // inherited from the vCPU that started the runtime (the stop line's)
    thread_qos.store(static_cast<unsigned>(qos_class_self()), std::memory_order_relaxed);
#endif
    std::vector<Queued> batch;
    bool poll_failed = false;
    for (;;) {
        uint32_t timeout = kMaxPollMs;
        {
            std::lock_guard lock(slirp_lock());
            if (stopping.load()) break;
            take_frames(batch);
            for (const auto& f : batch) handle(f);
            pollfds.clear();
            pollfds.push_back(pollfd{wake_fd[0], POLLIN, 0});
            slirp_pollfds_fill_socket(slirp, &timeout, &Impl::cb_add_poll, this);
            const int64_t now_ms = now_ns() / 1000000;
            for (const auto& t : timers) {
                if (t->expire_ms < 0) continue;
                timeout = static_cast<uint32_t>(
                    std::clamp<int64_t>(t->expire_ms - now_ms, 0, static_cast<int64_t>(timeout)));
            }
        }
        const int n = ::poll(pollfds.data(), static_cast<nfds_t>(pollfds.size()), static_cast<int>(timeout));
        const int poll_errno = errno;
        polls.fetch_add(1, std::memory_order_relaxed);
        if (n == 0) poll_timeouts.fetch_add(1, std::memory_order_relaxed);
        {
            std::lock_guard lock(slirp_lock());
            watch_host_connections();
            slirp_pollfds_poll(slirp, n < 0 ? 1 : 0, &Impl::cb_get_revents, this);
            const int64_t now_ms = now_ns() / 1000000;
            for (size_t i = 0; i < timers.size(); i++) {
                Timer* t = timers[i].get();
                if (t->expire_ms < 0 || t->expire_ms > now_ms) continue;
                t->expire_ms = -1;
                slirp_handle_timer(slirp, t->id, t->cb_opaque);  // may free or add timers
            }
        }
        if (n < 0 && poll_errno != EINTR) {
            if (!poll_failed) log(false, tag() + ": poll: " + std::strerror(poll_errno));
            poll_failed = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    std::lock_guard lock(slirp_lock());
    slirp_cleanup(slirp);
    slirp = nullptr;
    timers.clear();
}

// ---------------------------------------------------------------------------

SlirpNetBackend::SlirpNetBackend(SlirpOptions options) : impl_(std::make_unique<Impl>(std::move(options)))
{
    static std::once_flag once;
    std::call_once(once, [] { van_slirp_glib_set_log(&glib_log); });
}

SlirpNetBackend::~SlirpNetBackend()
{
    stop();
    for (int fd : impl_->wake_fd) {
        if (fd >= 0) ::close(fd);
    }
}

void SlirpNetBackend::attach(virtio::NetReceiver* receiver)
{
    Shared& s = *impl_->shared;
    std::unique_lock lock(s.mutex);
    s.receiver = receiver;
    if (receiver) return;
    if (!s.idle.wait_for(lock, std::chrono::seconds(10), [&] { return s.delivering == 0; })) {
        impl_->log(false, impl_->tag() + ": receive() still running 10 s into detaching");
        std::abort();
    }
}

void SlirpNetBackend::send(std::span<const uint8_t> frame)
{
    Impl& d = *impl_;
    if (frame.empty()) return;
    {
        std::lock_guard lock(d.queue_mutex);
        if (d.stopping.load() || d.queue.size() >= d.options.max_queued_frames) {
            d.queue_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        d.queue.push_back(Impl::Queued{std::vector<uint8_t>(frame.begin(), frame.end()), now_ns()});
    }
    if (!d.wake_pending.exchange(true)) d.wake();
}

bool SlirpNetBackend::start(std::string* error)
{
    Impl& d = *impl_;
    if (d.stopped) {
        if (error) *error = d.tag() + ": the backend has stopped";
        return false;
    }
    if (d.started) return true;
    if (d.options.refused_host_ports) d.refused_ports = d.options.refused_host_ports();
    if (::pipe(d.wake_fd) != 0) {
        if (error) *error = d.tag() + ": pipe: " + std::strerror(errno);
        return false;
    }
    for (int fd : d.wake_fd) {
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }

    SlirpConfig cfg{};
    cfg.version = 6;
    cfg.restricted = 0;
    cfg.in_enabled = true;
    cfg.vnetwork = in4(d.options.network);
    cfg.vnetmask = in4(d.options.netmask);
    cfg.vhost = in4(d.options.host);
    cfg.in6_enabled = false;
    cfg.vdhcp_start = in4(d.options.dhcp_start);
    cfg.vnameserver = in4(d.options.dns);
    cfg.disable_host_loopback = false;
    cfg.enable_emu = false;
    cfg.disable_dns = false;
    cfg.disable_dhcp = false;

    d.callbacks.send_packet = &Impl::cb_send_packet;
    d.callbacks.guest_error = &Impl::cb_guest_error;
    d.callbacks.clock_get_ns = &Impl::cb_clock_ns;
    d.callbacks.timer_free = &Impl::cb_timer_free;
    d.callbacks.timer_mod = &Impl::cb_timer_mod;
    d.callbacks.notify = &Impl::cb_notify;
    d.callbacks.timer_new_opaque = &Impl::cb_timer_new;
    d.callbacks.register_poll_socket = &Impl::cb_register_socket;
    d.callbacks.unregister_poll_socket = &Impl::cb_unregister_socket;
    {
        std::lock_guard lock(slirp_lock());
        CurrentBackend current(&d);
        d.slirp = slirp_new(&cfg, &d.callbacks, &d);
    }
    if (!d.slirp) {
        if (error) *error = d.tag() + ": libslirp refused the configuration";
        return false;
    }
    d.started = true;
    d.thread = start_host_thread([&d] { d.run(); });
    const uint32_t prefix = static_cast<uint32_t>(__builtin_popcount(d.options.netmask));
    d.log(false, d.tag() + " " + ipv4(d.options.network) + "/" + std::to_string(prefix) + ", host " +
                     ipv4(d.options.host) + ", DNS " + ipv4(d.options.dns) + ", DHCP from " +
                     ipv4(d.options.dhcp_start) + " (libslirp " + slirp_version_string() + ")");
    return true;
}

void SlirpNetBackend::stop()
{
    Impl& d = *impl_;
    if (d.stopped) return;
    d.stopped = true;
    d.stopping.store(true);
    if (d.started) {
        d.wake();
        d.thread.join();
    }
    {
        std::lock_guard lock(d.queue_mutex);
        d.queue_dropped.fetch_add(d.queue.size(), std::memory_order_relaxed);
        d.queue.clear();
    }
    Shared& s = *d.shared;
    std::unique_lock lock(s.mutex);
    s.closed = true;
    if (!s.idle.wait_for(lock, std::chrono::seconds(10), [&] { return s.delivering == 0; })) {
        d.log(false, d.tag() + ": receive() still running 10 s into stopping");
        std::abort();
    }
    if (!s.idle.wait_for(lock, std::chrono::seconds(2), [&] { return s.lookups == 0; })) {
        d.log(false, d.tag() + ": " + std::to_string(s.lookups) + " DNS lookups still running; they end on their own");
    }
    lock.unlock();
    if (d.started) {
        const Stats st = stats();
        char hops[320];
        int n = std::snprintf(hops, sizeof(hops),
                              "; %.1f MiB to the network, %.1f MiB to the guest; %llu polls (%llu timed out); guest "
                              "frames waiting over 10 ms %llu (at most %.1f ms), deliveries over 10 ms %llu (at most "
                              "%.1f ms)",
                              static_cast<double>(st.bytes_to_network) / (1 << 20),
                              static_cast<double>(st.bytes_to_guest) / (1 << 20),
                              static_cast<unsigned long long>(st.polls),
                              static_cast<unsigned long long>(st.poll_timeouts),
                              static_cast<unsigned long long>(st.late_frames),
                              static_cast<double>(st.max_frame_wait_us) / 1000,
                              static_cast<unsigned long long>(st.late_deliveries),
                              static_cast<double>(st.max_delivery_us) / 1000);
#ifdef __APPLE__
        const char* qos = "unspecified";
        switch (static_cast<qos_class_t>(d.thread_qos.load(std::memory_order_relaxed))) {
        case QOS_CLASS_USER_INTERACTIVE: qos = "user-interactive"; break;
        case QOS_CLASS_USER_INITIATED: qos = "user-initiated"; break;
        case QOS_CLASS_DEFAULT: qos = "default"; break;
        case QOS_CLASS_UTILITY: qos = "utility"; break;
        case QOS_CLASS_BACKGROUND: qos = "background"; break;
        default: break;
        }
        if (n > 0 && static_cast<size_t>(n) < sizeof(hops))
            std::snprintf(hops + n, sizeof(hops) - static_cast<size_t>(n), "; thread QoS %s", qos);
#else
        (void)n;
#endif
        d.log(false, d.tag() + " stopped: " + std::to_string(st.to_network) + " frames to the network, " +
                         std::to_string(st.to_guest) + " to the guest, " + std::to_string(st.queue_dropped + st.guest_dropped) +
                         " dropped, " + std::to_string(st.dns_answered) + " DNS answers" + hops);
    }
}

SlirpNetBackend::Stats SlirpNetBackend::stats() const
{
    const Impl& d = *impl_;
    Stats s;
    s.to_network = d.to_network.load(std::memory_order_relaxed);
    s.to_guest = d.shared->to_guest.load(std::memory_order_relaxed);
    s.queue_dropped = d.queue_dropped.load(std::memory_order_relaxed);
    s.guest_dropped = d.shared->guest_dropped.load(std::memory_order_relaxed);
    s.dns_answered = d.shared->dns_answered.load(std::memory_order_relaxed);
    s.dns_forwarded = d.dns_forwarded.load(std::memory_order_relaxed);
    s.refused = d.refused_count.load(std::memory_order_relaxed);
    s.bytes_to_network = d.bytes_to_network.load(std::memory_order_relaxed);
    s.bytes_to_guest = d.shared->bytes_to_guest.load(std::memory_order_relaxed);
    s.polls = d.polls.load(std::memory_order_relaxed);
    s.poll_timeouts = d.poll_timeouts.load(std::memory_order_relaxed);
    s.late_frames = d.late_frames.load(std::memory_order_relaxed);
    s.max_frame_wait_us = d.max_frame_wait_us.load(std::memory_order_relaxed);
    s.late_deliveries = d.shared->late_deliveries.load(std::memory_order_relaxed);
    s.max_delivery_us = d.shared->max_delivery_us.load(std::memory_order_relaxed);
    s.host_summaries = d.host_summaries.load(std::memory_order_relaxed);
    return s;
}

std::unique_ptr<HostNetBackend> make_slirp_backend(Runtime& runtime, const HostNetOptions& options, std::string* error)
{
    (void)error;
    SlirpOptions o;
    o.name = options.device;
    o.dhcp_start = options.dhcp_start;
    Runtime* rt = &runtime;
    // the adb forward (on the host's loopback, whose adbd this image runs
    // without authentication) is not the guest's to reach
    o.refused_host_ports = [rt] {
        std::vector<uint16_t> ports;
        if (const uint16_t adb = rt->adb_port()) ports.push_back(adb);
        return ports;
    };
    o.log = [rt](bool debug, const std::string& line) {
        if (debug) {
            rt->debug("%s", line.c_str());
        } else {
            rt->log("%s", line.c_str());
        }
    };
    return std::make_unique<SlirpNetBackend>(std::move(o));
}

}  // namespace van::runtime

namespace {
const van::runtime::NetBackendProvider kSlirp = {"slirp", &van::runtime::make_slirp_backend};
const van::runtime::NetBackendProvider* const kNetBackends[] = {&kSlirp, nullptr};
}  // namespace

// The build's network backends (replaces the runtime's weak, empty list)
extern "C" const van::runtime::NetBackendProvider* const* van_runtime_net_backends(void) { return kNetBackends; }
