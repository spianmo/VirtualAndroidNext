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
//  - With the host's LE central (Options::le_host, le.h) the controller
//    has a radio for the LE central role (below); without one it stays as
//    above.
//
// LE central (Options::le_host): the host's peripherals reach the guest
// as LE devices with random static addresses (le.h, AddressMap; made per
// controller from its salt and the host's id). At most
// Options::peer_limit peripherals are kept: a new one beyond lets the one
// seen longest ago go that is neither linked, asked for nor listed (the
// accept list, a pending direct connection's peer), with its address,
// the same again when it is seen again; an address made while LE Create
// Connection is pending is considered for it.
//  - Scan: LE Set Scan Parameters (type, filter policy) and LE Set Scan
//    Enable turn the host's scan on and off (LeHost::scan(), active for an
//    active scan); each host advertisement (le_advertisement()) while it
//    is on is an LE Advertising Report (ADV_IND for a connectable
//    peripheral, else ADV_SCAN_IND or ADV_NONCONN_IND) and, for an active
//    scan, a SCAN_RSP after it with what did not fit
//    (build_advertising_data()); the guest's filter duplicates (one report
//    per address per enable) and accept-list-only filter policies are
//    honoured; an identical report of an address within
//    Options::report_coalesce_ns is not sent again.
//  - The Filter Accept List (16 entries): add, remove, clear.
//  - LE Create Connection: Command Status, then the host is asked to
//    connect (LeHost::connect(on)) to every accept-list entry that is one
//    of its peripherals (initiator filter policy 1, the stack's) or to the
//    peer address (policy 0); the first that the host reports connected
//    with its GATT database (le_connected()) gets a connection handle and
//    LE Connection Complete (success, central, the peer's random address,
//    the command's minimum interval, latency and supervision timeout); the
//    others are cancelled. A peripheral the host could not connect
//    (le_disconnected() while it is asked for) ends the attempt with LE
//    Connection Complete 0x3e (connection failed to be established). LE
//    Create Connection Cancel ends it with 0x02 and cancels the host's
//    attempts; until then an attempt waits (the host's connect has no
//    timeout, nor has a controller's).
//  - Connections: Disconnect (Command Status, the host's connect off,
//    Disconnection Complete 0x16); the host's end of a link is
//    Disconnection Complete with 0x13 (the peripheral), 0x08 (lost) or
//    0x16 (the host's side). Read Remote Version Information (version
//    8, company 0xffff), LE Read Remote Features (encryption), LE
//    Connection Update (the command's minimum interval, latency and
//    timeout) complete at once; LE Start Encryption ends with Encryption
//    Change 0x06 (key missing: there is no bond); LE Set Data Length
//    answers and reports the change; Read RSSI the last advertisement's.
//    For an unknown handle these are Unknown Connection Identifier.
//  - ACL: Number Of Completed Packets for every packet of a connection
//    (the host's 8 LE buffers of 251 bytes), others dropped; L2CAP basic
//    frames reassembled (up to kMaxL2cap bytes) and sent to the guest in
//    fragments of 251. CID 4: the connection's AttServer (att_server.h),
//    its requests to the host as LeHost::gatt() and the host's answers
//    (le_gatt_result()) and notifications (le_notification()) back; a
//    second database while connected (le_connected() again) is a
//    database change (Service Changed). CID 5 (LE signalling): LE Credit
//    Based Connection Requests refused (SPSM not supported), Command
//    Reject for every other request. CID 6 (SMP): a Pairing Request gets
//    Pairing Failed, Pairing Not Supported (the host pairs with the
//    peripheral on its own). Other CIDs are dropped.
//  - A reset or the transport's close ends every connection, attempt and
//    scan (the host's offs).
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
// thread, the timers' callbacks run on the Scheduler's, the le_*()
// pushes from any thread; the controller serializes them with a lock of
// its own and never calls Output or the LeHost with it held, so Output
// may take the transport's lock and may call receive() or writable()
// again, and the LeHost may push. One call of Output at a time, in stream
// order; one call of the LeHost at a time, in order.
// stop() cancels the timers, waits for a write or LeHost call in progress
// (10 s at most, then the process aborts, as Timer does) and detaches
// Output: nothing is written and the LeHost is not called after it
// returns. Never call stop() from Output, the LeHost, a timer or with a
// lock Output takes.
#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "van/devices/bluetooth/att_server.h"
#include "van/devices/bluetooth/le.h"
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
inline constexpr uint8_t kEvDisconnectionComplete = 0x05;
inline constexpr uint8_t kEvRemoteNameRequestComplete = 0x07;
inline constexpr uint8_t kEvEncryptionChange = 0x08;
inline constexpr uint8_t kEvReadRemoteVersionComplete = 0x0c;
inline constexpr uint8_t kEvCommandComplete = 0x0e;
inline constexpr uint8_t kEvCommandStatus = 0x0f;
inline constexpr uint8_t kEvNumberOfCompletedPackets = 0x13;
inline constexpr uint8_t kEvLeMeta = 0x3e;
// LE Meta subevents
inline constexpr uint8_t kLeConnectionComplete = 0x01;
inline constexpr uint8_t kLeAdvertisingReport = 0x02;
inline constexpr uint8_t kLeConnectionUpdateComplete = 0x03;
inline constexpr uint8_t kLeReadRemoteFeaturesComplete = 0x04;
inline constexpr uint8_t kLeDataLengthChange = 0x07;

