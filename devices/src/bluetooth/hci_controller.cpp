// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth controller (hci_controller.h). Logic ported from the user's
// earlier project's va-bluetooth controller (GPL-2.0-or-later).
#include "van/devices/bluetooth/hci_controller.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "van/devices/log.h"

namespace van::devices::bluetooth {
namespace {

constexpr const char* kLog = "bluetooth";

constexpr HciCommandInfo kCommands[] = {
#include "hci_table.inc"
};

using hci::opcode;
constexpr uint16_t kInquiry = opcode(0x01, 0x001);
constexpr uint16_t kInquiryCancel = opcode(0x01, 0x002);
constexpr uint16_t kCreateConnection = opcode(0x01, 0x005);
constexpr uint16_t kDisconnect = opcode(0x01, 0x006);
constexpr uint16_t kCreateConnectionCancel = opcode(0x01, 0x008);
constexpr uint16_t kRemoteNameRequest = opcode(0x01, 0x019);
constexpr uint16_t kRemoteNameRequestCancel = opcode(0x01, 0x01a);
constexpr uint16_t kReadRemoteVersion = opcode(0x01, 0x01d);
constexpr uint16_t kReset = opcode(0x03, 0x003);
constexpr uint16_t kWriteLocalName = opcode(0x03, 0x013);
constexpr uint16_t kReadLocalName = opcode(0x03, 0x014);
constexpr uint16_t kReadPageTimeout = opcode(0x03, 0x017);
constexpr uint16_t kWritePageTimeout = opcode(0x03, 0x018);
constexpr uint16_t kReadScanEnable = opcode(0x03, 0x019);
constexpr uint16_t kWriteScanEnable = opcode(0x03, 0x01a);
constexpr uint16_t kReadClassOfDevice = opcode(0x03, 0x023);
constexpr uint16_t kWriteClassOfDevice = opcode(0x03, 0x024);
constexpr uint16_t kReadInquiryMode = opcode(0x03, 0x044);
constexpr uint16_t kWriteInquiryMode = opcode(0x03, 0x045);
constexpr uint16_t kReadSimplePairingMode = opcode(0x03, 0x055);
constexpr uint16_t kWriteSimplePairingMode = opcode(0x03, 0x056);
constexpr uint16_t kReadLeHostSupport = opcode(0x03, 0x06c);
constexpr uint16_t kWriteLeHostSupport = opcode(0x03, 0x06d);
constexpr uint16_t kReadScHostSupport = opcode(0x03, 0x079);
constexpr uint16_t kWriteScHostSupport = opcode(0x03, 0x07a);
constexpr uint16_t kReadLocalVersion = opcode(0x04, 0x001);
constexpr uint16_t kReadLocalCommands = opcode(0x04, 0x002);
constexpr uint16_t kReadLocalFeatures = opcode(0x04, 0x003);
constexpr uint16_t kReadLocalExtFeatures = opcode(0x04, 0x004);
constexpr uint16_t kReadBufferSize = opcode(0x04, 0x005);
constexpr uint16_t kReadBdAddr = opcode(0x04, 0x009);
constexpr uint16_t kReadRssi = opcode(0x05, 0x005);
constexpr uint16_t kLeReadBufferSize = opcode(0x08, 0x002);
constexpr uint16_t kLeReadLocalFeatures = opcode(0x08, 0x003);
constexpr uint16_t kLeSetScanParameters = opcode(0x08, 0x00b);
constexpr uint16_t kLeSetScanEnable = opcode(0x08, 0x00c);
constexpr uint16_t kLeCreateConnection = opcode(0x08, 0x00d);
constexpr uint16_t kLeCreateConnectionCancel = opcode(0x08, 0x00e);
constexpr uint16_t kLeReadAcceptListSize = opcode(0x08, 0x00f);
constexpr uint16_t kLeClearAcceptList = opcode(0x08, 0x010);
constexpr uint16_t kLeAddToAcceptList = opcode(0x08, 0x011);
constexpr uint16_t kLeRemoveFromAcceptList = opcode(0x08, 0x012);
constexpr uint16_t kLeConnectionUpdate = opcode(0x08, 0x013);
constexpr uint16_t kLeReadRemoteFeatures = opcode(0x08, 0x016);
constexpr uint16_t kLeStartEncryption = opcode(0x08, 0x019);
constexpr uint16_t kLeRand = opcode(0x08, 0x018);
constexpr uint16_t kLeReadSupportedStates = opcode(0x08, 0x01c);
constexpr uint16_t kLeSetDataLength = opcode(0x08, 0x022);
constexpr uint16_t kLeReadDefaultDataLength = opcode(0x08, 0x023);
constexpr uint16_t kLeReadResolvingListSize = opcode(0x08, 0x02a);
constexpr uint16_t kLeReadMaxDataLength = opcode(0x08, 0x02f);

// Bluetooth 4.2 (HCI and LMP version 8), manufacturer 0x00e0 (Google)
constexpr uint8_t kVersion = 0x08;
constexpr uint16_t kManufacturer = 0x00e0;
constexpr uint16_t kAclMtu = 1021;
constexpr uint8_t kScoMtu = 64;
constexpr uint16_t kAclBuffers = 8;
constexpr uint16_t kScoBuffers = 8;
constexpr uint16_t kLeAclMtu = 251;
constexpr uint8_t kLeAclBuffers = 8;
constexpr size_t kAcceptListSize = 16;
// L2CAP fixed channels of an LE link
constexpr uint16_t kCidAtt = 0x0004;
constexpr uint16_t kCidSignaling = 0x0005;
constexpr uint16_t kCidSmp = 0x0006;
// A connection's parameters when the command gave none: 30 ms, 5 s
constexpr uint16_t kDefaultInterval = 0x0018;
constexpr uint16_t kDefaultTimeout = 0x01f4;

// LMP features page 0: 3/5-slot packets, encryption, slot offset, timing
// accuracy, role switch, sniff; power control; EDR 2/3 Mb/s, enhanced and
// interlaced inquiry scan, inquiry results with RSSI; AFH, LE (controller),
// 3/5-slot EDR, sniff subrating, pause encryption; EIR, LE and BR/EDR
// (controller), SSP, encapsulated PDU, non-flushable packet boundary
// flag; link supervision timeout changed event, inquiry TX power, enhanced
// power control, extended features.
constexpr uint8_t kLmpFeatures0[8] = {0xbf, 0x02, 0x04, 0x5e, 0xd8, 0x1f, 0x5b, 0x87};
// Page 2: Secure Connections (controller), ping
constexpr uint8_t kLmpFeatures2[8] = {0x00, 0x03, 0, 0, 0, 0, 0, 0};
// LE: encryption, extended reject, peripheral-initiated features exchange,
// ping, data packet length extension
constexpr uint8_t kLeFeatures[8] = {0x3d, 0, 0, 0, 0, 0, 0, 0};
// LE states 0..41: every combination of Bluetooth 4.2
constexpr uint64_t kLeStates = 0x3ffffffffffull;

constexpr uint64_t kInquiryUnitNs = 1280 * kNsPerMs;
constexpr uint64_t kSlotNs = 625'000;
constexpr auto kStopWait = std::chrono::seconds(10);

void put16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }

// Bytes of an H4 packet's header after its type byte; 0: not a type the
// host sends
size_t header_size(uint8_t type)
{
    switch (type) {
    case h4::kCommand:
    case h4::kSco:
        return 3;
    case h4::kAcl:
    case h4::kIso:
        return 4;
    default:
        return 0;
    }
}

size_t payload_size(const std::vector<uint8_t>& pkt)
{
    switch (pkt[0]) {
    case h4::kCommand:
    case h4::kSco:
        return pkt[3];
    case h4::kAcl:
        return get16(&pkt[3]);
    default:  // ISO: 14-bit length
        return get16(&pkt[3]) & 0x3fff;
    }
}

}  // namespace

