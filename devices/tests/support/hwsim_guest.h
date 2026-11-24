// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest side of virtio mac80211_hwsim (wifi_hwsim.h) as Linux's
// mac80211_hwsim.c and mac80211 drive it: the radio's generic netlink
// messages (one per tx buffer, rx buffers of a netlink page each), every
// message from the device parsed as the driver's genlmsg_parse() does
// (NL_VALIDATE_STRICT against its policy), and a station's 802.11 frames.
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "fake_guest.h"
#include "van/devices/virtio/wifi_hwsim.h"
#include "virtio_driver.h"

namespace van_test::wifi {

namespace hwsim = van::devices::virtio::hwsim;
using Bytes = std::vector<uint8_t>;
using van::devices::virtio::feature_bit;
using van::devices::virtio::kFeatureRingEventIdx;

inline constexpr uint32_t kRxBuffer = 3776;  // NLMSG_GOODSIZE of a 4 KiB page: genlmsg_new(GENLMSG_DEFAULT_SIZE)
inline constexpr uint8_t kRadio[6] = {0x02, 0x00, 0x00, 0x55, 0x54, 0x00};  // the radio's hwsim address
inline constexpr uint8_t kSta[6] = {0x02, 0x00, 0x00, 0x55, 0x54, 0x00};    // the vif's (the same: a perm address)
inline constexpr uint8_t kBssid[6] = {0x02, 0x15, 0xb2, 0x00, 0x00, 0x01};
inline constexpr uint8_t kBroadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
inline constexpr uint8_t kGateway[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};
inline constexpr uint32_t kFreq = 2437;  // channel 6

inline void put16(Bytes& b, uint16_t v)
{
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}
inline uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
inline uint32_t le32(const uint8_t* p) { return le16(p) | static_cast<uint32_t>(le16(p + 2)) << 16; }
inline uint64_t le64(const uint8_t* p) { return le32(p) | static_cast<uint64_t>(le32(p + 4)) << 32; }

// ---- netlink as the driver writes and parses it ----

// An attribute (nla_put), padded to 4
inline void nla(Bytes& m, uint16_t type, const void* data, size_t len)
{
    put16(m, static_cast<uint16_t>(4 + len));
    put16(m, type);
    const auto* p = static_cast<const uint8_t*>(data);
    m.insert(m.end(), p, p + len);
    while (m.size() % 4) m.push_back(0);
}

// mac80211_hwsim_tx_frame_nl(): the message, in a buffer of the skb's
// whole size (skb_end_offset) with garbage after it
inline Bytes frame_message(const Bytes& frame, uint32_t freq, uint64_t cookie, uint32_t flags = 1,
                    const uint8_t* radio = kRadio)
{
    Bytes m(16, 0);
    m.push_back(hwsim::kCmdFrame);
    m.push_back(1);
    put16(m, 0);
    nla(m, hwsim::kAttrAddrTransmitter, radio, 6);
    nla(m, hwsim::kAttrFrame, frame.data(), frame.size());
    uint8_t v[8];
    std::memcpy(v, &flags, 4);
    nla(m, hwsim::kAttrFlags, v, 4);
    std::memcpy(v, &freq, 4);
    nla(m, hwsim::kAttrFreq, v, 4);
    const uint8_t rates[8] = {0, 2, 0xff, 0, 0xff, 0, 0xff, 0};
    nla(m, hwsim::kAttrTxInfo, rates, 8);
    const uint8_t rate_flags[12] = {};
    nla(m, hwsim::kAttrTxInfoFlags, rate_flags, sizeof(rate_flags));
    std::memcpy(v, &cookie, 8);
    nla(m, hwsim::kAttrCookie, v, 8);
    const uint32_t len = static_cast<uint32_t>(m.size());
    std::memcpy(m.data(), &len, 4);
    m.resize(3776, 0xcc);
    return m;
}

// What the driver's genlmsg_parse() with hwsim_genl_policy and
// NL_VALIDATE_STRICT accepts: attributes in the policy at their exact
// sizes, nothing after the last one
struct Msg {
    uint8_t cmd = 0;
    std::map<uint16_t, Bytes> a;
    bool has(uint16_t t) const { return a.count(t) != 0; }
    uint32_t u32(uint16_t t) const { return le32(a.at(t).data()); }
};

inline std::optional<Msg> strict_parse(const uint8_t* p, size_t len)
{
    if (len < 20) return std::nullopt;
    const uint32_t nl = le32(p);
    if (nl < 20 || nl > len) return std::nullopt;
    Msg m;
    m.cmd = p[16];
    size_t off = 20;
    while (off < nl) {
        if (off + 4 > nl) return std::nullopt;  // trailing bytes
        const uint16_t alen = le16(p + off);
        const uint16_t type = le16(p + off + 2) & 0x3fff;
        if (alen < 4 || off + alen > nl) return std::nullopt;
        const size_t plen = alen - 4u;
        size_t want = 0;  // exact size, or 0 for a bounded binary
        switch (type) {
        case hwsim::kAttrAddrReceiver:
        case hwsim::kAttrAddrTransmitter: want = 6; break;
        case hwsim::kAttrFlags:
        case hwsim::kAttrRxRate:
        case hwsim::kAttrSignal:
        case hwsim::kAttrFreq: want = 4; break;
        case hwsim::kAttrCookie: want = 8; break;
        case hwsim::kAttrTxInfo: want = 8; break;
        case hwsim::kAttrFrame:
            if (plen > hwsim::kMaxFrame) return std::nullopt;
            break;
        case hwsim::kAttrTxInfoFlags: break;
        default: return std::nullopt;  // NLA_UNSPEC in the policy (PAD among them): refused
        }
        if (want && plen != want) return std::nullopt;
        m.a[type] = Bytes(p + off + 4, p + off + 4 + plen);
        off += (alen + 3u) & ~3u;
    }
    if (off != nl) return std::nullopt;
    return m;
}

// ---- 802.11 frames as mac80211 builds them ----

inline Bytes mgmt(unsigned subtype, const uint8_t* da, const uint8_t* sa, const uint8_t* bssid)
{
    Bytes f;
    f.push_back(static_cast<uint8_t>(subtype << 4));
    f.push_back(0);
    put16(f, 0);
    f.insert(f.end(), da, da + 6);
    f.insert(f.end(), sa, sa + 6);
    f.insert(f.end(), bssid, bssid + 6);
    put16(f, 0x10);
    return f;
}

inline void ie(Bytes& f, uint8_t id, const std::string& data)
{
    f.push_back(id);
    f.push_back(static_cast<uint8_t>(data.size()));
    f.insert(f.end(), data.begin(), data.end());
}

inline Bytes probe_request(const std::string& ssid, const uint8_t* da = kBroadcast, const uint8_t* sa = kSta)
{
    Bytes f = mgmt(4, da, sa, kBroadcast);
    ie(f, 0, ssid);
    ie(f, 1, std::string("\x02\x04\x0b\x16", 4));
    return f;
}

inline Bytes auth_request(uint16_t alg = 0, const uint8_t* sa = kSta)
{
    Bytes f = mgmt(11, kBssid, sa, kBssid);
    put16(f, alg);
    put16(f, 1);
    put16(f, 0);
    return f;
}

inline Bytes assoc_request(const std::string& ssid = "AndroidWifi", const uint8_t* sa = kSta)
{
    Bytes f = mgmt(0, kBssid, sa, kBssid);
    put16(f, 0x0421);  // ESS, short preamble, short slot
    put16(f, 10);      // listen interval
    ie(f, 0, ssid);
    const char rates[] = {char(130), char(132), char(139), char(150), 12, 18, 24, 36};  // 1..11 basic, 6..18
    ie(f, 1, std::string(rates, sizeof(rates)));
    return f;
}

// ToDS data with LLC/SNAP, to `da` (addr3) through the AP; qos adds the QoS control field
inline Bytes data_frame(const uint8_t* da, uint16_t ethertype, const Bytes& payload, bool qos = false,
                 const uint8_t* sa = kSta)
{
    Bytes f;
    f.push_back(static_cast<uint8_t>(2 << 2 | (qos ? 8 : 0) << 4));
    f.push_back(0x01);  // ToDS
    put16(f, 44);
    f.insert(f.end(), kBssid, kBssid + 6);
    f.insert(f.end(), sa, sa + 6);
    f.insert(f.end(), da, da + 6);
    put16(f, 0x20);
    if (qos) put16(f, 0);
    const uint8_t snap[6] = {0xaa, 0xaa, 0x03, 0, 0, 0};
    f.insert(f.end(), snap, snap + 6);
    f.push_back(static_cast<uint8_t>(ethertype >> 8));
    f.push_back(static_cast<uint8_t>(ethertype));
    f.insert(f.end(), payload.begin(), payload.end());
    return f;
}

inline Bytes ethernet(const uint8_t* da, const uint8_t* sa, uint16_t ethertype, const Bytes& payload)
{
    Bytes e(da, da + 6);
    e.insert(e.end(), sa, sa + 6);
    e.push_back(static_cast<uint8_t>(ethertype >> 8));
    e.push_back(static_cast<uint8_t>(ethertype));
    e.insert(e.end(), payload.begin(), payload.end());
    return e;
}

// A FromDS data frame with LLC/SNAP as Ethernet II (DA = addr1, SA =
// addr3), as mac80211 hands it to the interface; none for anything else
inline std::optional<Bytes> to_ethernet(const Bytes& f)
{
    if (f.size() < 32 || ((f[0] >> 2) & 3) != 2 || (f[1] & 3) != 0x02) return std::nullopt;
    const size_t hdr = (f[0] >> 4) & 8 ? 26 : 24;
    if (f.size() < hdr + 8 || f[hdr] != 0xaa || f[hdr + 1] != 0xaa || f[hdr + 2] != 0x03) return std::nullopt;
    Bytes e(f.begin() + 4, f.begin() + 10);
    e.insert(e.end(), f.begin() + 16, f.begin() + 22);
    e.insert(e.end(), f.begin() + static_cast<long>(hdr) + 6, f.end());
    return e;
}

// An information element of a beacon or probe response body
inline std::optional<Bytes> find_ie(const Bytes& f, size_t body, uint8_t id)
{
    for (size_t off = body; off + 2 <= f.size() && off + 2 + f[off + 1] <= f.size(); off += 2 + f[off + 1]) {
        if (f[off] == id) return Bytes(f.begin() + static_cast<long>(off) + 2, f.begin() + static_cast<long>(off) + 2 + f[off + 1]);
    }
    return std::nullopt;
}

// The guest's driver: hwsim_virtio_probe() (fill_vq() posts an rx buffer
// per ring entry), hwsim_tx_virtio(), hwsim_virtio_rx_work()
class GuestRadio {
public:
    GuestRadio(van::devices::MmioDevice& dev, FakeGuest& g) : d(dev, g), g_(g) {}