inline constexpr uint8_t kSuccess = 0x00;
inline constexpr uint8_t kUnknownCommand = 0x01;
inline constexpr uint8_t kUnknownConnection = 0x02;
inline constexpr uint8_t kPageTimeout = 0x04;
inline constexpr uint8_t kKeyMissing = 0x06;
inline constexpr uint8_t kMemoryFull = 0x07;
inline constexpr uint8_t kConnectionTimeout = 0x08;
inline constexpr uint8_t kCommandDisallowed = 0x0c;
inline constexpr uint8_t kInvalidParameters = 0x12;
inline constexpr uint8_t kRemoteTerminated = 0x13;
inline constexpr uint8_t kLocalTerminated = 0x16;
inline constexpr uint8_t kFailedToEstablish = 0x3e;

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
        // The host's LE central (must outlive the controller); null: no radio
        LeHost* le_host = nullptr;
        // The peripherals' addresses' salt; 0: from `entropy`
        uint64_t address_salt = 0;
        // An identical advertising report of an address again within this
        // is not sent
        uint64_t report_coalesce_ns = 100 * kNsPerMs;
        // Host peripherals kept at most (their names, last reports and
        // addresses): a new one beyond lets the one seen longest ago go
        // that is not linked, asked for or listed
        size_t peer_limit = 1024;
    };
    // An L2CAP frame from the host stack, at most (larger ones are dropped)
    static constexpr size_t kMaxL2cap = 4 + 2048;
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
        uint64_t data_packets = 0;   // ACL without a connection, SCO, ISO: dropped
        uint64_t events = 0;         // queued for the transport
        uint64_t dropped_events = 0; // transport closed or output_limit
        uint64_t dropped_bytes = 0;  // not an H4 packet
        uint64_t streams = 0;        // transport opens
        // LE central
        uint64_t le_scans = 0;          // the host's scan turned on
        uint64_t le_reports = 0;        // advertising reports (a SCAN_RSP counts too)
        uint64_t le_ad_dropped = 0;     // AD structures that fit nowhere
        uint64_t le_connects = 0;       // LE Create Connection
        uint64_t le_connections = 0;    // ... completed with a connection
        uint64_t le_failed = 0;         // ... ended by a host's failure
        uint64_t le_disconnections = 0; // Disconnection Complete
        uint64_t acl_in = 0;            // ACL packets of a connection
        uint64_t acl_out = 0;           // ACL packets to the host stack
        uint64_t att_requests = 0;      // ATT requests and commands
        uint64_t gatt_requests = 0;     // LeHost::gatt() calls
        uint64_t att_errors = 0;        // ATT Error Responses
        uint64_t notifications = 0;     // Handle Value Notifications and Indications
        uint64_t smp_refused = 0;       // Pairing Requests answered Pairing Not Supported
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

    // The host LE central's pushes (Options::le_host; ignored without
    // one): an advertisement; a peripheral connected (after a connect(on))
    // with its GATT database and ATT MTU, or its database changed; a
    // peripheral that could not be connected or whose link ended (also
    // after a connect(off)); the result of a GattRequest (att_error 0:
    // success, else the ATT error code; value: a read's); a
    // characteristic's notification or indication.
    void le_advertisement(const Advertisement& advertisement);
    void le_connected(uint64_t peripheral, const std::vector<GattAttribute>& database, uint16_t mtu);
    void le_disconnected(uint64_t peripheral, LeReason reason);
    void le_gatt_result(uint64_t peripheral, uint64_t request, uint8_t att_error, const std::vector<uint8_t>& value);
    void le_notification(uint64_t peripheral, uint32_t attribute, const std::vector<uint8_t>& value);

    Stats stats() const;
    // Event bytes waiting for the transport.
    size_t pending_output() const;
    // The guest's address of a host peripheral (made by an advertisement)
    std::optional<Address> le_address(uint64_t peripheral) const;
    // LE connections now
    size_t le_links() const;

