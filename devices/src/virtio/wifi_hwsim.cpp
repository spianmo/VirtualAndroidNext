// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio mac80211_hwsim with a built-in access point (wifi_hwsim.h); the
// access point's logic is ported from the earlier VirtualAndroid project's
// va_wifi.c (GPL-2.0-or-later).
#include "van/devices/virtio/wifi_hwsim.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "van/devices/log.h"

namespace van::devices::virtio {
namespace {

constexpr const char* kLog = "virtio-wifi";

// 802.11 frame control
constexpr unsigned kTypeMgmt = 0;
constexpr unsigned kTypeData = 2;
constexpr uint8_t kToDs = 0x01;
constexpr uint8_t kFromDs = 0x02;
constexpr uint8_t kProtected = 0x40;
constexpr uint8_t kOrder = 0x80;
constexpr unsigned kAssocReq = 0, kAssocResp = 1, kReassocReq = 2, kReassocResp = 3, kProbeReq = 4,
                   kProbeResp = 5, kBeacon = 8, kDisassoc = 10, kAuth = 11, kDeauth = 12;
constexpr size_t kHeader = 24;
constexpr uint16_t kCapEss = 0x0001, kCapShortPreamble = 0x0020, kCapShortSlot = 0x0400;
constexpr uint16_t kApCaps = kCapEss | kCapShortPreamble | kCapShortSlot;
constexpr uint16_t kReasonClass2 = 6;  // class 2 frame from a station that is not authenticated
constexpr uint16_t kReasonClass3 = 7;  // class 3 frame from a station that is not associated
constexpr uint16_t kStatusUnsupportedAlg = 13;
constexpr uint16_t kStatusUnspecified = 1;
constexpr size_t kEthHeader = 14;
constexpr size_t kMaxEthPayload = hwsim::kMaxFrame - kHeader - 8;

constexpr uint8_t kBroadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
constexpr uint8_t kLlcSnap[6] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00};
constexpr uint8_t kLlcBridgeTunnel[6] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0xf8};
// 1 2 5.5 11 (basic) 6 9 12 18 | 24 36 48 54 Mb/s
constexpr uint8_t kRates[] = {0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24};
constexpr uint8_t kExtRates[] = {0x30, 0x48, 0x60, 0x6c};

bool multicast(const uint8_t* a) { return (a[0] & 1) != 0; }
bool same(const uint8_t* a, const uint8_t* b) { return std::memcmp(a, b, 6) == 0; }

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
uint32_t rd32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}
void wr16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
void wr32(uint8_t* p, uint32_t v)
{
    wr16(p, static_cast<uint16_t>(v));
    wr16(p + 2, static_cast<uint16_t>(v >> 16));
}

size_t put_ie(uint8_t* f, size_t off, uint8_t id, const void* data, uint8_t len)
{
    f[off] = id;
    f[off + 1] = len;
    std::memcpy(f + off + 2, data, len);
    return off + 2 + len;
}

std::string mac_text(const uint8_t* a)
{
    char s[18];
    std::snprintf(s, sizeof(s), "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
    return s;
}

}  // namespace

// ---------------------------------------------------------------------------
// hwsim messages

namespace hwsim {

Message::Message(uint8_t cmd) : data_(kNlmsgHeader + kGenlHeader, 0)
{
    data_[kNlmsgHeader] = cmd;
    data_[kNlmsgHeader + 1] = 1;  // genl version
}

void Message::put(uint16_t type, std::span<const uint8_t> payload)
{
    const uint32_t len = kNlaHeader + static_cast<uint32_t>(payload.size());
    const size_t at = data_.size();
    data_.resize(at + align4(len), 0);
    wr16(&data_[at], static_cast<uint16_t>(len));
    wr16(&data_[at + 2], type);
    if (!payload.empty()) std::memcpy(&data_[at + kNlaHeader], payload.data(), payload.size());
}

void Message::put_u32(uint16_t type, uint32_t value)
{
    uint8_t le[4];
    wr32(le, value);
    put(type, le);
}

std::vector<uint8_t> Message::finish()
{
    // nlmsg_len; the type (the family's id) the driver does not check
    wr32(data_.data(), static_cast<uint32_t>(data_.size()));
    return std::move(data_);
}

bool parse(std::span<const uint8_t> m, Parsed& out)
{
    out = Parsed{};
    if (m.size() < kNlmsgHeader + kGenlHeader) return false;
    const uint32_t len = rd32(m.data());
    if (len < kNlmsgHeader + kGenlHeader || len > m.size()) return false;
    out.cmd = m[kNlmsgHeader];
    for (uint32_t off = kNlmsgHeader + kGenlHeader; off + kNlaHeader <= len;) {
        const uint16_t alen = rd16(&m[off]);
        const uint16_t type = rd16(&m[off + 2]) & 0x3fff;  // NLA_TYPE_MASK
        if (alen < kNlaHeader || off + alen > len) return false;
        if (type <= kAttrMax) out.attrs[type] = m.subspan(off + kNlaHeader, alen - kNlaHeader);
        off += align4(alen);
    }
    return true;
}

}  // namespace hwsim