    bool probe(unsigned rx_buffers = 64)
    {
        if (!d.probe(feature_bit(kFeatureRingEventIdx), {64, 64})) return false;
        post_rx(rx_buffers);
        return true;
    }
    void post_rx(unsigned n, uint32_t size = kRxBuffer)
    {
        for (unsigned i = 0; i < n; i++) {
            const uint64_t buf = g_.alloc(size, 64);
            van_test::DriverQueue& q = *d.queues[hwsim::kQueueRx];
            const uint16_t head = q.add({{buf, size, true}});
            rx_[head] = {buf, size};
            const uint16_t old = q.publish(head);
            if (q.needs_kick(old)) d.kick(hwsim::kQueueRx);
        }
    }
    void send(const Bytes& message)
    {
        const uint64_t b = g_.alloc(message.size());
        std::memcpy(g_.host(b), message.data(), message.size());
        d.submit(hwsim::kQueueTx, {{b, static_cast<uint32_t>(message.size()), false}});
        uint32_t id, len;
        while (d.queues[hwsim::kQueueTx]->get_used(id, len)) {
        }
    }
    uint64_t send_frame(const Bytes& frame, uint32_t freq = kFreq)
    {
        const uint64_t cookie = ++cookie_;
        send(frame_message(frame, freq, cookie));
        return cookie;
    }
    // The device's messages since the last call (at most a ring's worth,
    // so that a host thread feeding the device cannot keep the caller
    // here), each parsed strictly; the driver's own buffers go back
    // (hwsim_virtio_rx_work re-adds them), a test's smaller ones do not
    std::vector<Msg> receive()
    {
        std::vector<Msg> out;
        uint32_t id, len;
        for (unsigned n = 0; n < d.queues[hwsim::kQueueRx]->size() && d.queues[hwsim::kQueueRx]->get_used(id, len);
             n++) {
            const auto [buf, size] = rx_[id];
            rx_.erase(id);
            if (len == 0) {
                empty++;
            } else if (auto m = strict_parse(g_.host(buf), len)) {
                out.push_back(*m);
            } else {
                malformed++;
            }
            if (size != kRxBuffer) continue;
            van_test::DriverQueue& q = *d.queues[hwsim::kQueueRx];
            const uint16_t head = q.add({{buf, kRxBuffer, true}});
            rx_[head] = {buf, size};
            const uint16_t old = q.publish(head);
            if (q.needs_kick(old)) d.kick(hwsim::kQueueRx);
        }
        return out;
    }
    // auth + assoc of station sa: true when both answers were status 0
    bool associate(const uint8_t* sa = kSta)
    {
        send_frame(auth_request(0, sa));
        auto f = frames(receive());
        if (f.size() != 1 || le16(&f[0][24 + 4]) != 0) return false;
        send_frame(assoc_request("AndroidWifi", sa));
        f = frames(receive());
        return f.size() == 1 && (f[0][0] >> 4) == 1 && le16(&f[0][24 + 2]) == 0;
    }

    std::vector<Bytes> frames(const std::vector<Msg>& msgs) const
    {
        std::vector<Bytes> out;
        for (const Msg& m : msgs) {
            if (m.cmd == hwsim::kCmdFrame) out.push_back(m.a.at(hwsim::kAttrFrame));
        }
        return out;
    }

    VirtioDriver d;
    unsigned malformed = 0;
    unsigned empty = 0;  // buffers given back unused

private:
    FakeGuest& g_;
    std::map<uint32_t, std::pair<uint64_t, uint32_t>> rx_;  // head -> buffer, size
    uint64_t cookie_ = 0x1000;
};

}  // namespace van_test::wifi
