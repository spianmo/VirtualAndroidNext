// SPDX-License-Identifier: GPL-2.0-or-later
//
// The GATT server the guest's GATT client talks to over a connection's
// ATT channel (L2CAP CID 4; devices/README.md, Bluetooth): the host
// peripheral's database (le.h, GattAttribute) laid out as a GATT server
// lays it out, and the ATT protocol answered from that table or through
// the host's GATT client (LeHost::gatt). A pure model: PDUs in, PDUs and
// host requests out; the controller serializes the calls.
//
// Table: handle 1 the GAP service (Device Name: the peripheral's name;
// Appearance 0), then the GATT service (Service Changed: indicate, its
// CCCD), then the host's services in its order, each a service declaration,
// its include declarations, and per characteristic its declaration, its
// value and its descriptors (a CCCD added when a characteristic that
// notifies or indicates has none); a host service of the GAP or GATT UUID
// is left out (ours stand for them). Values: the declarations', the GAP
// characteristics' and the CCCDs' are the table's; a characteristic's
// value and a descriptor's (but a CCCD's) are the host's.
//
// Protocol (ATT, Bluetooth Core Vol 3 Part F): Exchange MTU (the server's
// receive MTU is the host's, 23..517); Find Information; Find By Type
// Value (the table's own values); Read By Type (the table's values, and
// the first host value of that type through one host read); Read By Group
// Type (primary and secondary services; other types: Unsupported Group
// Type); Read and Read Blob (a host value read at its first request; the
// blobs that follow read the value kept from it); Write Request and Write
// Command (to the host; a CCCD's write turns the host's notifications on
// or off, answered once the host confirms); Prepare Write and Execute
// Write (the queue assembled per handle, from offset 0 without gaps, one
// host write each); Handle Value Confirmation. A host value that is not
// readable or writable by its properties is refused here (Read or Write
// Not Permitted); a host error is the ATT error code it gives; Read
// Multiple (both kinds) gets Request Not Supported, a Signed Write Command
// is dropped, unknown requests get Request Not Supported, unknown commands
// are dropped. One request is served at a time (ATT is sequential: a
// request while one waits for the host waits too, at most kMaxQueued).
// The host's notifications go to the guest as Handle Value Notifications
// where its CCCD has notifications on, as Indications where it has only
// indications on (one at a time, until the guest's confirmation; at most
// kMaxIndications wait), and are dropped otherwise; values longer than
// ATT_MTU - 3 are cut as a server cuts them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "van/devices/bluetooth/le.h"