std::span<const HciCommandInfo> hci_commands() { return kCommands; }

const HciCommandInfo* find_hci_command(uint16_t op)
{
    const auto* end = std::end(kCommands);
    const auto* it = std::lower_bound(std::begin(kCommands), end, op,
                                      [](const HciCommandInfo& c, uint16_t o) { return c.opcode < o; });
    return it != end && it->opcode == op ? it : nullptr;
}

std::array<uint8_t, 64> hci_supported_commands()
{
    std::array<uint8_t, 64> bits{};
    for (const HciCommandInfo& c : kCommands) {
        const unsigned ogf = c.opcode >> 10, ocf = c.opcode & 0x3ff;
        const bool channel_sounding = ogf == 0x08 && ocf >= 0x089 && ocf <= 0x096;
        // octets 0..34, and of octet 35 LE Read Maximum Data Length (353,
        // LE Data Length's; not 350..352, LE privacy's, which is not offered)
        if (c.index < 0 || (c.index >= 350 && c.index != 353) || c.index % 10 > 7 || channel_sounding) continue;
        bits[static_cast<size_t>(c.index / 10)] |= static_cast<uint8_t>(1u << (c.index % 10));
    }
    return bits;
}

HciController::HciController(Scheduler* scheduler, Options options)
    : scheduler_(scheduler),
      options_(options),
      inquiry_timer_(scheduler, [this] { on_inquiry(); }),
      page_timer_(scheduler, [this] { on_page(); }),
      name_timer_(scheduler, [this] { on_name(); })
{
    std::memcpy(name_.data(), "Android", 7);
    in_.reserve(256);
}

HciController::~HciController() { stop(); }

void HciController::set_output(Output output)
{
    std::lock_guard lock(mu_);
    if (!stopped_) output_ = std::move(output);
}

void HciController::transport_open(bool open)
{
    std::unique_lock lock(mu_);
    if (stopped_) return;
    // a new H4 stream either way
    open_ = open;
    in_.clear();
    out_.clear();
    stream_++;
    blocked_ = false;
    bad_byte_logged_ = false;
    if (open) {
        stats_.streams++;
    } else {
        reset_state();
    }
    flush(lock);  // the host's offs
}

void HciController::receive(const uint8_t* data, size_t len)
{
    std::unique_lock lock(mu_);
    if (stopped_) return;
    for (size_t i = 0; i < len; i++) {
        const uint8_t b = data[i];
        if (in_.empty() && !header_size(b)) {
            stats_.dropped_bytes++;
            if (!bad_byte_logged_) {
                bad_byte_logged_ = true;
                log(LogLevel::GuestError, kLog, "dropping byte 0x%02x: not the start of an H4 packet", b);
            }
            continue;
        }
        in_.push_back(b);
        const size_t header = 1 + header_size(in_[0]);
        if (in_.size() < header || in_.size() < header + payload_size(in_)) continue;
        handle_packet();
        in_.clear();
    }
    flush(lock);
}

void HciController::writable()
{
    std::unique_lock lock(mu_);
    writable_++;
    blocked_ = false;
    flush(lock);
}

void HciController::stop()
{
    {
        std::lock_guard lock(mu_);
        if (stopped_) return;
        stopped_ = true;
        inquiring_ = paging_ = naming_ = false;
    }
    // without the lock: they wait for a callback that takes it
    inquiry_timer_.cancel();
    page_timer_.cancel();
    name_timer_.cancel();
    std::unique_lock lock(mu_);
    if (!flushed_.wait_for(lock, kStopWait, [this] { return !flushing_; })) {
        log(LogLevel::Error, kLog, "a transport write did not return within 10 s");
        std::abort();
    }
    output_ = nullptr;
    out_.clear();
    in_.clear();
    host_calls_.clear();
    links_.clear();
}

HciController::Stats HciController::stats() const
{
    std::lock_guard lock(mu_);
    return stats_;
}

size_t HciController::pending_output() const
{
    std::lock_guard lock(mu_);
    return out_.size();
}

