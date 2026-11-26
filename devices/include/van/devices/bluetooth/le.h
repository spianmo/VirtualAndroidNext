// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host's Bluetooth LE central behind the controller (hci_controller.h,
// devices/README.md, Bluetooth): what the host reports and what the
// controller asks of it, in the host's own terms (CoreBluetooth's: a
// peripheral is an id, never an address; its GATT database is a list of
// services, characteristics and descriptors with ids of the host's), and
// the pure parts of the translation to the guest's HCI: the advertising
// data rebuilt from an advertisement, and the random static address of
// each peripheral. Facts of the interface only (Bluetooth Core: GAP AD
// types, HCI LE event types).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace van::devices::bluetooth {

// A UUID as the host gives it (CBUUID.data: the bytes in the order the
// UUID is written, big-endian): 2, 4 or 16 bytes; size 0 is no UUID
struct Uuid {
    std::array<uint8_t, 16> be{};
    uint8_t size = 0;

    static Uuid of16(uint16_t v);
    // From the bytes as written (2, 4 or 16; anything else: size 0)
    static Uuid of(const uint8_t* be, size_t len);
    bool valid() const { return size == 2 || size == 4 || size == 16; }
    // The 16-bit value of a 2-byte UUID, or of a 128-bit one on the
    // Bluetooth base UUID (0000xxxx-0000-1000-8000-00805f9b34fb); else none
    std::optional<uint16_t> short16() const;
    // As ATT carries it, little-endian: 2 bytes for a 16-bit UUID (also one
    // on the base UUID), else the 16 bytes of its 128-bit form (a 32-bit
    // UUID on the base UUID)
    std::vector<uint8_t> att() const;
    // As the AD structures carry it, little-endian, at its own size
    std::vector<uint8_t> le() const;
    bool operator==(const Uuid& o) const;
};

struct ServiceData {
    Uuid uuid;
    std::vector<uint8_t> data;
};

// One advertisement of a peripheral as the host saw it (advertisementData)
struct Advertisement {
    uint64_t peripheral = 0;  // the host's id, nonzero
    int8_t rssi = 127;        // dBm; 127: unknown
    bool connectable = false;
    std::string name;  // the local name (UTF-8), empty: none
    std::optional<int8_t> tx_power;
    std::vector<Uuid> services;
    std::vector<Uuid> solicited;
    std::optional<std::vector<uint8_t>> manufacturer;  // company id first, as received
    std::vector<ServiceData> service_data;
};

namespace ad {
inline constexpr uint8_t kFlags = 0x01;
inline constexpr uint8_t kIncomplete16 = 0x02;
inline constexpr uint8_t kComplete16 = 0x03;
inline constexpr uint8_t kIncomplete32 = 0x04;
inline constexpr uint8_t kComplete32 = 0x05;
inline constexpr uint8_t kIncomplete128 = 0x06;
inline constexpr uint8_t kComplete128 = 0x07;
inline constexpr uint8_t kShortName = 0x08;
inline constexpr uint8_t kCompleteName = 0x09;
inline constexpr uint8_t kTxPower = 0x0a;
inline constexpr uint8_t kSolicited16 = 0x14;
inline constexpr uint8_t kSolicited128 = 0x15;
inline constexpr uint8_t kServiceData16 = 0x16;
inline constexpr uint8_t kSolicited32 = 0x1f;
inline constexpr uint8_t kServiceData32 = 0x20;
inline constexpr uint8_t kServiceData128 = 0x21;
inline constexpr uint8_t kManufacturer = 0xff;
// Flags: LE General Discoverable, BR/EDR not supported
inline constexpr uint8_t kDiscoverable = 0x06;
inline constexpr uint8_t kNotDiscoverable = 0x04;
inline constexpr size_t kMax = 31;  // a legacy advertising PDU's data
}  // namespace ad

// The legacy advertising data of an advertisement: the ADV's 31 bytes and,
// where the scan takes scan responses, the SCAN_RSP's 31. Flags first
// (discoverable for a connectable peripheral, so the guest's discovery
// lists it; not discoverable otherwise); then, each in the ADV where it
// fits, else in the scan response: the 16-, 32- and 128-bit service UUID
// lists, manufacturer data, service data, TX power, the solicited UUIDs,
// the local name. A UUID list or the name that fits in neither is cut to
// the room left (an incomplete list, a shortened name at a UTF-8 boundary)
// where at least one UUID or character fits; anything else that does not
// fit is dropped and counted.
struct AdvertisingData {
    std::vector<uint8_t> adv;
    std::vector<uint8_t> scan_response;
    size_t dropped = 0;  // AD structures left out or cut
};
AdvertisingData build_advertising_data(const Advertisement& a, bool scan_response);

