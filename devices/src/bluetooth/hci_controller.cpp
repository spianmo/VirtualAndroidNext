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
constexpr uint16_t kCreateConnectionCancel = opcode(0x01, 0x008);
constexpr uint16_t kRemoteNameRequest = opcode(0x01, 0x019);
constexpr uint16_t kRemoteNameRequestCancel = opcode(0x01, 0x01a);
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
constexpr uint16_t kLeReadBufferSize = opcode(0x08, 0x002);
constexpr uint16_t kLeReadLocalFeatures = opcode(0x08, 0x003);
constexpr uint16_t kLeSetScanEnable = opcode(0x08, 0x00c);
constexpr uint16_t kLeCreateConnection = opcode(0x08, 0x00d);
constexpr uint16_t kLeCreateConnectionCancel = opcode(0x08, 0x00e);
constexpr uint16_t kLeReadAcceptListSize = opcode(0x08, 0x00f);
constexpr uint16_t kLeRand = opcode(0x08, 0x018);
constexpr uint16_t kLeReadSupportedStates = opcode(0x08, 0x01c);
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
    std::lock_guard lock(mu_);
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
    while (!stopped_ && output_ && !out_.empty() && !blocked_) {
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
    } else {
        stats_.data_packets++;  // ACL, SCO, ISO: no connection carries them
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
            command_status(op, le_connecting_ ? hci::kCommandDisallowed : hci::kSuccess);
            le_connecting_ = true;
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
    case kLeSetScanEnable:
        le_scanning_ = plen && p[0];  // it finds nothing
        break;
    case kLeCreateConnectionCancel: {
        if (!le_connecting_) {
            r[0] = hci::kCommandDisallowed;
            break;
        }
        le_connecting_ = false;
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

}  // namespace van::devices::bluetooth