std::optional<Address> HciController::le_address(uint64_t peripheral) const
{
    std::lock_guard lock(mu_);
    if (!addresses_.known(peripheral)) return std::nullopt;
    return const_cast<AddressMap&>(addresses_).address(peripheral);
}

size_t HciController::le_links() const
{
    std::lock_guard lock(mu_);
    return links_.size();
}

// ---- output (controller -> host) ----

void HciController::event(uint8_t code, const uint8_t* params, size_t len)
{
    if (!open_ || out_.size() + 3 + len > options_.output_limit) {
        stats_.dropped_events++;  // nobody listening, or nobody reading
        return;
    }
    out_.push_back(h4::kEvent);
    out_.push_back(code);
    out_.push_back(static_cast<uint8_t>(len));
    out_.insert(out_.end(), params, params + len);
    stats_.events++;
}

void HciController::command_complete(uint16_t op, const uint8_t* ret, size_t len)
{
    uint8_t p[255];
    len = std::min<size_t>(len, sizeof(p) - 3);
    p[0] = 1;  // the host may send one more command
    put16(p + 1, op);
    std::memcpy(p + 3, ret, len);
    event(hci::kEvCommandComplete, p, 3 + len);
}

void HciController::command_status(uint16_t op, uint8_t status)
{
    uint8_t p[4] = {status, 1, 0, 0};
    put16(p + 2, op);
    event(hci::kEvCommandStatus, p, sizeof(p));
}

void HciController::connection_failed(const uint8_t* addr, uint8_t status)
{
    uint8_t p[11] = {status};
    std::memcpy(p + 3, addr, 6);
    p[9] = 0x01;  // ACL
    event(hci::kEvConnectionComplete, p, sizeof(p));
}

void HciController::name_failed(const uint8_t* addr, uint8_t status)
{
    uint8_t p[1 + 6 + 248] = {status};
    std::memcpy(p + 1, addr, 6);
    event(hci::kEvRemoteNameRequestComplete, p, sizeof(p));
}

void HciController::flush(std::unique_lock<std::mutex>& lock)
{
    if (flushing_) return;  // that call goes on until nothing is left
    flushing_ = true;
    std::vector<uint8_t> chunk;
    for (;;) {
        if (stopped_) break;
        if (!host_calls_.empty()) {
            HostCall c = std::move(host_calls_.front());
            host_calls_.pop_front();
            LeHost* host = options_.le_host;
            lock.unlock();
            switch (c.kind) {
            case HostCall::Kind::Scan:
                host->scan(c.on, c.active);
                break;
            case HostCall::Kind::Connect:
                host->connect(c.peripheral, c.on);
                break;
            case HostCall::Kind::Gatt:
                host->gatt(c.gatt);
                break;
            }
            lock.lock();
            continue;
        }
        if (!output_ || out_.empty() || blocked_) break;
        chunk.assign(out_.begin(), out_.end());
        const uint64_t stream = stream_;
        const uint64_t writable = writable_;
        Output out = output_;
        lock.unlock();
        const size_t n = std::min(out(chunk.data(), chunk.size()), chunk.size());
        lock.lock();
        if (stream_ != stream) continue;  // dropped meanwhile: out_ is a new stream's
        out_.erase(out_.begin(), out_.begin() + static_cast<std::ptrdiff_t>(n));
        // short, and no writable() came during the write: wait for one
        if (n < chunk.size() && writable_ == writable) blocked_ = true;
    }
    flushing_ = false;
    flushed_.notify_all();
}

// ---- procedures ----

uint64_t HciController::page_timeout_ns() const { return uint64_t{page_timeout_} * kSlotNs; }

void HciController::reset_state()
{
    le_reset();
    inquiry_timer_.disarm();
    page_timer_.disarm();
    name_timer_.disarm();
    inquiring_ = paging_ = naming_ = le_connecting_ = false;
    le_scanning_ = false;
    scan_enable_ = 0;
    inquiry_mode_ = 0;
    ssp_host_ = le_host_ = sc_host_ = 0;
    page_timeout_ = 0x2000;
}

void HciController::on_inquiry()
{
    std::unique_lock lock(mu_);
    if (stopped_ || !inquiring_ || scheduler_->clock().now_ns() < inquiry_deadline_) return;
    inquiring_ = false;
    stats_.inquiries_done++;
    const uint8_t status = hci::kSuccess;
    event(hci::kEvInquiryComplete, &status, 1);
    flush(lock);
}

void HciController::on_page()
{
    std::unique_lock lock(mu_);
    if (stopped_ || !paging_ || scheduler_->clock().now_ns() < page_deadline_) return;
    paging_ = false;
    connection_failed(page_addr_.data(), hci::kPageTimeout);
    flush(lock);
}

void HciController::on_name()
{
    std::unique_lock lock(mu_);
    if (stopped_ || !naming_ || scheduler_->clock().now_ns() < name_deadline_) return;
    naming_ = false;
    name_failed(name_addr_.data(), hci::kPageTimeout);
    flush(lock);
}

// ---- input (host -> controller) ----

void HciController::handle_packet()
{
    if (in_[0] == h4::kCommand) {
        handle_command(get16(&in_[1]), in_.data() + 4, in_[3]);
    } else if (in_[0] == h4::kAcl) {
        handle_acl(get16(&in_[1]), in_.data() + 5, get16(&in_[3]));
    } else {
        stats_.data_packets++;  // SCO, ISO: no connection carries them
    }
}