namespace van::devices::bluetooth {

namespace att {
inline constexpr uint8_t kErrorRsp = 0x01;
inline constexpr uint8_t kMtuReq = 0x02;
inline constexpr uint8_t kMtuRsp = 0x03;
inline constexpr uint8_t kFindInfoReq = 0x04;
inline constexpr uint8_t kFindInfoRsp = 0x05;
inline constexpr uint8_t kFindByTypeReq = 0x06;
inline constexpr uint8_t kFindByTypeRsp = 0x07;
inline constexpr uint8_t kReadByTypeReq = 0x08;
inline constexpr uint8_t kReadByTypeRsp = 0x09;
inline constexpr uint8_t kReadReq = 0x0a;
inline constexpr uint8_t kReadRsp = 0x0b;
inline constexpr uint8_t kReadBlobReq = 0x0c;
inline constexpr uint8_t kReadBlobRsp = 0x0d;
inline constexpr uint8_t kReadMultipleReq = 0x0e;
inline constexpr uint8_t kReadByGroupReq = 0x10;
inline constexpr uint8_t kReadByGroupRsp = 0x11;
inline constexpr uint8_t kWriteReq = 0x12;
inline constexpr uint8_t kWriteRsp = 0x13;
inline constexpr uint8_t kPrepareWriteReq = 0x16;
inline constexpr uint8_t kPrepareWriteRsp = 0x17;
inline constexpr uint8_t kExecuteWriteReq = 0x18;
inline constexpr uint8_t kExecuteWriteRsp = 0x19;
inline constexpr uint8_t kNotification = 0x1b;
inline constexpr uint8_t kIndication = 0x1d;
inline constexpr uint8_t kConfirmation = 0x1e;
inline constexpr uint8_t kReadMultipleVariableReq = 0x20;
inline constexpr uint8_t kWriteCmd = 0x52;
inline constexpr uint8_t kSignedWriteCmd = 0xd2;

inline constexpr uint8_t kInvalidHandle = 0x01;
inline constexpr uint8_t kReadNotPermitted = 0x02;
inline constexpr uint8_t kWriteNotPermitted = 0x03;
inline constexpr uint8_t kInvalidPdu = 0x04;
inline constexpr uint8_t kRequestNotSupported = 0x06;
inline constexpr uint8_t kInvalidOffset = 0x07;
inline constexpr uint8_t kPrepareQueueFull = 0x09;
inline constexpr uint8_t kAttributeNotFound = 0x0a;
inline constexpr uint8_t kInvalidValueLength = 0x0d;
inline constexpr uint8_t kUnlikely = 0x0e;
inline constexpr uint8_t kUnsupportedGroupType = 0x10;
inline constexpr uint8_t kCccdImproper = 0xfd;

inline constexpr uint16_t kDefaultMtu = 23;
inline constexpr uint16_t kMaxMtu = 517;
inline constexpr size_t kMaxValue = 512;
}  // namespace att

namespace gatt {
inline constexpr uint16_t kPrimaryService = 0x2800;
inline constexpr uint16_t kSecondaryService = 0x2801;
inline constexpr uint16_t kInclude = 0x2802;
inline constexpr uint16_t kCharacteristic = 0x2803;
inline constexpr uint16_t kCccd = 0x2902;
inline constexpr uint16_t kGapService = 0x1800;
inline constexpr uint16_t kGattService = 0x1801;
inline constexpr uint16_t kDeviceName = 0x2a00;
inline constexpr uint16_t kAppearance = 0x2a01;
inline constexpr uint16_t kServiceChanged = 0x2a05;
}  // namespace gatt

// One attribute of the table
struct GattEntry {
    enum class Source : uint8_t {
        Local,           // value: the table's (a declaration, Appearance)
        DeviceName,      // the peripheral's name
        HostValue,       // a characteristic's value: the host's (host_id)
        HostDescriptor,  // a descriptor's value: the host's (host_id)
        Cccd,            // a CCCD: the guest's configuration (characteristic: its value's handle)
        ServiceChanged,  // Service Changed's value: not readable
    };
    uint16_t handle = 0;
    Uuid type;
    Source source = Source::Local;
    std::vector<uint8_t> value;  // Local
    uint32_t host_id = 0;
    uint8_t properties = 0;   // HostValue: its characteristic's
    uint16_t group_end = 0;   // a service declaration: its last handle
    uint16_t characteristic = 0;  // Cccd: the value handle it configures
};

class GattTable {
public:
    // Laid out from the host's database (see above); false (nothing kept)
    // for a list that is not in the host's order (an include, a
    // characteristic or a descriptor without its service or
    // characteristic before it, an include of a service not in the list),
    // a characteristic or descriptor id of 0 or twice, or a table past
    // handle 0xffff
    bool build(const std::vector<GattAttribute>& host);
    const std::vector<GattEntry>& entries() const { return entries_; }
    const GattEntry* find(uint16_t handle) const;
    // The value handle of a host characteristic, and its CCCD's (0: none)
    uint16_t value_handle(uint32_t host_id) const;
    uint16_t cccd_handle(uint16_t value_handle) const;
    uint16_t service_changed_handle() const { return service_changed_; }
    uint16_t last_handle() const { return entries_.empty() ? 0 : entries_.back().handle; }

private:
    std::vector<GattEntry> entries_;  // by handle, from 1, without gaps
    std::map<uint32_t, uint16_t> values_;    // host characteristic id -> value handle
    std::map<uint16_t, uint16_t> cccds_;     // value handle -> CCCD handle
    uint16_t service_changed_ = 0;
};

class AttServer {
public:
    static constexpr size_t kMaxQueued = 16;       // guest requests waiting
    static constexpr size_t kMaxIndications = 32;  // indications waiting
    static constexpr size_t kMaxPrepared = 64;     // Prepare Write entries
    static constexpr size_t kMaxPreparedBytes = 4096;

    // What a call produced: PDUs for the guest (in order), requests for the
    // host (their ids from the server's counter)
    struct Out {
        std::vector<std::vector<uint8_t>> pdus;
        std::vector<GattRequest> host;
    };
    struct Stats {
        uint64_t requests = 0;       // guest requests and commands
        uint64_t host_requests = 0;  // to the host
        uint64_t errors = 0;         // Error Responses
        uint64_t notifications = 0;  // to the guest
        uint64_t indications = 0;
        uint64_t dropped = 0;        // notifications dropped (not configured, queue full)
    };