private:
    struct HostCall {
        enum class Kind : uint8_t { Scan, Connect, Gatt } kind = Kind::Scan;
        bool on = false;
        bool active = false;
        uint64_t peripheral = 0;
        GattRequest gatt;
    };
    // An LE connection
    struct Link {
        uint16_t handle = 0;
        uint64_t peripheral = 0;
        Address address{};
        std::unique_ptr<AttServer> att;
        std::vector<uint8_t> rx;  // an L2CAP frame being reassembled
        uint16_t interval = 0, latency = 0, timeout = 0;
    };
    // What the controller knows of a host peripheral
    struct Peer {
        std::string name;
        uint64_t seen = 0;  // the advertisement's number (le_advertisement())
        int8_t rssi = 127;
        uint64_t reported_ns = 0;
        bool reported_once = false;
        std::vector<uint8_t> reported;  // the last report's data
    };

    void handle_packet();
    void handle_command(uint16_t opcode, const uint8_t* p, uint8_t plen);
    // An LE command of the Command Status kind (false: not one of them)
    bool handle_le_status(uint16_t opcode, const uint8_t* p, uint8_t plen);
    void handle_acl(uint16_t handle_flags, const uint8_t* data, size_t len);
    void handle_l2cap(Link& link, uint16_t cid, const uint8_t* p, size_t len);
    void apply(Link& link, AttServer::Out& out);
    void send_l2cap(uint16_t handle, uint16_t cid, const std::vector<uint8_t>& payload);
    void advertising_report(uint8_t type, const Address& address, const std::vector<uint8_t>& data, int8_t rssi);
    void le_connection_complete(uint8_t status, uint16_t handle, const Address& address, uint16_t interval,
                                uint16_t latency, uint16_t timeout);
    void disconnection_complete(uint16_t handle, uint8_t reason);
    void host_scan();
    void host_connect(uint64_t peripheral, bool on);
    // The host's attempts of the pending LE Create Connection: those it
    // wants now asked for, the others cancelled
    void le_candidates();
    // The pending LE Create Connection ends: the host's attempts cancelled
    void le_create_end();
    // Room for a new peer (Options::peer_limit): the one seen longest ago
    // that is not linked, asked for or listed goes, with its address
    void le_make_room();
    Link* link_of(uint64_t peripheral);
    Link* link_at(uint16_t handle);
    // Ends every LE connection, attempt and the scan (the host's offs)
    void le_reset();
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
    // the LE central (under mu_)
    std::deque<HostCall> host_calls_;  // for the host, in order (flush())
    AddressMap addresses_;
    bool salted_ = false;  // addresses_ has its salt (at the first report)
    std::map<uint64_t, Peer> peers_;
    uint64_t advertisements_ = 0;  // le_advertisement() calls, Peer::seen
    uint8_t scan_type_ = 0;     // 0 passive, 1 active
    uint8_t scan_filter_ = 0;   // the scan's filter policy
    bool filter_duplicates_ = false;
    std::set<uint64_t> seen_;   // reported since the scan's enable (filter duplicates)
    bool host_scanning_ = false;
    bool host_scan_active_ = false;
    std::vector<std::pair<uint8_t, Address>> accept_list_;
    struct Create {
        uint8_t policy = 0;
        uint8_t peer_type = 0;
        Address peer{};
        uint16_t interval = 0, latency = 0, timeout = 0;
        std::set<uint64_t> asked;  // the host's attempts
    } create_;
    std::map<uint16_t, Link> links_;
    uint16_t next_handle_ = 1;
    uint64_t next_request_ = 0;
    // last: destroyed before the state their callbacks touch
    Timer inquiry_timer_;
    Timer page_timer_;
    Timer name_timer_;
};

}  // namespace van::devices::bluetooth