void HciController::handle_command(uint16_t op, const uint8_t* p, uint8_t plen)
{
    stats_.commands++;
    const HciCommandInfo* c = find_hci_command(op);
    if (!c) {
        stats_.unknown++;
        stats_.last_unknown = op;
        log(LogLevel::Debug, kLog, "unknown command 0x%04x", op);
        const uint8_t status = hci::kUnknownCommand;
        command_complete(op, &status, 1);
        return;
    }
    const uint64_t now = scheduler_ ? scheduler_->clock().now_ns() : 0;
    if (c->reply == HciReply::Status) {
        if (handle_le_status(op, p, plen)) return;
        switch (op) {
        case kInquiry: {
            // LAP (3), length (1, in 1.28 s), number of responses (1)
            if (inquiring_) {
                command_status(op, hci::kCommandDisallowed);
                break;
            }
            command_status(op, hci::kSuccess);
            const unsigned units = plen >= 4 ? std::max<unsigned>(p[3], 1) : 8;
            inquiring_ = true;
            inquiry_deadline_ = now + units * kInquiryUnitNs;
            inquiry_timer_.arm_at(inquiry_deadline_);
            stats_.inquiries++;
            break;
        }
        case kCreateConnection:
        case kRemoteNameRequest: {
            // BD_ADDR first; the page finds nobody
            const bool name = op == kRemoteNameRequest;
            if (name ? naming_ : paging_) {
                command_status(op, hci::kCommandDisallowed);
                break;
            }
            command_status(op, hci::kSuccess);
            auto& addr = name ? name_addr_ : page_addr_;
            addr.fill(0);
            std::memcpy(addr.data(), p, std::min<size_t>(plen, 6));
            (name ? naming_ : paging_) = true;
            (name ? name_deadline_ : page_deadline_) = now + page_timeout_ns();
            (name ? name_timer_ : page_timer_).arm_at(now + page_timeout_ns());
            stats_.pages++;
            break;
        }
        case kLeCreateConnection:
            if (le_connecting_) {
                command_status(op, hci::kCommandDisallowed);
                break;
            }
            command_status(op, hci::kSuccess);
            le_connecting_ = true;
            stats_.le_connects++;
            create_ = Create{};
            // scan interval, window, filter policy, peer type, peer, own
            // type, interval min, max, latency, timeout, CE lengths
            if (plen >= 25) {
                create_.policy = p[4];
                create_.peer_type = p[5];
                std::memcpy(create_.peer.data(), p + 6, 6);
                create_.interval = get16(p + 13);
                create_.latency = get16(p + 17);
                create_.timeout = get16(p + 19);
            }
            if (!create_.interval || !create_.timeout) {
                create_.interval = kDefaultInterval;
                create_.latency = 0;
                create_.timeout = kDefaultTimeout;
            }
            le_candidates();
            break;
        default:
            // nearly all of them act on a connection, and there is none
            command_status(op, hci::kUnknownConnection);
            break;
        }
        return;
    }

    uint8_t r[252] = {hci::kSuccess};
    const size_t len = std::clamp<size_t>(c->return_len, 1, sizeof(r));
    switch (op) {
    case kReset:
        reset_state();
        stats_.resets++;
        break;
    case kInquiryCancel:
        inquiring_ = false;
        inquiry_timer_.disarm();
        break;
    case kCreateConnectionCancel:
    case kRemoteNameRequestCancel: {
        const bool name = op == kRemoteNameRequestCancel;
        std::memcpy(r + 1, p, std::min<size_t>(plen, 6));
        if (!(name ? naming_ : paging_)) {
            r[0] = hci::kUnknownConnection;
            break;
        }
        (name ? naming_ : paging_) = false;
        (name ? name_timer_ : page_timer_).disarm();
        command_complete(op, r, len);
        // the attempt ends as one to an unknown connection
        const auto& addr = name ? name_addr_ : page_addr_;
        if (name) {
            name_failed(addr.data(), hci::kUnknownConnection);
        } else {
            connection_failed(addr.data(), hci::kUnknownConnection);
        }
        return;
    }
    case kWriteLocalName:
        name_.fill(0);
        std::memcpy(name_.data(), p, std::min<size_t>(plen, name_.size()));
        break;
    case kReadLocalName:
        std::memcpy(r + 1, name_.data(), name_.size());
        break;
    case kReadPageTimeout:
        put16(r + 1, page_timeout_);
        break;
    case kWritePageTimeout:
        if (plen < 2 || get16(p) == 0) {
            r[0] = hci::kInvalidParameters;
        } else {
            page_timeout_ = get16(p);
        }
        break;
    case kReadScanEnable:
        r[1] = scan_enable_;
        break;
    case kWriteScanEnable:
        scan_enable_ = plen ? p[0] : 0;
        break;
    case kReadClassOfDevice:
        std::memcpy(r + 1, cod_.data(), 3);
        break;
    case kWriteClassOfDevice:
        std::memcpy(cod_.data(), p, std::min<size_t>(plen, 3));
        break;
    case kReadInquiryMode:
        r[1] = inquiry_mode_;
        break;
    case kWriteInquiryMode:
        inquiry_mode_ = plen ? p[0] : 0;
        break;
    case kReadSimplePairingMode:
        r[1] = ssp_host_;
        break;
    case kWriteSimplePairingMode:
        ssp_host_ = plen ? p[0] : 0;
        break;
    case kReadLeHostSupport:
        r[1] = le_host_;
        break;
    case kWriteLeHostSupport:
        le_host_ = plen ? p[0] : 0;
        break;
    case kReadScHostSupport:
        r[1] = sc_host_;
        break;
    case kWriteScHostSupport:
        sc_host_ = plen ? p[0] : 0;
        break;
    case kReadLocalVersion:
        r[1] = kVersion;
        put16(r + 2, 0x0001);  // HCI revision
        r[4] = kVersion;       // LMP
        put16(r + 5, kManufacturer);
        put16(r + 7, 0x0001);  // LMP subversion
        break;
    case kReadLocalCommands: {
        static const std::array<uint8_t, 64> bits = hci_supported_commands();
        std::memcpy(r + 1, bits.data(), bits.size());
        break;
    }
    case kReadLocalFeatures:
        std::memcpy(r + 1, kLmpFeatures0, 8);
        break;
    case kReadLocalExtFeatures: {
        const uint8_t page = plen ? p[0] : 0;
        r[1] = page;
        r[2] = 2;  // maximum page number
        if (page == 0) {
            std::memcpy(r + 3, kLmpFeatures0, 8);
        } else if (page == 1) {
            // the host's features, as the stack wrote them
            r[3] = static_cast<uint8_t>((ssp_host_ ? 0x01 : 0) | (le_host_ ? 0x02 : 0) | (sc_host_ ? 0x08 : 0));
        } else if (page == 2) {
            std::memcpy(r + 3, kLmpFeatures2, 8);
        } else {
            r[0] = hci::kInvalidParameters;
        }
        break;
    }
    case kReadBufferSize:
        put16(r + 1, kAclMtu);
        r[3] = kScoMtu;
        put16(r + 4, kAclBuffers);
        put16(r + 6, kScoBuffers);
        break;
    case kReadBdAddr:
        std::memcpy(r + 1, options_.address.data(), 6);
        break;
    case kLeReadBufferSize:
        put16(r + 1, kLeAclMtu);
        r[3] = kLeAclBuffers;
        break;
    case kLeReadLocalFeatures:
        std::memcpy(r + 1, kLeFeatures, 8);
        break;
    case kLeSetScanParameters:
        // type, interval, window, own address type, filter policy
        if (plen >= 7) {
            scan_type_ = p[0];
            scan_filter_ = p[6];
        }
        if (le_scanning_) host_scan();  // the type changed while on
        break;
    case kLeSetScanEnable: {
        // without the host's central it finds nothing
        const bool on = plen && p[0];
        if (on && !le_scanning_) seen_.clear();
        filter_duplicates_ = plen >= 2 && p[1];
        le_scanning_ = on;
        host_scan();
        break;
    }
    case kLeClearAcceptList:
        accept_list_.clear();
        le_candidates();
        break;
    case kLeAddToAcceptList:
    case kLeRemoveFromAcceptList: {
        if (plen < 7) {
            r[0] = hci::kInvalidParameters;
            break;
        }
        Address a{};
        std::memcpy(a.data(), p + 1, 6);
        const std::pair<uint8_t, Address> entry{p[0], a};
        auto it = std::find(accept_list_.begin(), accept_list_.end(), entry);
        if (op == kLeRemoveFromAcceptList) {
            if (it != accept_list_.end()) accept_list_.erase(it);
        } else if (it == accept_list_.end()) {
            if (accept_list_.size() >= kAcceptListSize) {
                r[0] = hci::kMemoryFull;
                break;
            }
            accept_list_.push_back(entry);
        }
        le_candidates();
        break;
    }
    case kLeSetDataLength: {
        // handle, TX octets, TX time
        const uint16_t h = plen >= 2 ? static_cast<uint16_t>(get16(p) & 0x0fff) : 0;
        put16(r + 1, h);
        if (plen < 6 || !link_at(h)) {
            r[0] = hci::kUnknownConnection;
            break;
        }
        command_complete(op, r, len);
        uint8_t ev[11] = {hci::kLeDataLengthChange};
        put16(ev + 1, h);
        put16(ev + 3, std::clamp<uint16_t>(get16(p + 2), 27, kLeAclMtu));
        put16(ev + 5, std::clamp<uint16_t>(get16(p + 4), 328, 2120));
        put16(ev + 7, kLeAclMtu);
        put16(ev + 9, 2120);
        event(hci::kEvLeMeta, ev, sizeof(ev));
        return;
    }
    case kReadRssi: {
        const uint16_t h = plen >= 2 ? static_cast<uint16_t>(get16(p) & 0x0fff) : 0;
        put16(r + 1, h);
        const Link* l = link_at(h);
        if (!l) {
            r[0] = hci::kUnknownConnection;
            break;
        }
        r[3] = static_cast<uint8_t>(peers_[l->peripheral].rssi);
        break;
    }
    case kLeCreateConnectionCancel: {
        if (!le_connecting_) {
            r[0] = hci::kCommandDisallowed;
            break;
        }
        le_create_end();
        command_complete(op, r, len);
        uint8_t ev[19] = {hci::kLeConnectionComplete, hci::kUnknownConnection};
        event(hci::kEvLeMeta, ev, sizeof(ev));
        return;
    }
    case kLeReadAcceptListSize:
        r[1] = 16;
        break;
    case kLeReadResolvingListSize:
        r[1] = 0;
        break;
    case kLeRand: {
        virtio::EntropySource* source = options_.entropy;
        if (!source) source = &system_entropy_;
        if (!source->fill(r + 1, 8)) r[0] = 0x1f;  // unspecified error
        break;
    }
    case kLeReadSupportedStates:
        for (int i = 0; i < 8; i++) r[1 + i] = static_cast<uint8_t>(kLeStates >> (8 * i));
        break;
    case kLeReadDefaultDataLength:
        put16(r + 1, 27);
        put16(r + 3, 328);
        break;
    case kLeReadMaxDataLength:
        put16(r + 1, 251);
        put16(r + 3, 2120);
        put16(r + 5, 251);
        put16(r + 7, 2120);
        break;
    default:
        break;  // success, zeroed parameters
    }
    command_complete(op, r, len);
}

