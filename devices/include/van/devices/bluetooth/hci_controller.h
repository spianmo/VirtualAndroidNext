// SPDX-License-Identifier: GPL-2.0-or-later
//
// A Bluetooth controller behind an H4 transport: the host end of the stock
// emulator's console port "bluetooth", which the guest's bt_vhci_forwarder
// joins to /dev/vhci, so the guest's kernel gets hci0 and its Bluetooth HAL
// and stack drive it. The logic is ported from the user's earlier project's
// va-bluetooth controller (GPL-2.0-or-later); no QEMU code.
//
// A dual-mode Bluetooth 4.2 controller without a radio: HCI and LMP version
// 8, manufacturer 0x00e0, LMP feature pages 0..2, LE features 0x3d
// (encryption, extended reject, peripheral-initiated features exchange,
// ping, data length extension: no privacy, extended advertising or
// isochronous channels, so the stack uses only the legacy LE commands).
//
//  - Every command of the guest stack's own table (hci_table.inc, made by
//    tools/bt/hci_gen.py) gets its reply kind; a Command Complete carries
//    the table's return parameter size, status success and zeroes unless
//    modelled below. Command Status for a command that is not modelled:
//    Unknown Connection Identifier (0x02; they act on a connection, and
//    there is none).
//  - Any other opcode, the vendor group's among them (the stack's
//    LE_GET_VENDOR_CAPABILITIES 0xfd53): Command Complete with Unknown HCI
//    Command (0x01).
//  - Supported Commands lists the table's commands of Bluetooth 4.2 and LE
//    Data Length (octets 0..34, index below 350, and LE Read Maximum Data
//    Length, 353; not LE privacy's 350..352, which is not offered) but LE Channel Sounding
//    (OGF 0x08, OCF 0x089..0x096, which Core 6.0 placed in bits the removal
//    of AMP freed), so the stack never sends a command that has no answer.
//  - Modelled: reset; identity, buffers, features, BD_ADDR; local name,
//    class of device, scan enable, inquiry mode, page timeout, the host's
//    SSP, LE and Secure Connections support (feature page 1); LE buffer
//    size, accept list size 16, resolving list size 0, supported states,
//    data lengths, LE_Rand (EntropySource).
//  - No radio: an inquiry ends with Inquiry Complete after its length
//    (n x 1.28 s) and no result (a second one while it runs is Command
//    Disallowed; Inquiry Cancel ends it without the event); an LE scan
//    finds nothing; Create Connection and Remote Name Request fail with
//    Page Timeout (0x04) after the page timeout (Write Page Timeout,
//    default 0x2000 slots = 5.12 s), and their cancels end them with
//    Unknown Connection Identifier; LE Create Connection stays pending
//    until LE Create Connection Cancel (then LE Connection Complete, 0x02).
//  - ACL, SCO and ISO packets are dropped: there is no connection.
//
// H4: one type byte (1 command, 2 ACL, 3 SCO, 4 event, 5 ISO) before each
// packet. A byte that cannot start a packet is dropped (counted). Every
// event allows the host one more command (Num_HCI_Command_Packets 1).
//
// Transport: the controller writes events through Output, which takes what
// it can; the rest waits (up to Options::output_limit bytes, then events
// are dropped and counted) until writable(). Events while the transport is
// closed are dropped. Opening or closing it starts a new H4 stream (no
// partial packet or queued event carries over); a close also resets the
// controller.
//
// Threading: receive(), transport_open() and writable() may come from any
// thread, the timers' callbacks run on the Scheduler's; the controller
// serializes them with a lock of its own and never calls Output with it
// held, so Output may take the transport's lock and may call receive()
// or writable() again. One call of Output at a time, in stream order.
// stop() cancels the timers, waits for a write in progress (10 s at most,
// then the process aborts, as Timer does) and detaches Output: nothing is
// written after it returns. Never call stop() from Output, from a timer
// or with a lock Output takes.
#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <span>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/virtio/rng.h"

namespace van::devices::bluetooth {

namespace h4 {
inline constexpr uint8_t kCommand = 1;
inline constexpr uint8_t kAcl = 2;
inline constexpr uint8_t kSco = 3;
inline constexpr uint8_t kEvent = 4;
inline constexpr uint8_t kIso = 5;
}  // namespace h4

namespace hci {
inline constexpr uint8_t kEvInquiryComplete = 0x01;
inline constexpr uint8_t kEvConnectionComplete = 0x03;
inline constexpr uint8_t kEvRemoteNameRequestComplete = 0x07;
inline constexpr uint8_t kEvCommandComplete = 0x0e;
inline constexpr uint8_t kEvCommandStatus = 0x0f;
inline constexpr uint8_t kEvLeMeta = 0x3e;
inline constexpr uint8_t kLeConnectionComplete = 0x01;  // LE Meta subevent

inline constexpr uint8_t kSuccess = 0x00;
inline constexpr uint8_t kUnknownCommand = 0x01;
inline constexpr uint8_t kUnknownConnection = 0x02;
inline constexpr uint8_t kPageTimeout = 0x04;
inline constexpr uint8_t kCommandDisallowed = 0x0c;
inline constexpr uint8_t kInvalidParameters = 0x12;

constexpr uint16_t opcode(uint16_t ogf, uint16_t ocf) { return static_cast<uint16_t>(ogf << 10 | ocf); }
}  // namespace hci

enum class HciReply : uint8_t { Complete, Status };

// One command of the guest stack's table
struct HciCommandInfo {
    uint16_t opcode;
    HciReply reply;
    uint16_t return_len;  // Command Complete parameters, status included
    int16_t index;        // Supported Commands bit (octet * 10 + bit), -1: none
    const char* name;
};

// The table, sorted by opcode.
std::span<const HciCommandInfo> hci_commands();
const HciCommandInfo* find_hci_command(uint16_t opcode);
// The Supported Commands bitmap the controller reports.
std::array<uint8_t, 64> hci_supported_commands();

class HciController {
public:
    struct Options {
        // BD_ADDR in wire order (little-endian): 00:1a:7d:da:71:13
        std::array<uint8_t, 6> address = {0x13, 0x71, 0xda, 0x7d, 0x1a, 0x00};
        // LE_Rand's source; null: the system's (SystemEntropySource)
        virtio::EntropySource* entropy = nullptr;
        // Events waiting for the transport, at most
        size_t output_limit = 256 * 1024;
    };
    // Writes H4 bytes to the host stack; returns how many it took.
    using Output = std::function<size_t(const uint8_t* data, size_t len)>;