// ---------------------------------------------------------------------------
// VirtioWifi

VirtioWifi::VirtioWifi(NetBackend* uplink, Scheduler* scheduler, Config config)
    : uplink_(uplink), config_(std::move(config)), clock_(scheduler ? &scheduler->clock() : nullptr),
      beacon_(scheduler, [this] { beacon_tick(); })
{
    if (config_.ssid.empty() || config_.ssid.size() > 32) config_.ssid = "AndroidWifi";
    if (config_.channel < 1 || config_.channel > 13) config_.channel = 6;
    if (config_.queue_size == 0) config_.queue_size = 256;
    if (config_.max_rx_messages == 0) config_.max_rx_messages = 256;
    if (config_.beacon_interval_ns == 0) config_.beacon_interval_ns = 102'400'000;
    freq_ = 2407 + 5 * uint32_t{config_.channel};
}

VirtioWifi::~VirtioWifi()
{
    if (uplink_) uplink_->attach(nullptr);
}

void VirtioWifi::bind(VirtioHost* host)
{
    if (host) {
        link_.bind(host);
        if (uplink_) uplink_->attach(this);
        return;
    }
    // No more frames or beacons, then wait for the host calls in the
    // transport (a beacon already running sees the link unbound)
    beacon_.disarm();
    if (uplink_) uplink_->attach(nullptr);
    link_.bind(nullptr);
}

uint16_t VirtioWifi::queue_max_size(unsigned index) const
{
    (void)index;
    return config_.queue_size;
}

VirtioWifi::Stats VirtioWifi::stats() const
{
    Stats s;
    auto fill = [&] {
        s = stats_;
        s.associated = associated_;
        s.station = station_;
        s.radio = radio_;
    };
    if (!link_.run([&](VirtioTransport&) { fill(); })) fill();
    return s;
}

void VirtioWifi::activate(VirtioTransport& t)
{
    flush_rx(t);
    if (config_.access_point && beacon_.usable()) beacon_.arm_after(config_.beacon_interval_ns);
}

void VirtioWifi::reset()
{
    beacon_.disarm();
    rx_messages_.clear();
    if (associated_ && config_.on_station) config_.on_station(false, station_);
    have_radio_ = false;
    authenticated_ = false;
    associated_ = false;
}

void VirtioWifi::queue_notify(VirtioTransport& t, unsigned index)
{
    if (index == hwsim::kQueueTx) {
        handle_tx(t);
    } else if (index == hwsim::kQueueRx) {
        flush_rx(t);
    }
}

// ---- receive queue (host -> guest) ----

void VirtioWifi::queue_message(VirtioTransport& t, std::vector<uint8_t> message)
{
    if (!t.driver_ok() || rx_messages_.size() >= config_.max_rx_messages) {
        stats_.rx_dropped++;  // the guest stopped reading: as a radio link, dropped
        return;
    }
    rx_messages_.push_back(std::move(message));
    flush_rx(t);
}