// ---- LE central (Options::le_host) ----

HciController::Link* HciController::link_of(uint64_t peripheral)
{
    for (auto& [h, l] : links_) {
        if (l.peripheral == peripheral) return &l;
    }
    return nullptr;
}

HciController::Link* HciController::link_at(uint16_t handle)
{
    auto it = links_.find(static_cast<uint16_t>(handle & 0x0fff));
    return it == links_.end() ? nullptr : &it->second;
}

void HciController::host_scan()
{
    if (!options_.le_host) return;
    const bool on = le_scanning_;
    const bool active = scan_type_ == 1;
    if (on == host_scanning_ && (!on || active == host_scan_active_)) return;
    if (on && !host_scanning_) stats_.le_scans++;
    host_scanning_ = on;
    host_scan_active_ = active;
    HostCall c;
    c.kind = HostCall::Kind::Scan;
    c.on = on;
    c.active = active;
    host_calls_.push_back(std::move(c));
}

void HciController::host_connect(uint64_t peripheral, bool on)
{
    if (!options_.le_host) return;
    HostCall c;
    c.kind = HostCall::Kind::Connect;
    c.peripheral = peripheral;
    c.on = on;
    host_calls_.push_back(std::move(c));
}

void HciController::le_candidates()
{
    if (!le_connecting_ || !options_.le_host) return;
    std::set<uint64_t> want;
    auto consider = [&](uint8_t type, const Address& a) {
        if (type != 0x01 && type != 0x03) return;  // the host's are random
        const uint64_t id = addresses_.peripheral(a);
        if (id && !link_of(id)) want.insert(id);
    };
    if (create_.policy == 0) {
        consider(create_.peer_type, create_.peer);
    } else {
        for (const auto& [type, a] : accept_list_) consider(type, a);
    }
    for (auto it = create_.asked.begin(); it != create_.asked.end();) {
        if (want.count(*it)) {
            ++it;
            continue;
        }
        host_connect(*it, false);
        it = create_.asked.erase(it);
    }
    for (uint64_t id : want) {
        if (create_.asked.insert(id).second) host_connect(id, true);
    }
}