// HCI LE Advertising Report event types
namespace adv {
inline constexpr uint8_t kInd = 0x00;
inline constexpr uint8_t kScanInd = 0x02;
inline constexpr uint8_t kNonconnInd = 0x03;
inline constexpr uint8_t kScanRsp = 0x04;
}  // namespace adv

using Address = std::array<uint8_t, 6>;  // wire order, little-endian

// The guest's address of each host peripheral: random static (the two top
// bits 1), from a salt (per controller) and the id, never all ones or all
// zeros in its random part, unique, kept until forgotten (made again, it
// is the same unless another peripheral took it meanwhile); both ways.
class AddressMap {
public:
    explicit AddressMap(uint64_t salt = 0) : salt_(salt) {}
    // The peripheral's address (made at the first call)
    Address address(uint64_t peripheral);
    void forget(uint64_t peripheral);
    // The peripheral of an address the map made; 0: none
    uint64_t peripheral(const Address& address) const;
    bool known(uint64_t peripheral) const { return by_id_.count(peripheral) != 0; }
    size_t size() const { return by_id_.size(); }

private:
    uint64_t salt_;
    std::map<uint64_t, Address> by_id_;
    std::map<Address, uint64_t> by_address_;
};

// A GATT attribute of the host's database (CoreBluetooth's services,
// included services, characteristics and descriptors), in its order: a
// service, its includes, then each of its characteristics followed by that
// characteristic's descriptors; then the next service
enum class GattKind : uint8_t { PrimaryService, SecondaryService, Include, Characteristic, Descriptor };
struct GattAttribute {
    GattKind kind = GattKind::PrimaryService;
    // The host's id (nonzero, unique in the database): of a characteristic
    // or a descriptor the GATT requests name; of a service the includes name
    uint32_t id = 0;
    Uuid uuid;
    // A characteristic's properties (CBCharacteristicProperties; the low 8
    // bits are the Core's)
    uint32_t properties = 0;
    // An include: the id of the service it includes
    uint32_t include = 0;
};

namespace prop {
inline constexpr uint8_t kRead = 0x02;
inline constexpr uint8_t kWriteNoResponse = 0x04;
inline constexpr uint8_t kWrite = 0x08;
inline constexpr uint8_t kNotify = 0x10;
inline constexpr uint8_t kIndicate = 0x20;
}  // namespace prop

// What the controller asks of the host's GATT client
enum class GattOp : uint8_t {
    Read = 0,             // a characteristic's or a descriptor's value
    Write = 1,            // with a response
    WriteNoResponse = 2,  // a characteristic's: no result
    NotifyOn = 3,         // a characteristic's notifications or indications
    NotifyOff = 4,
};
struct GattRequest {
    uint64_t peripheral = 0;
    uint64_t request = 0;  // the controller's id: the result's
    GattOp op = GattOp::Read;
    uint32_t attribute = 0;  // the host's id
    std::vector<uint8_t> value;
};

// Why a connection ended or failed (the host's terms)
enum class LeReason : uint8_t {
    Local = 0,    // the host's side ended it (asked to)
    Remote = 1,   // the peripheral ended it
    Timeout = 2,  // the link was lost
    Failed = 3,   // it could not be made (or its database not read)
};

// The host's LE central as the controller drives it. Called without the
// controller's lock, one call at a time, in order; from the thread that
// made the controller act (a command, a push, a timer). Must not block.
class LeHost {
public:
    virtual ~LeHost() = default;
    // The guest's LE scan on or off (active: it takes scan responses)
    virtual void scan(bool on, bool active) = 0;
    // A connection to the peripheral wanted (on) or not any more (off: a
    // connection attempt cancelled, or the link ended)
    virtual void connect(uint64_t peripheral, bool on) = 0;
    // A GATT operation on a connected peripheral; its result comes back
    // with the request's id (not for WriteNoResponse)
    virtual void gatt(const GattRequest& request) = 0;
};

}  // namespace van::devices::bluetooth