void VirtioWifi::flush_rx(VirtioTransport& t)
{
    if (!t.driver_ok()) return;
    SplitVirtqueue* q = t.queue(hwsim::kQueueRx);
    if (!q) return;
    const GuestMemory& memory = t.memory();
    bool pushed = false;
    while (!rx_messages_.empty()) {
        DescriptorChain chain;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        const std::vector<uint8_t>& m = rx_messages_.front();
        pushed = true;
        if (chain.writable_bytes < m.size()) {
            // The driver's buffers (a netlink page each) hold every message
            // this device makes: a smaller one goes back empty (the driver
            // drops it, as a message shorter than its nlmsg_len) and the
            // message drops
            log(LogLevel::GuestError, kLog, "rx buffer of %u bytes for a %zu-byte message",
                static_cast<unsigned>(chain.writable_bytes), m.size());
            q->push(chain.head, 0);
            stats_.rx_dropped++;
        } else if (chain.write(memory, 0, m.data(), m.size()) != m.size()) {
            log(LogLevel::GuestError, kLog, "rx buffer is not mapped");
            q->push(chain.head, 0);
            stats_.rx_dropped++;
        } else {
            q->push(chain.head, static_cast<uint32_t>(m.size()));
            stats_.rx_messages++;
        }
        rx_messages_.pop_front();
    }
    if (pushed) t.notify_used(hwsim::kQueueRx);
}

void VirtioWifi::rx_frame(VirtioTransport& t, std::span<const uint8_t> frame, uint8_t rate)
{
    if (!have_radio_ || frame.size() > hwsim::kMaxFrame) return;
    hwsim::Message m(hwsim::kCmdFrame);
    m.put(hwsim::kAttrAddrReceiver, radio_);
    m.put(hwsim::kAttrFrame, frame);
    m.put_u32(hwsim::kAttrRxRate, rate);
    m.put_u32(hwsim::kAttrSignal, static_cast<uint32_t>(config_.signal_dbm));
    m.put_u32(hwsim::kAttrFreq, freq_);
    queue_message(t, m.finish());
}

// ---- the access point ----

size_t VirtioWifi::mgmt_header(uint8_t* f, unsigned subtype, const uint8_t* da)
{
    f[0] = static_cast<uint8_t>(kTypeMgmt << 2 | subtype << 4);
    f[1] = 0;
    wr16(f + 2, multicast(da) ? 0 : 314);  // duration
    std::memcpy(f + 4, da, 6);
    std::memcpy(f + 10, config_.bssid.data(), 6);
    std::memcpy(f + 16, config_.bssid.data(), 6);
    wr16(f + 22, static_cast<uint16_t>(seq_ << 4));
    seq_ = (seq_ + 1) & 0xfff;
    return kHeader;
}

// The body of a beacon or probe response after the header
size_t VirtioWifi::bss_info(uint8_t* f, size_t off, bool beacon) const
{
    const uint64_t us = clock_ ? clock_->now_ns() / 1000 : 0;
    for (size_t i = 0; i < 8; i++) f[off + i] = static_cast<uint8_t>(us >> (8 * i));  // TSF
    wr16(f + off + 8, static_cast<uint16_t>(std::max<uint64_t>(config_.beacon_interval_ns / 1024000, 1)));  // TU
    wr16(f + off + 10, kApCaps);
    off += 12;
    off = put_ie(f, off, 0, config_.ssid.data(), static_cast<uint8_t>(config_.ssid.size()));
    off = put_ie(f, off, 1, kRates, sizeof(kRates));
    off = put_ie(f, off, 3, &config_.channel, 1);
    if (beacon) {
        const uint8_t tim[4] = {0, 1, 0, 0};  // DTIM count 0, period 1, no buffered traffic
        off = put_ie(f, off, 5, tim, sizeof(tim));
    }
    const uint8_t erp = 0;
    off = put_ie(f, off, 42, &erp, 1);
    return put_ie(f, off, 50, kExtRates, sizeof(kExtRates));
}

void VirtioWifi::beacon_tick()
{
    bool again = false;
    link_.run([&](VirtioTransport& t) {
        if (!t.driver_ok() || !config_.access_point) return;
        again = true;
        if (!have_radio_) return;
        uint8_t f[256];
        size_t len = mgmt_header(f, kBeacon, kBroadcast);
        len = bss_info(f, len, true);
        stats_.beacons++;
        rx_frame(t, std::span<const uint8_t>(f, len), hwsim::kRateIndex1M);
    });
    // While the driver is live: the device's reset or unbinding disarms it
    if (again) beacon_.arm_after(config_.beacon_interval_ns);
}