void HciController::le_create_end()
{
    for (uint64_t id : create_.asked) host_connect(id, false);
    create_.asked.clear();
    le_connecting_ = false;
}

void HciController::le_reset()
{
    for (auto& [h, l] : links_) host_connect(l.peripheral, false);
    links_.clear();
    le_create_end();
    le_scanning_ = false;
    host_scan();
    accept_list_.clear();
    seen_.clear();
    scan_type_ = scan_filter_ = 0;
    filter_duplicates_ = false;
}

void HciController::advertising_report(uint8_t type, const Address& address, const std::vector<uint8_t>& data,
                                       int8_t rssi)
{
    // one report: event type, address type (random), address, data, RSSI
    uint8_t ev[2 + 1 + 1 + 6 + 1 + ad::kMax + 1];
    size_t n = 0;
    const size_t len = std::min(data.size(), ad::kMax);
    ev[n++] = hci::kLeAdvertisingReport;
    ev[n++] = 1;
    ev[n++] = type;
    ev[n++] = 0x01;
    std::memcpy(ev + n, address.data(), 6);
    n += 6;
    ev[n++] = static_cast<uint8_t>(len);
    std::memcpy(ev + n, data.data(), len);
    n += len;
    ev[n++] = static_cast<uint8_t>(rssi);
    event(hci::kEvLeMeta, ev, n);
    stats_.le_reports++;
}

void HciController::le_connection_complete(uint8_t status, uint16_t handle, const Address& address,
                                           uint16_t interval, uint16_t latency, uint16_t timeout)
{
    uint8_t ev[19] = {hci::kLeConnectionComplete, status};
    put16(ev + 2, handle);
    ev[4] = 0;     // central
    ev[5] = 0x01;  // random
    std::memcpy(ev + 6, address.data(), 6);
    put16(ev + 12, interval);
    put16(ev + 14, latency);
    put16(ev + 16, timeout);
    event(hci::kEvLeMeta, ev, sizeof(ev));
}

void HciController::disconnection_complete(uint16_t handle, uint8_t reason)
{
    uint8_t ev[4] = {hci::kSuccess};
    put16(ev + 1, handle);
    ev[3] = reason;
    event(hci::kEvDisconnectionComplete, ev, sizeof(ev));
    stats_.le_disconnections++;
}

bool HciController::handle_le_status(uint16_t op, const uint8_t* p, uint8_t plen)
{
    switch (op) {
    case kDisconnect:
    case kReadRemoteVersion:
    case kLeReadRemoteFeatures:
    case kLeConnectionUpdate:
    case kLeStartEncryption:
        break;
    default:
        return false;
    }
    Link* l = plen >= 2 ? link_at(get16(p)) : nullptr;
    if (!l) {
        command_status(op, hci::kUnknownConnection);  // no such connection
        return true;
    }
    command_status(op, hci::kSuccess);
    const uint16_t h = l->handle;
    switch (op) {
    case kDisconnect: {
        const uint64_t peripheral = l->peripheral;
        links_.erase(h);
        host_connect(peripheral, false);
        disconnection_complete(h, hci::kLocalTerminated);
        break;
    }
    case kReadRemoteVersion: {
        // status, handle, version, company, subversion
        uint8_t ev[8] = {hci::kSuccess};
        put16(ev + 1, h);
        ev[3] = kVersion;
        put16(ev + 4, 0xffff);
        event(hci::kEvReadRemoteVersionComplete, ev, sizeof(ev));
        break;
    }
    case kLeReadRemoteFeatures: {
        uint8_t ev[12] = {hci::kLeReadRemoteFeaturesComplete, hci::kSuccess};
        put16(ev + 2, h);
        ev[4] = 0x01;  // LE encryption
        event(hci::kEvLeMeta, ev, sizeof(ev));
        break;
    }
    case kLeConnectionUpdate: {
        // handle, interval min, max, latency, timeout, CE lengths
        if (plen >= 10 && get16(p + 2) && get16(p + 8)) {
            l->interval = get16(p + 2);
            l->latency = get16(p + 6);
            l->timeout = get16(p + 8);
        }
        uint8_t ev[10] = {hci::kLeConnectionUpdateComplete, hci::kSuccess};
        put16(ev + 2, h);
        put16(ev + 4, l->interval);
        put16(ev + 6, l->latency);
        put16(ev + 8, l->timeout);
        event(hci::kEvLeMeta, ev, sizeof(ev));
        break;
    }
    case kLeStartEncryption: {
        // no bond, so no key: the peer refuses
        uint8_t ev[4] = {hci::kKeyMissing};
        put16(ev + 1, h);
        event(hci::kEvEncryptionChange, ev, sizeof(ev));
        break;
    }
    default:
        break;
    }
    return true;
}