    // `peripheral` names the host's; `next_request` the controller's id
    // counter (shared by its connections); `server_mtu` the host's ATT
    // MTU (clamped to 23..517)
    AttServer(uint64_t peripheral, uint64_t* next_request, uint16_t server_mtu);

    // The host's database (again: the request waiting for the host and
    // those queued answered Unlikely Error, a Prepare Write queue dropped
    // so that its Execute Write fails, a Service Changed indication of the
    // whole range where the guest enabled it, every other CCCD back to 0);
    // false: refused by GattTable::build (the old table stays)
    bool set_database(const std::vector<GattAttribute>& db, Out* out);
    // The peripheral's name (the GAP Device Name)
    void set_name(const std::string& name) { name_ = name; }
    // A PDU from the guest's ATT channel
    void guest_pdu(const uint8_t* pdu, size_t len, Out* out);
    // The host's answer to one of the server's requests (att_error 0:
    // success; value: a read's); other ids are ignored
    void host_result(uint64_t request, uint8_t att_error, const std::vector<uint8_t>& value, Out* out);
    // The host's notification or indication of a characteristic
    void host_notification(uint32_t attribute, const std::vector<uint8_t>& value, Out* out);

    uint16_t mtu() const { return mtu_; }
    const GattTable& table() const { return table_; }
    bool waiting() const { return pending_.has_value(); }
    // The guest's configuration of a CCCD (0: none or not a CCCD)
    uint16_t cccd(uint16_t handle) const;
    const Stats& stats() const { return stats_; }

private:
    struct Pending {
        enum class Kind : uint8_t { Read, ReadByType, Write, Cccd, Execute };
        Kind kind = Kind::Read;
        uint8_t opcode = 0;  // the guest's request
        uint16_t handle = 0;
        uint16_t offset = 0;
        uint64_t request = 0;
        uint16_t cccd_value = 0;
    };
    struct Prepared {
        uint16_t handle;
        uint16_t offset;
        std::vector<uint8_t> value;
    };

    void serve(const std::vector<uint8_t>& pdu, Out* out);
    void error(uint8_t opcode, uint16_t handle, uint8_t code, Out* out);
    uint64_t ask(GattOp op, uint32_t attribute, std::vector<uint8_t> value, Out* out);
    void respond_read(uint8_t opcode, uint16_t handle, uint16_t offset, const std::vector<uint8_t>& value, Out* out);
    // A local value (Local, DeviceName, Cccd); none for the host's
    std::optional<std::vector<uint8_t>> local_value(const GattEntry& e) const;
    void find_information(const uint8_t* p, size_t n, Out* out);
    void find_by_type(const uint8_t* p, size_t n, Out* out);
    void read_by_type(const uint8_t* p, size_t n, Out* out);
    void read_by_group(const uint8_t* p, size_t n, Out* out);
    void read(uint8_t opcode, const uint8_t* p, size_t n, Out* out);
    void write(uint8_t opcode, const uint8_t* p, size_t n, Out* out);
    void prepare_write(const uint8_t* p, size_t n, Out* out);
    void execute_write(const uint8_t* p, size_t n, Out* out);
    // The next prepared handle's write to the host, or the response
    void execute_next(Out* out);
    void indicate(uint16_t handle, std::vector<uint8_t> value, Out* out);
    void drain(Out* out);

    uint64_t peripheral_;
    uint64_t* next_request_;
    uint16_t server_mtu_;
    uint16_t mtu_ = att::kDefaultMtu;
    bool mtu_exchanged_ = false;
    std::string name_;
    GattTable table_;
    std::map<uint16_t, uint16_t> cccd_;  // CCCD handle -> the guest's value
    std::optional<Pending> pending_;
    std::deque<std::vector<uint8_t>> queued_;  // guest requests waiting for pending_
    // a host value read at offset 0, for the blobs that follow
    uint16_t cached_handle_ = 0;
    std::vector<uint8_t> cached_;
    std::vector<Prepared> prepared_;
    size_t prepared_bytes_ = 0;
    // the first handle of a Prepare Write queue a database change dropped
    // (0: none): the next Execute Write fails
    uint16_t prepared_lost_ = 0;
    // Execute Write: the assembled writes still to go, in order
    std::deque<std::pair<uint16_t, std::vector<uint8_t>>> executing_;
    bool indicating_ = false;  // an indication waits for its confirmation
    std::deque<std::pair<uint16_t, std::vector<uint8_t>>> indications_;
    Stats stats_;
};

}  // namespace van::devices::bluetooth
