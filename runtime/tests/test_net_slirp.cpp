// SPDX-License-Identifier: GPL-2.0-or-later
//
// The slirp network (src/net_slirp.*) without a guest: a stand-in guest
// speaks Ethernet, ARP, DHCP, DNS, ICMP, UDP and TCP to the backend, as the
// guest's virtio-net would see it, and every peer is a socket on the host's
// loopback (10.0.2.2), so the test needs no network: also bursts of
// datagrams sent back to back, each at the host's socket at once (no wake
// of the slirp thread lost), and a host port the backend refuses; the
// virtual SIM's mobile data (a guest without DHCP at the settings of the
// modem's data call: devices' AtModem); the same
// guest as a Wi-Fi station through the access point (VirtioWifi, driven as
// Linux's mac80211_hwsim: devices/tests/support/hwsim_guest.h) with the
// backend as its uplink. Bulk downloads from the host's loopback, and
// (Apple) the host connections' summaries at their close: which are
// logged, and their bytes' arrival timed at the polls. Then the options
// through Runtime::create().
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "hwsim_guest.h"
#include "net_slirp.h"
#include "van/devices/irq.h"
#include "van/devices/modem/at_modem.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/wifi_hwsim.h"
#include "van/runtime/runtime.h"

using namespace van::runtime;
namespace virtio = van::devices::virtio;
using Frame = std::vector<uint8_t>;
using Clock = std::chrono::steady_clock;

namespace {

constexpr uint32_t kHost = 0x0a000202;  // 10.0.2.2
constexpr uint32_t kDns = 0x0a000203;   // 10.0.2.3
constexpr uint8_t kGuestMac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
constexpr auto kWait = std::chrono::seconds(10);

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
uint32_t rd32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 |
           p[3];
}
void put16(Frame& f, uint16_t v)
{
    f.push_back(static_cast<uint8_t>(v >> 8));
    f.push_back(static_cast<uint8_t>(v));
}
void put32(Frame& f, uint32_t v)
{
    put16(f, static_cast<uint16_t>(v >> 16));
    put16(f, static_cast<uint16_t>(v));
}
void set16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