void HciController::send_l2cap(uint16_t handle, uint16_t cid, const std::vector<uint8_t>& payload)
{
    std::vector<uint8_t> frame;
    frame.reserve(4 + payload.size());
    frame.push_back(static_cast<uint8_t>(payload.size()));
    frame.push_back(static_cast<uint8_t>(payload.size() >> 8));
    frame.push_back(static_cast<uint8_t>(cid));
    frame.push_back(static_cast<uint8_t>(cid >> 8));
    frame.insert(frame.end(), payload.begin(), payload.end());
    const size_t fragments = (frame.size() + kLeAclMtu - 1) / kLeAclMtu;
    if (!open_ || out_.size() + frame.size() + 5 * fragments > options_.output_limit) {
        stats_.dropped_events++;
        return;
    }
    for (size_t off = 0; off < frame.size(); off += kLeAclMtu) {
        const size_t n = std::min<size_t>(kLeAclMtu, frame.size() - off);
        // first automatically flushable, then continuing fragments
        const uint16_t hf = static_cast<uint16_t>(handle | (off == 0 ? 0x2000 : 0x1000));
        out_.push_back(h4::kAcl);
        out_.push_back(static_cast<uint8_t>(hf));
        out_.push_back(static_cast<uint8_t>(hf >> 8));
        out_.push_back(static_cast<uint8_t>(n));
        out_.push_back(static_cast<uint8_t>(n >> 8));
        out_.insert(out_.end(), frame.begin() + static_cast<std::ptrdiff_t>(off),
                    frame.begin() + static_cast<std::ptrdiff_t>(off + n));
        stats_.acl_out++;
    }
}

void HciController::apply(Link& link, AttServer::Out& out)
{
    for (const auto& pdu : out.pdus) {
        if (pdu[0] == att::kErrorRsp) stats_.att_errors++;
        if (pdu[0] == att::kNotification || pdu[0] == att::kIndication) stats_.notifications++;
        send_l2cap(link.handle, kCidAtt, pdu);
    }
    for (auto& r : out.host) {
        stats_.gatt_requests++;
        HostCall c;
        c.kind = HostCall::Kind::Gatt;
        c.gatt = std::move(r);
        host_calls_.push_back(std::move(c));
    }
}

void HciController::handle_acl(uint16_t handle_flags, const uint8_t* data, size_t len)
{
    const uint16_t handle = handle_flags & 0x0fff;
    const unsigned pb = (handle_flags >> 12) & 3;
    Link* l = link_at(handle);
    if (!l) {
        stats_.data_packets++;  // no such connection
        return;
    }
    stats_.acl_in++;
    // the packet is through: its buffer is the host's again
    uint8_t done[5] = {1};
    put16(done + 1, handle);
    put16(done + 3, 1);
    event(hci::kEvNumberOfCompletedPackets, done, sizeof(done));
    if (pb == 0 || pb == 2) {
        l->rx.assign(data, data + len);
    } else if (pb == 1 && !l->rx.empty()) {
        // (not insert(): GCC 13 takes its range copy for an overflow)
        const size_t old = l->rx.size();
        l->rx.resize(old + len);
        if (len) std::memcpy(l->rx.data() + old, data, len);
    } else {
        return;  // a continuation without its start, or the reserved flag
    }
    if (l->rx.size() < 4) return;
    const size_t want = 4u + get16(l->rx.data());
    if (want > kMaxL2cap) {
        l->rx.clear();
        return;
    }
    if (l->rx.size() < want) return;
    std::vector<uint8_t> frame;
    frame.swap(l->rx);
    handle_l2cap(*l, get16(frame.data() + 2), frame.data() + 4, want - 4);
}

void HciController::handle_l2cap(Link& link, uint16_t cid, const uint8_t* p, size_t len)
{
    switch (cid) {
    case kCidAtt: {
        stats_.att_requests++;
        AttServer::Out out;
        link.att->guest_pdu(p, len, &out);
        apply(link, out);
        return;
    }
    case kCidSignaling: {
        // code, identifier, length, data
        if (len < 4) return;
        const uint8_t code = p[0], id = p[1];
        switch (code) {
        case 0x01:  // Command Reject
        case 0x13:  // Connection Parameter Update Response
        case 0x15:  // LE Credit Based Connection Response
        case 0x18:  // Credit Based Connection Response
            return;
        case 0x14:  // LE Credit Based Connection Request: SPSM not supported
            send_l2cap(link.handle, kCidSignaling, {0x15, id, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02, 0});
            return;
        default:  // Command Reject: not understood
            send_l2cap(link.handle, kCidSignaling, {0x01, id, 2, 0, 0, 0});
            return;
        }
    }
    case kCidSmp:
        if (len >= 1 && p[0] == 0x01) {  // Pairing Request: Pairing Failed, not supported
            send_l2cap(link.handle, kCidSmp, {0x05, 0x05});
            stats_.smp_refused++;
        }
        return;
    default:
        return;
    }
}

void HciController::le_make_room()
{
    if (peers_.size() < std::max<size_t>(options_.peer_limit, 1)) return;
    auto listed = [&](uint64_t id) {
        if (!addresses_.known(id)) return false;
        const Address a = addresses_.address(id);
        if (le_connecting_ && create_.policy == 0 && create_.peer == a) return true;
        return std::any_of(accept_list_.begin(), accept_list_.end(), [&](const auto& e) { return e.second == a; });
    };
    auto stalest = peers_.end();
    for (auto it = peers_.begin(); it != peers_.end(); ++it) {
        if (stalest != peers_.end() && it->second.seen >= stalest->second.seen) continue;
        if (link_of(it->first) || create_.asked.count(it->first) || listed(it->first)) continue;
        stalest = it;
    }
    if (stalest == peers_.end()) return;  // all kept: over the limit for now
    addresses_.forget(stalest->first);
    seen_.erase(stalest->first);
    peers_.erase(stalest);
}