void VirtioWifi::send_simple_mgmt(VirtioTransport& t, unsigned subtype, const uint8_t* da, uint16_t reason)
{
    uint8_t f[kHeader + 2];
    const size_t len = mgmt_header(f, subtype, da);
    wr16(f + len, reason);
    rx_frame(t, std::span<const uint8_t>(f, len + 2), hwsim::kRateIndex1M);
}

// The SSID element of a request matches the network (none or an empty
// one: the wildcard)
bool VirtioWifi::ssid_matches(std::span<const uint8_t> ies) const
{
    size_t off = 0;
    while (off + 2 <= ies.size() && off + 2 + ies[off + 1] <= ies.size()) {
        if (ies[off] == 0) {
            const uint8_t l = ies[off + 1];
            return l == 0 || (l == config_.ssid.size() && std::memcmp(&ies[off + 2], config_.ssid.data(), l) == 0);
        }
        off += 2 + ies[off + 1];
    }
    return true;
}

void VirtioWifi::handle_probe_req(VirtioTransport& t, std::span<const uint8_t> f)
{
    if (!ssid_matches(f.subspan(kHeader))) return;
    uint8_t r[256];
    size_t len = mgmt_header(r, kProbeResp, &f[10]);
    len = bss_info(r, len, false);
    rx_frame(t, std::span<const uint8_t>(r, len), hwsim::kRateIndex1M);
}

void VirtioWifi::handle_auth(VirtioTransport& t, std::span<const uint8_t> f)
{
    if (f.size() < kHeader + 6) return;
    const uint16_t alg = rd16(&f[kHeader]);
    const uint16_t txn = rd16(&f[kHeader + 2]);
    if (txn != 1) return;
    const uint16_t status = alg == 0 ? 0 : kStatusUnsupportedAlg;  // open system only
    uint8_t r[kHeader + 6];
    const size_t len = mgmt_header(r, kAuth, &f[10]);
    wr16(r + len, alg);
    wr16(r + len + 2, 2);
    wr16(r + len + 4, status);
    if (status == 0) {
        if (!same(station_.data(), &f[10]) || !authenticated_) {
            if (associated_) station_left("authenticated again");
        }
        std::memcpy(station_.data(), &f[10], 6);
        authenticated_ = true;
    }
    rx_frame(t, std::span<const uint8_t>(r, len + 6), hwsim::kRateIndex1M);
}

void VirtioWifi::handle_assoc(VirtioTransport& t, std::span<const uint8_t> f, bool reassoc)
{
    const size_t ie_off = kHeader + (reassoc ? 10 : 4);
    if (f.size() < ie_off) return;
    if (!authenticated_ || !same(station_.data(), &f[10])) {
        send_simple_mgmt(t, kDeauth, &f[10], kReasonClass2);
        return;
    }
    const uint16_t status = ssid_matches(f.subspan(ie_off)) ? 0 : kStatusUnspecified;
    uint8_t r[128];
    size_t len = mgmt_header(r, reassoc ? kReassocResp : kAssocResp, &f[10]);
    wr16(r + len, kApCaps);
    wr16(r + len + 2, status);
    wr16(r + len + 4, 0xc001);  // AID 1
    len = put_ie(r, len + 6, 1, kRates, sizeof(kRates));
    len = put_ie(r, len, 50, kExtRates, sizeof(kExtRates));
    if (status == 0 && !associated_) {
        associated_ = true;
        log(LogLevel::Info, kLog, "station %s joined '%s'", mac_text(&f[10]).c_str(), config_.ssid.c_str());
        if (config_.on_station) config_.on_station(true, station_);
    }
    rx_frame(t, std::span<const uint8_t>(r, len), hwsim::kRateIndex1M);
}

void VirtioWifi::station_left(const char* how)
{
    if (associated_) {
        log(LogLevel::Info, kLog, "station %s %s", mac_text(station_.data()).c_str(), how);
        if (config_.on_station) config_.on_station(false, station_);
    }
    associated_ = false;
    authenticated_ = false;
}