    struct Stats {
        uint64_t commands = 0;
        uint64_t unknown = 0;        // answered Unknown HCI Command
        uint16_t last_unknown = 0;   // its opcode
        uint64_t resets = 0;
        uint64_t inquiries = 0;      // started
        uint64_t inquiries_done = 0; // ended by Inquiry Complete
        uint64_t pages = 0;          // Create Connection and Remote Name Request
        uint64_t data_packets = 0;   // ACL, SCO, ISO: dropped
        uint64_t events = 0;         // queued for the transport
        uint64_t dropped_events = 0; // transport closed or output_limit
        uint64_t dropped_bytes = 0;  // not an H4 packet
        uint64_t streams = 0;        // transport opens
    };

    // `scheduler` runs the procedures' timers (null: they never end) and
    // must outlive the controller.
    explicit HciController(Scheduler* scheduler) : HciController(scheduler, Options{}) {}
    HciController(Scheduler* scheduler, Options options);
    ~HciController();
    HciController(const HciController&) = delete;
    HciController& operator=(const HciController&) = delete;

    // The transport's writer (before it opens); null detaches it.
    void set_output(Output output);
    // The host stack opened (true) or closed the transport.
    void transport_open(bool open);
    // H4 bytes from the host stack; takes them all.
    void receive(const uint8_t* data, size_t len);
    // The transport has room again after a short write.
    void writable();
    // Idempotent; see Threading.
    void stop();

    Stats stats() const;
    // Event bytes waiting for the transport.
    size_t pending_output() const;

private:
    void handle_packet();
    void handle_command(uint16_t opcode, const uint8_t* p, uint8_t plen);
    void event(uint8_t code, const uint8_t* params, size_t len);
    void command_complete(uint16_t opcode, const uint8_t* ret, size_t len);
    void command_status(uint16_t opcode, uint8_t status);
    void connection_failed(const uint8_t* addr, uint8_t status);
    void name_failed(const uint8_t* addr, uint8_t status);
    void reset_state();
    uint64_t page_timeout_ns() const;
    void on_inquiry();
    void on_page();
    void on_name();
    // Writes what is queued; with lock_ held, which it drops around Output.
    void flush(std::unique_lock<std::mutex>& lock);

    Scheduler* const scheduler_;
    const Options options_;
    virtio::SystemEntropySource system_entropy_;
    mutable std::mutex mu_;
    std::condition_variable flushed_;
    // under mu_
    Output output_;
    bool open_ = false;
    bool stopped_ = false;
    std::vector<uint8_t> in_;     // the H4 packet being reassembled
    std::deque<uint8_t> out_;     // events waiting for the transport
    uint64_t stream_ = 0;         // changes when out_ is dropped
    bool flushing_ = false;
    bool blocked_ = false;        // a short write: until writable()
    uint64_t writable_ = 0;       // writable() calls
    Stats stats_;
    bool bad_byte_logged_ = false;
    // the host stack's settings
    std::array<uint8_t, 248> name_{};
    std::array<uint8_t, 3> cod_{};
    uint8_t scan_enable_ = 0;
    uint8_t inquiry_mode_ = 0;
    uint8_t ssp_host_ = 0;
    uint8_t le_host_ = 0;
    uint8_t sc_host_ = 0;
    uint16_t page_timeout_ = 0x2000;
    bool le_scanning_ = false;
    // procedures in progress, with their deadlines (a callback that was
    // already running when its procedure ended finds a later deadline)
    bool inquiring_ = false;
    uint64_t inquiry_deadline_ = 0;
    bool paging_ = false;
    uint64_t page_deadline_ = 0;
    std::array<uint8_t, 6> page_addr_{};
    bool naming_ = false;
    uint64_t name_deadline_ = 0;
    std::array<uint8_t, 6> name_addr_{};
    bool le_connecting_ = false;
    // last: destroyed before the state their callbacks touch
    Timer inquiry_timer_;
    Timer page_timer_;
    Timer name_timer_;
};

}  // namespace van::devices::bluetooth