void HciController::le_advertisement(const Advertisement& a)
{
    std::unique_lock lock(mu_);
    if (stopped_ || !options_.le_host || a.peripheral == 0) return;
    if (!peers_.count(a.peripheral)) le_make_room();
    Peer& peer = peers_[a.peripheral];
    peer.seen = ++advertisements_;
    if (!a.name.empty()) {
        peer.name = a.name;
        if (Link* l = link_of(a.peripheral)) l->att->set_name(a.name);
    }
    if (a.rssi != 127) peer.rssi = a.rssi;
    if (!le_scanning_) return;
    if (!salted_) {
        uint64_t salt = options_.address_salt;
        if (!salt) {
            virtio::EntropySource* source = options_.entropy ? options_.entropy : &system_entropy_;
            uint8_t b[8] = {};
            if (source->fill(b, sizeof(b))) std::memcpy(&salt, b, sizeof(salt));
        }
        addresses_ = AddressMap(salt ? salt : 0x5eedull);
        salted_ = true;
    }
    const bool made = !addresses_.known(a.peripheral);
    const Address address = addresses_.address(a.peripheral);
    if (made) le_candidates();  // a listed address seen (again)
    if (scan_filter_ & 1) {  // accept list only
        const bool listed = std::any_of(accept_list_.begin(), accept_list_.end(), [&](const auto& e) {
            return (e.first == 0x01 || e.first == 0x03) && e.second == address;
        });
        if (!listed) return flush(lock);
    }
    if (filter_duplicates_ && !seen_.insert(a.peripheral).second) return flush(lock);
    const bool active = scan_type_ == 1;
    const AdvertisingData d = build_advertising_data(a, active);
    std::vector<uint8_t> key = d.adv;
    key.push_back(0xff);
    key.insert(key.end(), d.scan_response.begin(), d.scan_response.end());
    if (scheduler_) {
        const uint64_t now = scheduler_->clock().now_ns();
        if (peer.reported_once && key == peer.reported && now - peer.reported_ns < options_.report_coalesce_ns) {
            return flush(lock);
        }
        peer.reported_ns = now;
    }
    peer.reported = std::move(key);
    peer.reported_once = true;
    stats_.le_ad_dropped += d.dropped;
    const uint8_t type = a.connectable            ? adv::kInd
                         : d.scan_response.empty() ? adv::kNonconnInd
                                                   : adv::kScanInd;
    advertising_report(type, address, d.adv, a.rssi);
    if (active && !d.scan_response.empty()) advertising_report(adv::kScanRsp, address, d.scan_response, a.rssi);
    flush(lock);
}

void HciController::le_connected(uint64_t peripheral, const std::vector<GattAttribute>& database, uint16_t mtu)
{
    std::unique_lock lock(mu_);
    if (stopped_ || !options_.le_host) return;
    if (Link* l = link_of(peripheral)) {
        // its database changed (refused: the old one stays)
        AttServer::Out out;
        l->att->set_database(database, &out);
        apply(*l, out);
        flush(lock);
        return;
    }
    if (!le_connecting_ || !create_.asked.count(peripheral)) {
        host_connect(peripheral, false);  // not wanted (any more)
        flush(lock);
        return;
    }
    create_.asked.erase(peripheral);
    const Address address = addresses_.address(peripheral);
    auto att = std::make_unique<AttServer>(peripheral, &next_request_, mtu);
    AttServer::Out out;
    if (!att->set_database(database, &out)) {
        // a database the table cannot hold: the attempt failed
        host_connect(peripheral, false);
        stats_.le_failed++;
        le_create_end();
        le_connection_complete(hci::kFailedToEstablish, 0, address, 0, 0, 0);
        flush(lock);
        return;
    }
    att->set_name(peers_[peripheral].name);
    uint16_t handle = next_handle_;
    while (links_.count(handle)) handle = static_cast<uint16_t>(handle % 0x0eff + 1);
    next_handle_ = static_cast<uint16_t>(handle % 0x0eff + 1);
    Link& l = links_[handle];
    l.handle = handle;
    l.peripheral = peripheral;
    l.address = address;
    l.att = std::move(att);
    l.interval = create_.interval;
    l.latency = create_.latency;
    l.timeout = create_.timeout;
    le_create_end();
    stats_.le_connections++;
    le_connection_complete(hci::kSuccess, handle, address, l.interval, l.latency, l.timeout);
    apply(l, out);
    flush(lock);
}

void HciController::le_disconnected(uint64_t peripheral, LeReason reason)
{
    std::unique_lock lock(mu_);
    if (stopped_ || !options_.le_host) return;
    if (Link* l = link_of(peripheral)) {
        const uint8_t code = reason == LeReason::Remote  ? hci::kRemoteTerminated
                             : reason == LeReason::Local ? hci::kLocalTerminated
                                                         : hci::kConnectionTimeout;
        const uint16_t h = l->handle;
        links_.erase(h);
        disconnection_complete(h, code);
    } else if (le_connecting_ && create_.asked.count(peripheral)) {
        create_.asked.erase(peripheral);
        stats_.le_failed++;
        le_create_end();
        le_connection_complete(hci::kFailedToEstablish, 0, addresses_.address(peripheral), 0, 0, 0);
    }
    flush(lock);
}

void HciController::le_gatt_result(uint64_t peripheral, uint64_t request, uint8_t att_error,
                                   const std::vector<uint8_t>& value)
{
    std::unique_lock lock(mu_);
    if (stopped_) return;
    Link* l = link_of(peripheral);
    if (!l) return;
    AttServer::Out out;
    l->att->host_result(request, att_error, value, &out);
    apply(*l, out);
    flush(lock);
}

void HciController::le_notification(uint64_t peripheral, uint32_t attribute, const std::vector<uint8_t>& value)
{
    std::unique_lock lock(mu_);
    if (stopped_) return;
    Link* l = link_of(peripheral);
    if (!l) return;
    AttServer::Out out;
    l->att->host_notification(attribute, value, &out);
    apply(*l, out);
    flush(lock);
}

}  // namespace van::devices::bluetooth