void VirtioWifi::handle_mgmt(VirtioTransport& t, unsigned subtype, std::span<const uint8_t> f)
{
    const bool to_ap = same(&f[4], config_.bssid.data());
    const bool from_station = same(&f[10], station_.data());
    switch (subtype) {
    case kProbeReq:
        if (to_ap || multicast(&f[4])) handle_probe_req(t, f);
        break;
    case kAuth:
        if (to_ap) handle_auth(t, f);
        break;
    case kAssocReq:
    case kReassocReq:
        if (to_ap) handle_assoc(t, f, subtype == kReassocReq);
        break;
    case kDisassoc:
        if (to_ap && from_station) station_left("disassociated");
        break;
    case kDeauth:
        if (to_ap && from_station) station_left("deauthenticated");
        break;
    default:
        break;  // action frames and others: acknowledged, ignored
    }
}

// Station -> distribution system: 802.11 data + LLC/SNAP -> Ethernet II
void VirtioWifi::handle_data(VirtioTransport& t, unsigned subtype, std::span<const uint8_t> f)
{
    if ((f[1] & (kToDs | kFromDs)) != kToDs || !same(&f[4], config_.bssid.data())) return;
    if (!associated_ || !same(&f[10], station_.data())) {
        // a class 3 frame from a station not associated (a guest reset)
        send_simple_mgmt(t, kDeauth, &f[10], kReasonClass3);
        return;
    }
    if (subtype & 0x4) return;  // null function: no payload
    size_t hdr = kHeader;
    if (subtype & 0x8) {
        hdr += 2;                    // QoS control
        if (f[1] & kOrder) hdr += 4;  // HT control
    }
    if ((f[1] & kProtected) || f.size() < hdr + 8 ||
        (std::memcmp(&f[hdr], kLlcSnap, 6) != 0 && std::memcmp(&f[hdr], kLlcBridgeTunnel, 6) != 0)) {
        return;
    }
    const size_t payload = f.size() - hdr - 8;
    std::vector<uint8_t> eth(kEthHeader + payload);
    std::memcpy(&eth[0], &f[16], 6);          // DA = addr3
    std::memcpy(&eth[6], &f[10], 6);          // SA = addr2
    std::memcpy(&eth[12], &f[hdr + 6], 2);    // ethertype
    if (payload) std::memcpy(&eth[14], &f[hdr + 8], payload);
    stats_.to_uplink++;
    if (uplink_) uplink_->send(eth);
}

void VirtioWifi::handle_frame(VirtioTransport& t, std::span<const uint8_t> f)
{
    if (f.size() < kHeader) return;
    const unsigned type = (f[0] >> 2) & 3;
    const unsigned subtype = f[0] >> 4;
    if (type == kTypeMgmt) {
        handle_mgmt(t, subtype, f);
    } else if (type == kTypeData) {
        handle_data(t, subtype, f);
    }
}

void VirtioWifi::handle_message(VirtioTransport& t, std::span<const uint8_t> message)
{
    stats_.tx_messages++;
    hwsim::Parsed a;
    if (!hwsim::parse(message, a)) {
        stats_.tx_malformed++;
        return;
    }
    if (a.cmd != hwsim::kCmdFrame) return;  // ADD/DEL_MAC_ADDR: nothing to do
    const auto& tx = a.attrs[hwsim::kAttrAddrTransmitter];
    const auto& frame = a.attrs[hwsim::kAttrFrame];
    const auto& cookie = a.attrs[hwsim::kAttrCookie];
    const auto& flags_attr = a.attrs[hwsim::kAttrFlags];
    if (!a.has(hwsim::kAttrAddrTransmitter) || tx.size() != 6 || !a.has(hwsim::kAttrFrame) ||
        !a.has(hwsim::kAttrCookie) || cookie.size() != 8 || !a.has(hwsim::kAttrFlags) || flags_attr.size() != 4) {
        stats_.tx_malformed++;
        return;
    }
    stats_.tx_frames++;
    if (!have_radio_ || !same(radio_.data(), tx.data())) {
        std::memcpy(radio_.data(), tx.data(), 6);
        have_radio_ = true;
    }
    const uint32_t flags = rd32(flags_attr.data());
    const auto& freq_attr = a.attrs[hwsim::kAttrFreq];
    const uint32_t freq = a.has(hwsim::kAttrFreq) && freq_attr.size() == 4 ? rd32(freq_attr.data()) : freq_;

    // The status first, as an access point's ACK comes before its answer:
    // acknowledged when the frame went to the access point (or to a group)
    // on its channel
    const bool acked = config_.access_point && frame.size() >= 10 && freq == freq_ &&
                       (same(&frame[4], config_.bssid.data()) || multicast(&frame[4]));
    if (acked) stats_.tx_acked++;
    hwsim::Message m(hwsim::kCmdTxInfoFrame);
    m.put(hwsim::kAttrAddrTransmitter, radio_);
    m.put_u32(hwsim::kAttrFlags, flags | (acked ? hwsim::kTxStatAck : 0));
    m.put(hwsim::kAttrCookie, cookie);
    m.put_u32(hwsim::kAttrSignal, static_cast<uint32_t>(config_.signal_dbm));
    const auto& info = a.attrs[hwsim::kAttrTxInfo];
    if (a.has(hwsim::kAttrTxInfo) && info.size() == hwsim::kTxInfoSize) {
        m.put(hwsim::kAttrTxInfo, info);
    } else {
        const uint8_t one_try[hwsim::kTxInfoSize] = {0, 1, 0xff, 0, 0xff, 0, 0xff, 0};
        m.put(hwsim::kAttrTxInfo, one_try);
    }
    queue_message(t, m.finish());
    if (config_.access_point && freq == freq_) handle_frame(t, frame);
}