uint16_t csum(const uint8_t* data, size_t len, uint32_t sum = 0)
{
    for (size_t i = 0; i + 1 < len; i += 2) sum += rd16(data + i);
    if (len & 1) sum += static_cast<uint32_t>(data[len - 1]) << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

std::string ip_text(uint32_t a)
{
    return std::to_string(a >> 24) + "." + std::to_string((a >> 16) & 0xff) + "." + std::to_string((a >> 8) & 0xff) +
           "." + std::to_string(a & 0xff);
}

// A parsed IPv4 frame from the backend
struct Packet {
    Frame raw;
    uint16_t ethertype = 0;
    uint8_t proto = 0;
    uint32_t src = 0, dst = 0;
    uint16_t sport = 0, dport = 0;
    // TCP
    uint32_t seq = 0, ack = 0;
    uint8_t flags = 0;
    Frame payload;  // UDP/TCP payload, ICMP message
    bool ip_csum_ok = false;
    bool l4_csum_ok = false;
};

Packet parse(const Frame& f)
{
    Packet p;
    p.raw = f;
    if (f.size() < 14) return p;
    p.ethertype = rd16(&f[12]);
    if (p.ethertype != 0x0800 || f.size() < 34) return p;
    const uint8_t* ip = &f[14];
    const size_t ihl = static_cast<size_t>(ip[0] & 0xf) * 4;
    const size_t total = rd16(ip + 2);
    if (total < ihl || 14 + total > f.size()) return p;
    p.ip_csum_ok = csum(ip, ihl) == 0;
    p.proto = ip[9];
    p.src = rd32(ip + 12);
    p.dst = rd32(ip + 16);
    const uint8_t* l4 = ip + ihl;
    const size_t l4len = total - ihl;
    uint8_t pseudo[12];
    std::memcpy(pseudo, ip + 12, 8);
    pseudo[8] = 0;
    pseudo[9] = p.proto;
    set16(pseudo + 10, static_cast<uint16_t>(l4len));
    uint32_t psum = 0;
    for (size_t i = 0; i < 12; i += 2) psum += rd16(pseudo + i);
    if (p.proto == IPPROTO_UDP && l4len >= 8) {
        p.sport = rd16(l4);
        p.dport = rd16(l4 + 2);
        p.payload.assign(l4 + 8, l4 + std::min<size_t>(rd16(l4 + 4), l4len));
        p.l4_csum_ok = rd16(l4 + 6) == 0 || csum(l4, l4len, psum) == 0;
    } else if (p.proto == IPPROTO_TCP && l4len >= 20) {
        p.sport = rd16(l4);
        p.dport = rd16(l4 + 2);
        p.seq = rd32(l4 + 4);
        p.ack = rd32(l4 + 8);
        const size_t off = static_cast<size_t>(l4[12] >> 4) * 4;
        p.flags = l4[13];
        if (off <= l4len) p.payload.assign(l4 + off, l4 + l4len);
        p.l4_csum_ok = csum(l4, l4len, psum) == 0;
    } else if (p.proto == IPPROTO_ICMP) {
        p.payload.assign(l4, l4 + l4len);
        p.l4_csum_ok = csum(l4, l4len) == 0;
    }
    return p;
}

// The guest side: what the device would deliver, and frames it sends
class Guest final : public virtio::NetReceiver {
public:
    explicit Guest(virtio::NetBackend& backend) : backend_(backend) { backend_.attach(this); }
    ~Guest() { backend_.attach(nullptr); }

    uint32_t ip = 0x0a00020f;  // 10.0.2.15
    uint8_t gateway_mac[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

    bool receive(std::span<const uint8_t> frame) override
    {
        Frame f(frame.begin(), frame.end());
        // Answer ARP requests for our address, as the guest's kernel does
        if (f.size() >= 42 && rd16(&f[12]) == 0x0806 && rd16(&f[20]) == 1 && rd32(&f[38]) == ip) {
            Frame r;
            r.insert(r.end(), f.begin() + 6, f.begin() + 12);
            r.insert(r.end(), kGuestMac, kGuestMac + 6);
            put16(r, 0x0806);
            put16(r, 1);
            put16(r, 0x0800);
            r.push_back(6);
            r.push_back(4);
            put16(r, 2);
            r.insert(r.end(), kGuestMac, kGuestMac + 6);
            put32(r, ip);
            r.insert(r.end(), f.begin() + 22, f.begin() + 28);
            r.insert(r.end(), f.begin() + 28, f.begin() + 32);
            arp_answered.fetch_add(1);
            backend_.send(r);
            return true;
        }
        {
            std::lock_guard tap_lock(tap_mutex_);
            if (tap_ && tap_(f)) return true;
        }
        std::lock_guard lock(mutex_);
        frames_.push_back(std::move(f));
        cv_.notify_all();
        return true;
    }

    // The first frame (in order) that matches, removed; none in kWait
    std::optional<Packet> wait_for(const std::function<bool(const Packet&)>& match)
    {
        std::unique_lock lock(mutex_);
        const auto deadline = Clock::now() + kWait;
        for (;;) {
            for (auto it = frames_.begin(); it != frames_.end(); ++it) {
                Packet p = parse(*it);
                if (match(p)) {
                    frames_.erase(it);
                    return p;
                }
            }
            if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
                for (auto it = frames_.begin(); it != frames_.end(); ++it) {
                    Packet p = parse(*it);
                    if (match(p)) {
                        frames_.erase(it);
                        return p;
                    }
                }
                return std::nullopt;
            }
        }
    }

    void send_raw(const Frame& f) { backend_.send(f); }

    // Frames the tap takes (true) skip the queue; it runs on the thread
    // that delivers them. Null: none.
    void set_tap(std::function<bool(const Frame&)> tap)
    {
        std::lock_guard lock(tap_mutex_);
        tap_ = std::move(tap);
    }

    // An IPv4 frame from the guest to `dst`, protocol `proto`, with the
    // L4 bytes (their checksum filled in for UDP and TCP)
    void send_ip(uint32_t src, uint32_t dst, uint8_t proto, Frame l4, const uint8_t* dst_mac = nullptr)
    {
        Frame f;
        const uint8_t* mac = dst_mac ? dst_mac : gateway_mac;
        f.insert(f.end(), mac, mac + 6);
        f.insert(f.end(), kGuestMac, kGuestMac + 6);
        put16(f, 0x0800);
        const size_t ip_off = f.size();
        f.push_back(0x45);
        f.push_back(0);
        put16(f, static_cast<uint16_t>(20 + l4.size()));
        put16(f, ident_++);
        put16(f, 0x4000);  // DF
        f.push_back(64);
        f.push_back(proto);
        put16(f, 0);
        put32(f, src);
        put32(f, dst);
        set16(&f[ip_off + 10], csum(&f[ip_off], 20));
        if (proto == IPPROTO_UDP || proto == IPPROTO_TCP) {
            const size_t csum_at = proto == IPPROTO_UDP ? 6 : 16;
            l4[csum_at] = l4[csum_at + 1] = 0;
            uint8_t pseudo[12];
            std::memcpy(pseudo, &f[ip_off + 12], 8);
            pseudo[8] = 0;
            pseudo[9] = proto;
            set16(pseudo + 10, static_cast<uint16_t>(l4.size()));
            uint32_t psum = 0;
            for (size_t i = 0; i < 12; i += 2) psum += rd16(pseudo + i);
            uint16_t c = csum(l4.data(), l4.size(), psum);
            if (proto == IPPROTO_UDP && c == 0) c = 0xffff;
            set16(&l4[csum_at], c);
        } else if (proto == IPPROTO_ICMP) {
            l4[2] = l4[3] = 0;
            set16(&l4[2], csum(l4.data(), l4.size()));
        }
        f.insert(f.end(), l4.begin(), l4.end());
        backend_.send(f);
    }

    void send_udp(uint32_t dst, uint16_t sport, uint16_t dport, const Frame& payload, uint32_t src = 0)
    {
        Frame u;
        put16(u, sport);
        put16(u, dport);
        put16(u, static_cast<uint16_t>(8 + payload.size()));
        put16(u, 0);
        u.insert(u.end(), payload.begin(), payload.end());
        send_ip(src ? src : ip, dst, IPPROTO_UDP, std::move(u));
    }

    void send_tcp(uint32_t dst, uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack, uint8_t flags,
                  const Frame& payload = {})
    {
        Frame t;
        put16(t, sport);
        put16(t, dport);
        put32(t, seq);
        put32(t, ack);
        const bool syn = flags & 0x02;
        t.push_back(static_cast<uint8_t>((syn ? 6 : 5) << 4));
        t.push_back(flags);
        put16(t, 65535);
        put16(t, 0);
        put16(t, 0);
        if (syn) {  // MSS 1460
            t.push_back(2);
            t.push_back(4);
            put16(t, 1460);
        }
        t.insert(t.end(), payload.begin(), payload.end());
        send_ip(ip, dst, IPPROTO_TCP, std::move(t));
    }

    std::atomic<unsigned> arp_answered{0};

private:
    virtio::NetBackend& backend_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Frame> frames_;
    std::mutex tap_mutex_;
    std::function<bool(const Frame&)> tap_;  // under tap_mutex_
    std::atomic<uint16_t> ident_{1};
};

// The backend's log lines (not its debug lines), as they came
struct LogLines {
    std::mutex mutex;
    std::vector<std::string> lines;  // under mutex

    std::vector<std::string> containing(const std::string& text)
    {
        std::lock_guard lock(mutex);
        std::vector<std::string> out;
        for (const auto& l : lines)
            if (l.find(text) != std::string::npos) out.push_back(l);
        return out;
    }
};

std::unique_ptr<SlirpNetBackend> make_backend(uint32_t dhcp_start = 0x0a00020f, std::vector<uint16_t> refused = {},
                                              std::shared_ptr<LogLines> lines = nullptr)
{
    SlirpOptions o;
    o.dhcp_start = dhcp_start;
    if (!refused.empty()) o.refused_host_ports = [refused] { return refused; };
    o.log = [lines](bool debug, const std::string& line) {
        if (debug) return;
        std::fprintf(stderr, "  backend: %s\n", line.c_str());
        if (!lines) return;
        std::lock_guard lock(lines->mutex);
        lines->lines.push_back(line);
    };
    return std::make_unique<SlirpNetBackend>(std::move(o));
}

// A DHCP message from the guest (BOOTREQUEST, broadcast)
Frame dhcp_message(uint8_t type, uint32_t xid, uint32_t requested)
{
    Frame b(236, 0);
    b[0] = 1;  // BOOTREQUEST
    b[1] = 1;
    b[2] = 6;
    b[4] = static_cast<uint8_t>(xid >> 24);
    b[5] = static_cast<uint8_t>(xid >> 16);
    b[6] = static_cast<uint8_t>(xid >> 8);
    b[7] = static_cast<uint8_t>(xid);
    std::memcpy(&b[28], kGuestMac, 6);
    put32(b, 0x63825363);  // magic cookie
    b.push_back(53);
    b.push_back(1);
    b.push_back(type);
    if (requested) {
        b.push_back(50);
        b.push_back(4);
        put32(b, requested);
    }
    b.push_back(55);  // parameter request list: mask, router, DNS
    b.push_back(3);
    b.push_back(1);
    b.push_back(3);
    b.push_back(6);
    b.push_back(255);
    return b;
}

struct Dhcp {
    uint8_t type = 0;
    uint32_t xid = 0, yiaddr = 0, mask = 0, router = 0, dns = 0, server = 0, lease = 0;
};

std::optional<Dhcp> parse_dhcp(const Packet& p)
{
    if (p.proto != IPPROTO_UDP || p.sport != 67 || p.dport != 68 || p.payload.size() < 240) return std::nullopt;
    const Frame& b = p.payload;
    if (b[0] != 2 || rd32(&b[236]) != 0x63825363) return std::nullopt;
    Dhcp d;
    d.xid = rd32(&b[4]);
    d.yiaddr = rd32(&b[16]);
    for (size_t i = 240; i < b.size();) {
        const uint8_t opt = b[i];
        if (opt == 255) break;
        if (opt == 0) {
            i++;
            continue;
        }
        if (i + 2 > b.size()) break;
        const size_t len = b[i + 1];
        if (i + 2 + len > b.size()) break;
        const uint8_t* v = &b[i + 2];
        if (opt == 53 && len == 1) d.type = v[0];
        if (opt == 1 && len == 4) d.mask = rd32(v);
        if (opt == 3 && len >= 4) d.router = rd32(v);
        if (opt == 6 && len >= 4) d.dns = rd32(v);
        if (opt == 54 && len == 4) d.server = rd32(v);
        if (opt == 51 && len == 4) d.lease = rd32(v);
        i += 2 + len;
    }
    return d;
}

// DISCOVER, OFFER, REQUEST, ACK; the guest then knows the gateway's MAC
void run_dhcp(Guest& g, uint32_t want)
{
    g.ip = 0;
    g.send_udp(0xffffffff, 68, 67, dhcp_message(1, 0x1234, 0), /*src=*/0);
    auto offer = g.wait_for([](const Packet& p) { return parse_dhcp(p).has_value(); });
    REQUIRE(offer);
    CHECK(offer->ip_csum_ok && offer->l4_csum_ok);
    const Dhcp o = *parse_dhcp(*offer);
    CHECK_EQ(o.type, uint8_t{2});  // OFFER
    CHECK_EQ(o.xid, 0x1234u);
    CHECK_EQ(ip_text(o.yiaddr), ip_text(want));
    CHECK_EQ(ip_text(o.mask), std::string("255.255.255.0"));
    CHECK_EQ(ip_text(o.router), ip_text(kHost));
    CHECK_EQ(ip_text(o.dns), ip_text(kDns));
    CHECK_EQ(ip_text(o.server), ip_text(kHost));
    CHECK(o.lease > 0);
    g.send_udp(0xffffffff, 68, 67, dhcp_message(3, 0x1235, o.yiaddr), /*src=*/0);
    auto ack = g.wait_for([](const Packet& p) { return parse_dhcp(p).has_value(); });
    REQUIRE(ack);
    const Dhcp a = *parse_dhcp(*ack);
    CHECK_EQ(a.type, uint8_t{5});  // ACK
    CHECK_EQ(ip_text(a.yiaddr), ip_text(want));
    std::memcpy(g.gateway_mac, ack->raw.data() + 6, 6);
    g.ip = a.yiaddr;
}

// A DNS query of one question
Frame dns_query(uint16_t id, const std::string& name, uint16_t qtype, bool edns = false)
{
    Frame m;
    put16(m, id);
    put16(m, 0x0100);  // RD
    put16(m, 1);
    put16(m, 0);
    put16(m, 0);
    put16(m, edns ? 1 : 0);
    size_t start = 0;
    while (start <= name.size()) {
        const size_t dot = name.find('.', start);
        const std::string label = name.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        m.push_back(static_cast<uint8_t>(label.size()));
        m.insert(m.end(), label.begin(), label.end());
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    m.push_back(0);
    put16(m, qtype);
    put16(m, 1);
    if (edns) {  // an OPT record, as Android's resolver sends
        m.push_back(0);
        put16(m, 41);
        put16(m, 1232);
        put32(m, 0);
        put16(m, 0);
    }
    return m;
}

struct DnsAnswer {
    uint16_t id = 0, flags = 0, ancount = 0;
    std::vector<uint32_t> a;
};

std::optional<DnsAnswer> parse_dns(const Packet& p)
{
    if (p.proto != IPPROTO_UDP || p.sport != 53 || p.payload.size() < 12) return std::nullopt;
    const Frame& m = p.payload;
    DnsAnswer d;
    d.id = rd16(&m[0]);
    d.flags = rd16(&m[2]);
    d.ancount = rd16(&m[6]);
    size_t off = 12;
    for (unsigned q = 0; q < rd16(&m[4]); q++) {
        while (off < m.size() && m[off] != 0) off += m[off] + 1;
        off += 5;
    }
    for (unsigned i = 0; i < d.ancount && off + 12 <= m.size(); i++) {
        if ((m[off] & 0xc0) == 0xc0) {
            off += 2;
        } else {
            while (off < m.size() && m[off] != 0) off += m[off] + 1;
            off++;
        }
        const uint16_t type = rd16(&m[off]);
        const uint16_t rdlen = rd16(&m[off + 8]);
        if (type == 1 && rdlen == 4 && off + 14 <= m.size()) d.a.push_back(rd32(&m[off + 10]));
        off += 10 + rdlen;
    }
    return d;
}

// A socket on the host's loopback, port chosen by the system
int bound_socket(int type, uint16_t& port)
{
    const int s = ::socket(AF_INET, type, 0);
    if (s < 0) return -1;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(sa);
    if (::bind(s, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 ||
        (type == SOCK_STREAM && ::listen(s, 4) != 0) ||
        ::getsockname(s, reinterpret_cast<sockaddr*>(&sa), &len) != 0) {
        ::close(s);
        return -1;
    }
    port = ntohs(sa.sin_port);
    return s;
}

bool readable(int fd, int ms)
{
    pollfd p{fd, POLLIN, 0};
    return ::poll(&p, 1, ms) == 1;
}

// The stand-in guest as a Wi-Fi station: its Ethernet frames go out as
// 802.11 data frames of the station through the radio (to the access
// point), the radio's data frames come back as Ethernet, from a thread
// that reaps the rx ring as the driver's rx work does
class RadioLink final : public virtio::NetBackend {
public:
    RadioLink(van_test::wifi::GuestRadio& radio, const uint8_t* sta) : radio_(radio), sta_(sta) {}
    ~RadioLink() override { stop(); }

    void attach(virtio::NetReceiver* receiver) override
    {
        std::lock_guard lock(mutex_);
        receiver_ = receiver;
    }
    void send(std::span<const uint8_t> eth) override
    {
        if (eth.size() < 14) return;
        const Frame payload(eth.begin() + 14, eth.end());
        const uint16_t type = rd16(&eth[12]);
        std::lock_guard lock(tx_mutex_);
        radio_.send_frame(van_test::wifi::data_frame(eth.data(), type, payload, false, sta_));
    }
    void start()
    {
        thread_ = std::thread([this] {
            while (!stop_.load()) {
                for (const Frame& f : radio_.frames(radio_.receive())) {
                    const auto e = van_test::wifi::to_ethernet(f);
                    if (!e) continue;
                    virtio::NetReceiver* r = nullptr;
                    {
                        std::lock_guard lock(mutex_);
                        r = receiver_;
                    }
                    if (r) r->receive(*e);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
    }
    // Before the receiver goes
    void stop()
    {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
    }

private:
    van_test::wifi::GuestRadio& radio_;
    const uint8_t* sta_;
    std::mutex mutex_;
    virtio::NetReceiver* receiver_ = nullptr;
    std::mutex tx_mutex_;  // the radio's tx ring: the test's thread and the ARP answers of the reaper's
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

}  // namespace

TEST(dhcp_offers_the_first_address_with_router_and_dns)
{
    auto b = make_backend();
    std::string err;
    REQUIRE(b->start(&err));
    Guest g(*b);
    run_dhcp(g, 0x0a00020f);
    b->stop();
}

TEST(dhcp_start_is_an_option)
{
    auto b = make_backend(0x0a000210);  // 10.0.2.16, the Wi-Fi's
    std::string err;
    REQUIRE(b->start(&err));
    Guest g(*b);
    run_dhcp(g, 0x0a000210);
    b->stop();
}

// The virtual SIM's mobile data (devices' AtModem; runtime/README.md, Host
// bridges): the radio HAL sets the modem's data call settings on eth0, so
// virtio-net's backend gets a guest that never asks DHCP. With the
// settings of AT+CGCONTRDP read as the HAL reads them, the gateway answers
// ARP, the DNS server it names answers from the host's resolver, and a
// TCP connection through the gateway reaches the host
TEST(mobile_data_with_the_modems_settings)
{
    van::devices::modem::AtModem modem(van::devices::modem::AtModem::Options{true});
    modem.reply("AT+CFUN=1");
    REQUIRE(modem.reply("AT+CGDCONT=1,\"IP\",\"phone\",,0,0") == "\rOK\r");
    const std::string rdp = modem.reply("AT+CGCONTRDP=1");
    // "+CGCONTRDP: <cid>,<bearer>,"<apn>",<address>/<prefix>,<gateway>,<dns>"
    const std::string tag = "\r+CGCONTRDP: ";
    REQUIRE(rdp.rfind(tag, 0) == 0);
    const std::string line = rdp.substr(tag.size(), rdp.find('\r', tag.size()) - tag.size());
    std::vector<std::string> f;
    for (size_t b = 0;;) {
        const size_t e = line.find(',', b);
        f.push_back(line.substr(b, e == std::string::npos ? std::string::npos : e - b));
        if (e == std::string::npos) break;
        b = e + 1;
    }
    REQUIRE(f.size() == 6);
    auto addr = [](const std::string& s) {
        in_addr a{};
        return ::inet_pton(AF_INET, s.c_str(), &a) == 1 ? ntohl(a.s_addr) : 0u;
    };
    const size_t slash = f[3].find('/');
    REQUIRE(slash != std::string::npos);
    const uint32_t ip = addr(f[3].substr(0, slash));
    const uint32_t gateway = addr(f[4]);
    const uint32_t dns = addr(f[5]);
    CHECK_EQ(f[3].substr(slash + 1), std::string("24"));
    CHECK_EQ(ip_text(ip), std::string("10.0.2.15"));
    CHECK_EQ(gateway, kHost);
    CHECK_EQ(dns, kDns);

    uint16_t port = 0;
    const int ls = bound_socket(SOCK_STREAM, port);
    REQUIRE(ls >= 0);
    auto b = make_backend();  // virtio-net's: DHCP from 10.0.2.15
    std::string err;
    REQUIRE(b->start(&err));
    {
        Guest g(*b);
        g.ip = ip;
        // the gateway's ARP, as the guest's kernel asks before its first packet
        Frame a;
        for (int i = 0; i < 6; i++) a.push_back(0xff);
        a.insert(a.end(), kGuestMac, kGuestMac + 6);
        put16(a, 0x0806);
        put16(a, 1);
        put16(a, 0x0800);
        a.push_back(6);
        a.push_back(4);
        put16(a, 1);
        a.insert(a.end(), kGuestMac, kGuestMac + 6);
        put32(a, ip);
        for (int i = 0; i < 6; i++) a.push_back(0);
        put32(a, gateway);
        g.send_raw(a);
        auto r = g.wait_for([&](const Packet& p) {
            return p.ethertype == 0x0806 && p.raw.size() >= 42 && rd16(&p.raw[20]) == 2 && rd32(&p.raw[28]) == gateway;
        });
        REQUIRE(r);
        std::memcpy(g.gateway_mac, r->raw.data() + 22, 6);
        // DNS to the server the modem named
        g.send_udp(dns, 40011, 53, dns_query(0x5151, "localhost", 1));
        auto d = g.wait_for([](const Packet& p) { return parse_dns(p).has_value(); });
        REQUIRE(d);
        CHECK_EQ(d->dst, ip);
        const auto answer = parse_dns(*d);
        REQUIRE(answer.has_value() && !answer->a.empty());
        CHECK_EQ(ip_text(answer->a[0]), ip_text(kHost));
        // TCP through the gateway to the host's listener: its SYN|ACK
        g.send_tcp(gateway, 40210, port, 7000, 0, 0x02);
        auto synack = g.wait_for([&](const Packet& p) { return p.proto == IPPROTO_TCP && p.dport == 40210; });
        REQUIRE(synack);
        CHECK_EQ(synack->dst, ip);
        CHECK_EQ(synack->flags & 0x12, 0x12);
        CHECK_EQ(synack->ack, 7001u);
        REQUIRE(readable(ls, 10000));
        const int c = ::accept(ls, nullptr, nullptr);
        CHECK(c >= 0);
        if (c >= 0) ::close(c);
        g.send_tcp(gateway, 40210, port, 7001, synack->seq + 1, 0x04);  // RST
        b->stop();
    }
    ::close(ls);
}

TEST(arp_and_ping_of_the_gateway_and_the_dns_address)
{
    auto b = make_backend();
    std::string err;
    REQUIRE(b->start(&err));
    Guest g(*b);
    // ARP who-has 10.0.2.2 and 10.0.2.3
    for (uint32_t target : {kHost, kDns}) {
        Frame a;
        for (int i = 0; i < 6; i++) a.push_back(0xff);
        a.insert(a.end(), kGuestMac, kGuestMac + 6);
        put16(a, 0x0806);
        put16(a, 1);
        put16(a, 0x0800);
        a.push_back(6);
        a.push_back(4);
        put16(a, 1);
        a.insert(a.end(), kGuestMac, kGuestMac + 6);
        put32(a, g.ip);
        for (int i = 0; i < 6; i++) a.push_back(0);
        put32(a, target);
        g.send_raw(a);
        auto r = g.wait_for([&](const Packet& p) {
            return p.ethertype == 0x0806 && p.raw.size() >= 42 && rd16(&p.raw[20]) == 2 && rd32(&p.raw[28]) == target;
        });
        REQUIRE(r);
        CHECK(std::memcmp(r->raw.data(), kGuestMac, 6) == 0);
        if (target == kHost) std::memcpy(g.gateway_mac, r->raw.data() + 22, 6);
    }
    // ICMP echo to each: answered with the same id, sequence and data
    for (uint32_t target : {kHost, kDns}) {
        Frame e = {8, 0, 0, 0, 0x12, 0x34, 0x00, 0x07};
        for (int i = 0; i < 56; i++) e.push_back(static_cast<uint8_t>(i));
        g.send_ip(g.ip, target, IPPROTO_ICMP, e);
        auto r = g.wait_for([&](const Packet& p) { return p.proto == IPPROTO_ICMP && p.src == target; });
        REQUIRE(r);
        CHECK(r->ip_csum_ok && r->l4_csum_ok);
        CHECK_EQ(r->dst, g.ip);
        REQUIRE(r->payload.size() == e.size());
        CHECK_EQ(r->payload[0], uint8_t{0});  // echo reply
        CHECK(std::equal(e.begin() + 4, e.end(), r->payload.begin() + 4));
    }
    b->stop();
}

TEST(dns_of_a_local_name_from_the_host_resolver)
{
    auto b = make_backend();
    std::string err;
    REQUIRE(b->start(&err));
    Guest g(*b);
    run_dhcp(g, 0x0a00020f);
    // A of localhost: the host's loopback, as the guest reaches it
    g.send_udp(kDns, 40001, 53, dns_query(0x4242, "localhost", 1));
    auto r = g.wait_for([](const Packet& p) { return parse_dns(p).has_value(); });
    REQUIRE(r);
    CHECK(r->ip_csum_ok && r->l4_csum_ok);
    CHECK_EQ(r->src, kDns);
    CHECK_EQ(r->dport, uint16_t{40001});
    CHECK(std::memcmp(r->raw.data(), kGuestMac, 6) == 0);
    const auto a = parse_dns(*r);
    REQUIRE(a.has_value());
    CHECK_EQ(a->id, uint16_t{0x4242});
    CHECK_EQ(a->flags & 0x800f, 0x8000);  // a response, NOERROR
    CHECK(a->flags & 0x0100);             // RD echoed
    REQUIRE(a->a.size() >= 1);
    CHECK_EQ(ip_text(a->a[0]), ip_text(kHost));
    // AAAA (with EDNS, as Android asks): empty, NOERROR; a query to the
    // gateway's address is answered from there
    g.send_udp(kHost, 40002, 53, dns_query(0x4343, "LocalHost", 28, true));
    r = g.wait_for([](const Packet& p) { return parse_dns(p).has_value(); });
    REQUIRE(r);
    CHECK_EQ(r->src, kHost);
    const auto aaaa = parse_dns(*r);
    REQUIRE(aaaa.has_value());
    CHECK_EQ(aaaa->id, uint16_t{0x4343});
    CHECK_EQ(aaaa->flags & 0x800f, 0x8000);
    CHECK_EQ(aaaa->ancount, uint16_t{0});
    CHECK(b->stats().dns_answered >= 2);
    b->stop();
}

TEST(udp_to_a_host_socket_and_back)
{
    uint16_t port = 0;
    const int s = bound_socket(SOCK_DGRAM, port);
    REQUIRE(s >= 0);
    auto b = make_backend();
    std::string err;
    REQUIRE(b->start(&err));
    Guest g(*b);
    run_dhcp(g, 0x0a00020f);
    const std::string ping = "ping over udp";
    g.send_udp(kHost, 40100, port, Frame(ping.begin(), ping.end()));
    REQUIRE(readable(s, 10000));
    char buf[256];
    sockaddr_in from{};
    socklen_t flen = sizeof(from);
    const ssize_t n = ::recvfrom(s, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &flen);
    REQUIRE(n == static_cast<ssize_t>(ping.size()));
    CHECK(std::string(buf, static_cast<size_t>(n)) == ping);
    const std::string pong = "pong";
    REQUIRE(::sendto(s, pong.data(), pong.size(), 0, reinterpret_cast<sockaddr*>(&from), flen) ==
            static_cast<ssize_t>(pong.size()));
    auto r = g.wait_for([&](const Packet& p) { return p.proto == IPPROTO_UDP && p.dport == 40100; });
    REQUIRE(r);
    CHECK(r->ip_csum_ok && r->l4_csum_ok);
    CHECK_EQ(r->src, kHost);
    CHECK_EQ(r->sport, port);
    CHECK(std::string(r->payload.begin(), r->payload.end()) == pong);
    b->stop();
    ::close(s);
}

TEST(tcp_to_a_host_listener_both_ways)
{
    uint16_t port = 0;
    const int ls = bound_socket(SOCK_STREAM, port);
    REQUIRE(ls >= 0);
    const std::string request = "GET / HTTP/1.0\r\n\r\n";
    std::string reply(20000, 'x');  // more than one segment and window
    for (size_t i = 0; i < reply.size(); i++) reply[i] = static_cast<char>('a' + i % 26);
    std::atomic<bool> server_ok{false};
    std::thread server([&] {
        if (!readable(ls, 10000)) return;
        const int c = ::accept(ls, nullptr, nullptr);
        if (c < 0) return;
        std::string got;
        while (got.size() < request.size() && readable(c, 10000)) {
            char buf[256];
            const ssize_t n = ::recv(c, buf, sizeof(buf), 0);
            if (n <= 0) break;
            got.append(buf, static_cast<size_t>(n));
        }
        server_ok = got == request;
        size_t off = 0;
        while (off < reply.size()) {
            const ssize_t n = ::send(c, reply.data() + off, reply.size() - off, 0);
            if (n <= 0) break;
            off += static_cast<size_t>(n);
        }
        ::close(c);
    });

    auto b = make_backend();
    std::string err;
    REQUIRE(b->start(&err));
    {
        Guest g(*b);
        run_dhcp(g, 0x0a00020f);
        const uint16_t sport = 40200;
        uint32_t seq = 1000;
        g.send_tcp(kHost, sport, port, seq, 0, 0x02);  // SYN
        auto synack = g.wait_for([&](const Packet& p) { return p.proto == IPPROTO_TCP && p.dport == sport; });
        REQUIRE(synack);
        CHECK(synack->ip_csum_ok && synack->l4_csum_ok);
        CHECK_EQ(synack->flags & 0x12, 0x12);  // SYN|ACK
        CHECK_EQ(synack->ack, seq + 1);
        seq++;
        uint32_t ack = synack->seq + 1;
        g.send_tcp(kHost, sport, port, seq, ack, 0x10);  // ACK
        g.send_tcp(kHost, sport, port, seq, ack, 0x18, Frame(request.begin(), request.end()));  // PSH|ACK
        seq += static_cast<uint32_t>(request.size());
        std::string got;
        bool fin = false;
        const auto deadline = Clock::now() + kWait;
        while (!fin && Clock::now() < deadline) {
            auto p = g.wait_for([&](const Packet& q) { return q.proto == IPPROTO_TCP && q.dport == sport; });
            if (!p) break;
            CHECK(p->l4_csum_ok);
            if (p->seq == ack && !p->payload.empty()) {
                got.append(p->payload.begin(), p->payload.end());
                ack += static_cast<uint32_t>(p->payload.size());
            }
            if ((p->flags & 0x01) && p->seq + p->payload.size() == ack) {  // FIN in order
                ack++;
                fin = true;
            }
            g.send_tcp(kHost, sport, port, seq, ack, 0x10);  // ACK what arrived in order
        }
        CHECK(fin);
        CHECK_EQ(got.size(), reply.size());
        CHECK(got == reply);
        g.send_tcp(kHost, sport, port, seq, ack, 0x11);  // FIN|ACK
        auto last = g.wait_for([&](const Packet& p) {
            return p.proto == IPPROTO_TCP && p.dport == sport && (p.flags & 0x10) && p.ack == seq + 1;
        });
        CHECK(last.has_value());
        server.join();
        CHECK(server_ok.load());
        b->stop();
    }
    ::close(ls);
}

// Bursts of 200 datagrams, sent back to back, so that sends land while the
// slirp thread takes the last ones: in each burst no datagram waits more
// than 250 ms after the one before it (or the first after the burst's
// start), none lost (200 small datagrams fit the receive buffer Linux
// allows, net.core.rmem_max). A wake the thread lost (its flag left set
// with nothing in the pipe) holds the rest of a burst until the poll's
// timeout (about 0.5 s, libslirp's slow timer, up to 1 s); the gaps, not
// the burst's time, so that a slow build (ASan) passes.
TEST(bursts_reach_the_host_at_once)
{
    constexpr unsigned kRounds = 10, kFrames = 200;
    uint16_t port = 0;
    const int s = bound_socket(SOCK_DGRAM, port);
    REQUIRE(s >= 0);
    const int big = 8 << 20;
    ::setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
    auto b = make_backend();
    std::string err;
    REQUIRE(b->start(&err));
    {
        Guest g(*b);
        run_dhcp(g, 0x0a00020f);
        int64_t worst_gap_us = 0, worst_burst_us = 0;
        unsigned slow = 0, lost = 0;
        for (unsigned round = 0; round < kRounds; round++) {
            std::vector<Clock::time_point> arrivals;
            arrivals.reserve(kFrames);
            std::thread receiver([&] {
                const auto deadline = Clock::now() + std::chrono::seconds(5);
                std::vector<bool> seen(kFrames, false);
                while (arrivals.size() < kFrames && Clock::now() < deadline) {
                    if (!readable(s, 100)) continue;
                    uint8_t buf[16];
                    if (::recv(s, buf, sizeof(buf), 0) != 3 || buf[0] != round) continue;
                    const unsigned i = buf[1] | unsigned{buf[2]} << 8;
                    if (i < kFrames && !seen[i]) {
                        seen[i] = true;
                        arrivals.push_back(Clock::now());
                    }
                }
            });
            const auto t0 = Clock::now();
            for (unsigned i = 0; i < kFrames; i++) {
                g.send_udp(kHost, 40300, port,
                           Frame{static_cast<uint8_t>(round), static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8)});
            }
            receiver.join();
            auto last = t0;
            int64_t gap_us = 0;
            for (const auto& t : arrivals) {
                gap_us = std::max<int64_t>(gap_us, std::chrono::duration_cast<std::chrono::microseconds>(t - last).count());
                last = t;
            }
            worst_gap_us = std::max(worst_gap_us, gap_us);
            worst_burst_us =
                std::max<int64_t>(worst_burst_us, std::chrono::duration_cast<std::chrono::microseconds>(last - t0).count());
            slow += gap_us > 250000;
            lost += kFrames - static_cast<unsigned>(arrivals.size());
        }
        std::fprintf(stderr,
                     "  %u bursts of %u datagrams: the longest wait %lld us, the slowest burst %lld us, %u bursts "
                     "with a wait over 250 ms, %u lost\n",
                     kRounds, kFrames, static_cast<long long>(worst_gap_us), static_cast<long long>(worst_burst_us),
                     slow, lost);
        CHECK_EQ(slow, 0u);
        CHECK_EQ(lost, 0u);
    }
    b->stop();
    ::close(s);
}

// A host port the backend refuses (the runtime's adb forward): the guest's
// SYN goes nowhere, counted, while another port of the host connects
TEST(a_refused_host_port)
{
    uint16_t refused_port = 0, open_port = 0;
    const int refused = bound_socket(SOCK_STREAM, refused_port);
    const int open = bound_socket(SOCK_STREAM, open_port);
    REQUIRE(refused >= 0 && open >= 0);
    auto b = make_backend(0x0a00020f, {refused_port});
    std::string err;
    REQUIRE(b->start(&err));
    {
        Guest g(*b);
        run_dhcp(g, 0x0a00020f);
        g.send_tcp(kHost, 40400, refused_port, 1000, 0, 0x02);  // SYN
        g.send_tcp(kHost, 40401, open_port, 2000, 0, 0x02);
        auto synack = g.wait_for([&](const Packet& p) { return p.proto == IPPROTO_TCP && p.dport == 40401; });
        REQUIRE(synack);
        CHECK_EQ(synack->flags & 0x12, 0x12);
        CHECK(readable(open, 2000));
        CHECK(!readable(refused, 1000));  // no connection reached it
        CHECK_EQ(b->stats().refused, uint64_t{1});
    }
    b->stop();
    ::close(refused);
    ::close(open);
}

// A Wi-Fi station through the access point with the backend as its
// uplink (DHCP from 10.0.2.16, the Wi-Fi's): its lease, the host's
// resolver, a connection to a listener on the host's loopback through
// 10.0.2.2; then the radio's transport goes while the backend runs
TEST(wifi_station_through_the_access_point)
{
    uint16_t port = 0;
    const int ls = bound_socket(SOCK_STREAM, port);
    REQUIRE(ls >= 0);
    auto b = make_backend(0x0a000210);
    std::string err;
    REQUIRE(b->start(&err));
    van_test::FakeGuest mem(16 << 20);
    van::devices::IrqController irqs;
    virtio::VirtioWifi dev(b.get(), nullptr);
    auto t = std::make_unique<virtio::VirtioMmioTransport>(mem.memory, van::devices::IrqLine(&irqs, 70), &dev);
    van_test::wifi::GuestRadio radio(*t, mem);
    REQUIRE(radio.probe());
    REQUIRE(radio.associate(kGuestMac));
    {
        RadioLink link(radio, kGuestMac);
        Guest g(link);
        link.start();
        run_dhcp(g, 0x0a000210);
        g.send_udp(kDns, 40011, 53, dns_query(0x5151, "localhost", 1));
        auto r = g.wait_for([](const Packet& p) { return parse_dns(p).has_value(); });
        REQUIRE(r);
        const auto a = parse_dns(*r);
        REQUIRE(a.has_value() && !a->a.empty());
        CHECK_EQ(ip_text(a->a[0]), ip_text(kHost));
        g.send_tcp(kHost, 40500, port, 3000, 0, 0x02);  // SYN
        auto synack = g.wait_for([&](const Packet& p) { return p.proto == IPPROTO_TCP && p.dport == 40500; });
        REQUIRE(synack);
        CHECK_EQ(synack->flags & 0x12, 0x12);
        CHECK(readable(ls, 5000));
        link.stop();
    }
    const virtio::VirtioWifi::Stats s = dev.stats();
    CHECK(s.associated);
    CHECK(s.to_uplink >= 4);    // DISCOVER, REQUEST, the query, the SYN
    CHECK(s.from_uplink >= 4);  // OFFER, ACK, the answer, the SYN-ACK
    CHECK_EQ(radio.malformed, 0u);
    // the transport goes: the device detaches from the backend first
    t.reset();
    CHECK(b->stats().to_guest >= 4);
    b->stop();
    ::close(ls);
}

// What the host's listener sends for a request: `bytes` as fast as the
// connection takes them, or (piece set) in pieces of `piece` bytes, the
// first `before` after the request and one each `gap`; it closes the
// connection once `open` passed from its accept, at the earliest
struct Serve {
    size_t bytes = 0;
    size_t piece = 0;
    std::chrono::milliseconds before{0};
    std::chrono::milliseconds gap{0};
    std::chrono::milliseconds open{0};
};

Serve all_at_once(size_t bytes)
{
    Serve s;
    s.bytes = bytes;
    return s;
}

// A bulk download through 10.0.2.2 from a listener on the host's loopback
// that serves `serve` (Serve): the stand-in
// guest takes the connection's segments on the thread that delivers them,
// as the guest's TCP does (in order, each acknowledged at once with a
// window of 64 KiB, whatever arrives out of order acknowledged again with
// the next byte it wants); the payload's rate from the request to the FIN
struct BulkResult {
    uint64_t bytes = 0;
    double seconds = 0;
    bool fin = false;
    bool intact = false;
    double mb_per_s() const { return seconds > 0 ? static_cast<double>(bytes) / seconds / 1e6 : 0; }
};

BulkResult bulk_download(Guest& g, uint16_t sport, const Serve& serve, std::chrono::seconds limit)
{
    const size_t bytes = serve.bytes;
    BulkResult res;
    uint16_t port = 0;
    const int ls = bound_socket(SOCK_STREAM, port);
    if (ls < 0) return res;
    // the listener sends this pattern over and over
    std::vector<uint8_t> chunk(64 * 1024);
    for (size_t i = 0; i < chunk.size(); i++) chunk[i] = static_cast<uint8_t>(i * 7);
    // the listener's connection, shut down once the wait is over (a
    // stalled backend leaves its send() blocked)
    std::mutex conn_mutex;
    int conn = -1;  // under conn_mutex
    std::thread server([&] {
        if (!readable(ls, 10000)) return;
        const int c = ::accept(ls, nullptr, nullptr);
        if (c < 0) return;
        const auto accepted = Clock::now();
        int flags = 0;
#ifdef SO_NOSIGPIPE
        const int one = 1;
        ::setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
        flags = MSG_NOSIGNAL;
#endif
        {
            std::lock_guard lock(conn_mutex);
            conn = c;
        }
        char req[64];
        if (readable(c, 10000) && ::recv(c, req, sizeof(req), 0) > 0) {
            if (serve.piece) std::this_thread::sleep_for(serve.before);
            size_t off = 0;
            while (off < bytes) {
                size_t want = std::min(chunk.size() - off % chunk.size(), bytes - off);
                if (serve.piece) want = std::min(want, serve.piece - off % serve.piece);
                const ssize_t n = ::send(c, chunk.data() + off % chunk.size(), want, flags);
                if (n <= 0) break;
                off += static_cast<size_t>(n);
                if (serve.piece && off % serve.piece == 0 && off < bytes) std::this_thread::sleep_for(serve.gap);
            }
            std::this_thread::sleep_until(accepted + serve.open);
        }
        std::lock_guard lock(conn_mutex);
        ::close(c);
        conn = -1;
    });

    std::mutex m;
    std::condition_variable cv;
    uint32_t seq = 5000, ack = 0;
    bool synced = false, fin = false, intact = true;
    uint64_t got = 0;
    Clock::time_point t_fin;
    g.set_tap([&](const Frame& f) {
        const Packet p = parse(f);
        if (p.proto != IPPROTO_TCP || p.dport != sport) return false;
        std::lock_guard lock(m);
        if (!synced) {
            if ((p.flags & 0x12) != 0x12) return true;
            synced = true;
            ack = p.seq + 1;
            cv.notify_all();
            return true;
        }
        if (fin) return true;
        if (p.seq == ack && !p.payload.empty()) {
            // the pattern at this offset, in at most two pieces
            for (size_t done = 0; done < p.payload.size() && intact;) {
                const size_t at = (got + done) % chunk.size();
                const size_t n = std::min(chunk.size() - at, p.payload.size() - done);
                intact = std::memcmp(p.payload.data() + done, chunk.data() + at, n) == 0;
                done += n;
            }
            got += p.payload.size();
            ack += static_cast<uint32_t>(p.payload.size());
        }
        if ((p.flags & 0x01) && p.seq + p.payload.size() == ack) {  // the FIN, in order
            ack++;
            fin = true;
            t_fin = Clock::now();
            cv.notify_all();
        }
        g.send_tcp(kHost, sport, port, seq, ack, 0x10);  // ACK the next byte wanted
        return true;
    });
    g.send_tcp(kHost, sport, port, seq, 0, 0x02);  // SYN
    {
        std::unique_lock lock(m);
        cv.wait_for(lock, kWait, [&] { return synced; });
    }
    if (synced) {
        seq++;
        uint32_t a;
        {
            std::lock_guard lock(m);
            a = ack;
        }
        const std::string request = "GET\r\n";
        const auto t0 = Clock::now();
        g.send_tcp(kHost, sport, port, seq, a, 0x18, Frame(request.begin(), request.end()));  // PSH|ACK
        seq += static_cast<uint32_t>(request.size());
        std::unique_lock lock(m);
        cv.wait_for(lock, limit, [&] { return fin; });
        res.bytes = got;
        res.fin = fin;
        res.intact = intact && got == bytes;
        res.seconds = std::chrono::duration<double>((fin ? t_fin : Clock::now()) - t0).count();
        a = ack;
        lock.unlock();
        g.send_tcp(kHost, sport, port, seq, a, 0x11);  // FIN|ACK
    }
    g.set_tap(nullptr);
    {
        std::lock_guard lock(conn_mutex);
        if (conn >= 0) ::shutdown(conn, SHUT_RDWR);
    }
    server.join();
    ::close(ls);
    return res;
}

// AddressSanitizer: libslirp's if_encap() has a 64 KiB frame buffer on the
// stack, which its fake stacks (use after return) make cost milliseconds
// per frame to the guest, on the slirp thread
#if defined(__SANITIZE_ADDRESS__)
constexpr bool kAddressSanitizer = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr bool kAddressSanitizer = true;
#else
constexpr bool kAddressSanitizer = false;
#endif
#else
constexpr bool kAddressSanitizer = false;
#endif

// The backend's per-hop counters after a bulk download: the bytes reached
// the guest, at most 10% of the guest's frames waited over 10 ms for the
// slirp thread (a wake that waits for the poll made half of them late; a
// Mac at a load average of 139, 6%; not under AddressSanitizer), and
// (Apple) the host connection was summarized at its close
void check_hops(const SlirpNetBackend::Stats& st, size_t bytes)
{
    CHECK(st.bytes_to_guest >= bytes);
    CHECK(st.bytes_to_network > 0);
    CHECK(st.polls > 0);
    if (!kAddressSanitizer) CHECK(st.late_frames * 10 <= st.to_network);
#if defined(__APPLE__)
    CHECK(st.host_summaries >= 1);
#endif
}

// The guest's downloads are not held back by the backend: 16 MiB from the
// host's loopback through 10.0.2.2 at more than 1 MB/s, intact, directly
// (virtio-net) and through the access point (the Wi-Fi), each within 15 s.
// Optimized builds measure hundreds of MB/s directly and tens through the
// stand-in radio (its reaper sleeps 1 ms between rounds), ThreadSanitizer
// 8 or more, a debug build on a Mac at a load average of 139 2.3 through
// the radio; a frame that waits for the slirp thread's next poll timeout,
// or a host socket read only at libslirp's timers, makes it 0.2 MB/s or
// less. Under AddressSanitizer 512 KiB, intact, without the rate, each
// within 60 s (1 MiB took 10.5-11.8 s there)
TEST(bulk_tcp_from_the_host)
{
    constexpr size_t kBytes = kAddressSanitizer ? 512 << 10 : 16 << 20;
    constexpr double kMinMBps = kAddressSanitizer ? 0 : 1;
    const auto limit = std::chrono::seconds(kAddressSanitizer ? 60 : 15);
    {
        auto b = make_backend();
        std::string err;
        REQUIRE(b->start(&err));
        Guest g(*b);
        run_dhcp(g, 0x0a00020f);
        const BulkResult r = bulk_download(g, 40600, all_at_once(kBytes), limit);
        std::fprintf(stderr, "  virtio-net: %llu bytes in %.3f s, %.1f MB/s%s%s\n",
                     static_cast<unsigned long long>(r.bytes), r.seconds, r.mb_per_s(), r.fin ? "" : ", no FIN",
                     r.intact ? "" : ", NOT intact");
        CHECK(r.fin);
        CHECK(r.intact);
        CHECK(r.mb_per_s() > kMinMBps);
        b->stop();
        check_hops(b->stats(), kBytes);
    }
    {
        auto b = make_backend(0x0a000210);
        std::string err;
        REQUIRE(b->start(&err));
        van_test::FakeGuest mem(64 << 20);
        van::devices::IrqController irqs;
        virtio::VirtioWifi dev(b.get(), nullptr);
        auto t = std::make_unique<virtio::VirtioMmioTransport>(mem.memory, van::devices::IrqLine(&irqs, 70), &dev);
        van_test::wifi::GuestRadio radio(*t, mem);
        REQUIRE(radio.probe());
        REQUIRE(radio.associate(kGuestMac));
        {
            RadioLink link(radio, kGuestMac);
            Guest g(link);
            link.start();
            run_dhcp(g, 0x0a000210);
            const BulkResult r = bulk_download(g, 40601, all_at_once(kBytes), limit);
            link.stop();
            const virtio::VirtioWifi::Stats s = dev.stats();
            std::fprintf(stderr,
                         "  wifi: %llu bytes in %.3f s, %.1f MB/s%s%s; radio: %llu messages to it, %llu dropped\n",
                         static_cast<unsigned long long>(r.bytes), r.seconds, r.mb_per_s(), r.fin ? "" : ", no FIN",
                         r.intact ? "" : ", NOT intact", static_cast<unsigned long long>(s.rx_messages),
                         static_cast<unsigned long long>(s.rx_dropped));
            CHECK(r.fin);
            CHECK(r.intact);
            CHECK(r.mb_per_s() > kMinMBps);
        }
        t.reset();
        b->stop();
        check_hops(b->stats(), kBytes);
    }
}

#if defined(__APPLE__) && defined(TCP_CONNECTION_INFO)
// A download through a backend of its own that logs to `lines`, then the
// backend stopped: the host connection's summary lines
std::vector<std::string> summarized(const Serve& serve, uint16_t sport)
{
    auto lines = std::make_shared<LogLines>();
    auto b = make_backend(0x0a00020f, {}, lines);
    std::string err;
    if (!b->start(&err)) return {"start: " + err};
    Guest g(*b);
    run_dhcp(g, 0x0a00020f);
    const BulkResult r = bulk_download(g, sport, serve, std::chrono::seconds(30));
    CHECK(r.fin);
    CHECK(r.intact);
    b->stop();
    const auto found = lines->containing(": a host connection received");
    CHECK_EQ(b->stats().host_summaries, found.size());
    return found;
}

// The number after `key` in a summary line (-1: none)
double number_after(const std::string& line, const std::string& key)
{
    const size_t at = line.find(key);
    return at == std::string::npos ? -1 : std::strtod(line.c_str() + at + key.size(), nullptr);
}

// The host connections' summaries (Apple: TCP_CONNECTION_INFO): a quick
// connection of 64 KiB is not logged; one of 256 KiB is, however quick;
// one that stays open 5.3 s is, with its 24 KiB, which came in 8 KiB
// pieces 2 s, 2.6 s and 3.2 s after the request: their arrival timed at
// the polls that saw them (1.2 s from the first to the last, 16 KiB over
// them: about 14 KB/s; 1-2.5 s and 6-17 KB/s pass, for a loaded host),
// not at the once-a-second samples nor from the connection's start (3.2 s
// or more)
TEST(host_connection_summaries)
{
    CHECK(summarized(all_at_once(64 << 10), 40610).empty());

    const auto big = summarized(all_at_once(256 << 10), 40611);
    REQUIRE(big.size() == 1);
    CHECK(big[0].find("received 256 KiB, its bytes arriving") != std::string::npos);

    Serve slow;
    slow.bytes = 24 << 10;
    slow.piece = 8 << 10;
    slow.before = std::chrono::milliseconds(2000);
    slow.gap = std::chrono::milliseconds(600);
    slow.open = std::chrono::milliseconds(5300);
    const auto paced = summarized(slow, 40612);
    REQUIRE(paced.size() == 1);
    const std::string& l = paced[0];
    CHECK(l.find("received 24 KiB, its bytes arriving over ") != std::string::npos);
    const double over = number_after(l, "arriving over ");
    const double rate = number_after(l, " s (");
    const double open = number_after(l, "; open ");
    std::fprintf(stderr, "  paced: arriving over %.3f s, %.0f KB/s, open %.1f s\n", over, rate, open);
    CHECK(over >= 1.0 && over <= 2.5);
    CHECK(rate >= 6 && rate <= 17);
    CHECK(open >= 5.3);
}
#endif

TEST(frames_after_stop_are_dropped)
{
    auto b = make_backend();
    std::string err;
    REQUIRE(b->start(&err));
    Guest g(*b);
    b->stop();
    b->stop();  // idempotent
    const auto before = b->stats().queue_dropped;
    g.send_udp(kHost, 1, 2, Frame{1, 2, 3});
    CHECK_EQ(b->stats().queue_dropped, before + 1);
    std::string err2;
    CHECK(!b->start(&err2));
}

TEST(the_option_selects_the_backend)
{
    constexpr uint64_t kRam = 64ull << 20;
    void* ram = ::mmap(nullptr, kRam, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    REQUIRE(ram != MAP_FAILED);
    Config base;
    base.api_level = 37;
    base.console_ports = stock_console_ports(37);
    base.console_sinks["hvc0"] = Sink{Sink::Kind::Null, {}};
    base.log = Sink{Sink::Kind::Null, {}};
    std::string err;
    {
        // the default: no backend, the link down
        auto rt = Runtime::create(base, RamInfo{static_cast<uint8_t*>(ram), kRam}, UserMode::Engine, &err);
        REQUIRE(rt);
        REQUIRE(rt->board().net());
        CHECK(!rt->board().net()->link_up());
    }
    {
        Config c = base;
        c.net_backend = "slirp";
        auto rt = Runtime::create(c, RamInfo{static_cast<uint8_t*>(ram), kRam}, UserMode::Engine, &err);
        if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
        REQUIRE(rt);
        REQUIRE(rt->board().net());
        CHECK(rt->board().net()->link_up());
        REQUIRE(rt->start(&err));
        rt->stop();
    }
    {
        Config c = base;
        c.net_backend = "tap";
        CHECK(!Runtime::create(c, RamInfo{static_cast<uint8_t*>(ram), kRam}, UserMode::Engine, &err));
        CHECK(err.find("not in this build") != std::string::npos);
    }
    {
        // the Wi-Fi: its access point on with the backend as its uplink
        Config c = base;
        c.wifi = true;
        c.wifi_backend = "slirp";
        auto rt = Runtime::create(c, RamInfo{static_cast<uint8_t*>(ram), kRam}, UserMode::Engine, &err);
        if (!rt) std::fprintf(stderr, "%s\n", err.c_str());
        REQUIRE(rt);
        REQUIRE(rt->wifi());
        CHECK(rt->wifi()->config().access_point);
        CHECK(!rt->board().net()->link_up());  // virtio-net keeps its own backend: none
        REQUIRE(rt->start(&err));
        rt->stop();
        c.wifi_backend = "tap";
        CHECK(!Runtime::create(c, RamInfo{static_cast<uint8_t*>(ram), kRam}, UserMode::Engine, &err));
        CHECK(err.find("wifi.backend tap is not in this build") != std::string::npos);
    }
    {
        Config c = base;
        c.net_backend = "slirp";
        c.net = false;
        CHECK(!Runtime::create(c, RamInfo{static_cast<uint8_t*>(ram), kRam}, UserMode::Engine, &err));
    }
    {
        Config c;
        std::string text = "format = 1\nnet.backend = slirp\n";
        REQUIRE(parse_config(text, nullptr, c, &err));
        CHECK(c.net_backend == "slirp");
        text = "format = 1\nnet.backend = none\n";
        REQUIRE(parse_config(text, nullptr, c, &err));
        CHECK(c.net_backend.empty());
        text = "format = 1\nnet.backend = Slirp!\n";
        CHECK(!parse_config(text, nullptr, c, &err));
    }
    ::munmap(ram, kRam);
}