void VirtioWifi::handle_tx(VirtioTransport& t)
{
    const GuestMemory& memory = t.memory();
    DescriptorChain chain;
    std::vector<uint8_t> buf;
    for (;;) {
        SplitVirtqueue* q = t.queue(hwsim::kQueueTx);
        if (!q) return;
        const SplitVirtqueue::Pop r = q->pop(chain);
        if (r == SplitVirtqueue::Pop::Empty) break;
        if (r == SplitVirtqueue::Pop::Error) {
            t.device_error(q->error().c_str());
            return;
        }
        // the driver's buffer is the whole skb (its end offset), the
        // message its first nlmsg_len bytes
        buf.resize(std::min<uint64_t>(chain.readable_bytes, hwsim::kMaxTxMessage));
        const bool ok = chain.read(memory, 0, buf.data(), buf.size()) == buf.size();
        q->push(chain.head, 0);
        t.notify_used(hwsim::kQueueTx);
        if (!ok) {
            log(LogLevel::GuestError, kLog, "tx buffer is not mapped");
            stats_.tx_malformed++;
            continue;
        }
        handle_message(t, buf);
    }
}

// Distribution system -> station: Ethernet II -> 802.11 data + LLC/SNAP
bool VirtioWifi::receive(std::span<const uint8_t> eth)
{
    bool delivered = false;
    link_.run([&](VirtioTransport& t) {
        if (!t.driver_ok() || !associated_ || eth.size() < kEthHeader || eth.size() - kEthHeader > kMaxEthPayload ||
            (!multicast(eth.data()) && !same(eth.data(), station_.data()))) {
            stats_.uplink_dropped++;
            return;
        }
        const size_t payload = eth.size() - kEthHeader;
        std::vector<uint8_t> f(kHeader + 8 + payload);
        f[0] = static_cast<uint8_t>(kTypeData << 2);
        f[1] = kFromDs;
        wr16(&f[2], multicast(eth.data()) ? 0 : 44);
        std::memcpy(&f[4], eth.data(), 6);                // addr1 = DA
        std::memcpy(&f[10], config_.bssid.data(), 6);     // addr2 = BSSID
        std::memcpy(&f[16], eth.data() + 6, 6);           // addr3 = SA
        wr16(&f[22], static_cast<uint16_t>(seq_ << 4));
        seq_ = (seq_ + 1) & 0xfff;
        std::memcpy(&f[kHeader], kLlcSnap, 6);
        std::memcpy(&f[kHeader + 6], eth.data() + 12, 2);
        if (payload) std::memcpy(&f[kHeader + 8], eth.data() + kEthHeader, payload);
        const uint64_t before = stats_.rx_dropped;
        rx_frame(t, f, hwsim::kRateIndex54M);
        delivered = stats_.rx_dropped == before;
        if (delivered) stats_.from_uplink++;
    });
    return delivered;
}

}  // namespace van::devices::virtio
