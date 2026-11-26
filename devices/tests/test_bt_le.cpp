// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth controller's LE central (bluetooth/le.h, att_server.h,
// hci_controller.h with Options::le_host): UUIDs; the advertising data
// rebuilt from advertisementData-like input (the ADV and SCAN_RSP split,
// cut lists and names, flags); the peripherals' random static addresses;
// the GATT table's layout from a host database (ours GAP and GATT, the
// includes, the CCCDs added, malformed lists refused); every ATT request
// against a fake host GATT (discovery, reads and long reads, writes,
// prepared writes, CCCDs, notifications and indications, the MTU, errors,
// one request at a time, a changed database, also in the middle of
// requests and long writes); and the controller with a fake host: the
// scan and its reports, filter duplicates, the accept list, LE Create
// Connection through the accept list, its cancel and a host's failure, the
// peers it keeps (at most 1024), the link's commands, ACL with Number Of Completed Packets and
// L2CAP fragments both ways, LE signalling and SMP refused, Disconnect
// both ways, a reset's and the transport's offs, a disconnect in the
// middle of an operation, and teardown with host threads pushing.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "van/devices/bluetooth/att_server.h"
#include "van/devices/bluetooth/hci_controller.h"
#include "van/devices/bluetooth/le.h"

using namespace van::devices;
using namespace van::devices::bluetooth;
using Bytes = std::vector<uint8_t>;

namespace {

class ManualClock final : public Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{0};
};

// No timers run (the LE central has none); the clock moves by hand
class ManualScheduler final : public Scheduler {
public:
    const Clock& clock() const override { return clock_; }
    uint64_t schedule_at(uint64_t, TimerCallback) override { return next_++; }
    bool cancel(uint64_t) override { return false; }
    ManualClock clock_;

private:
    std::atomic<uint64_t> next_{1};
};

class CountingEntropy final : public virtio::EntropySource {
public:
    bool fill(uint8_t* data, size_t len) override
    {
        for (size_t i = 0; i < len; i++) data[i] = next++;
        return true;
    }
    uint8_t next = 1;
};

Uuid u16(uint16_t v) { return Uuid::of16(v); }

Uuid u128(uint8_t last)
{
    uint8_t b[16] = {0x6e, 0x40, 0x00, 0x01, 0xb5, 0xa3, 0xf3, 0x93, 0xe0, 0xa9, 0xe5, 0x0e, 0x24, 0xdc, 0xca, last};
    return Uuid::of(b, 16);
}

// The host's GATT: the heart rate service including a 128-bit service
std::vector<GattAttribute> heart_rate_db()
{
    std::vector<GattAttribute> db;
    db.push_back({GattKind::PrimaryService, 100, u16(0x180d), 0, 0});
    db.push_back({GattKind::Include, 0, {}, 0, 200});
    db.push_back({GattKind::Characteristic, 1, u16(0x2a37), prop::kNotify, 0});
    db.push_back({GattKind::Descriptor, 2, u16(0x2902), 0, 0});
    db.push_back({GattKind::Characteristic, 3, u16(0x2a38), prop::kRead, 0});
    db.push_back({GattKind::Characteristic, 4, u16(0x2a39), prop::kWrite, 0});
    db.push_back({GattKind::PrimaryService, 200, u128(0x9e), 0, 0});
    db.push_back({GattKind::Characteristic, 5, u128(0x01),
                  prop::kRead | prop::kWrite | prop::kWriteNoResponse | prop::kIndicate, 0});
    db.push_back({GattKind::Descriptor, 6, u16(0x2901), 0, 0});
    return db;
}

Bytes le16(uint16_t v) { return {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}; }

Bytes cat(std::initializer_list<Bytes> parts)
{
    Bytes out;
    for (const Bytes& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

// ---- the ATT server against a fake host ----

struct Att {
    uint64_t ids = 0;
    AttServer server{7, &ids, 185};
    AttServer::Out out;
    Att()
    {
        REQUIRE(server.set_database(heart_rate_db(), &out));
        server.set_name("Pulse");
        out = {};
    }
    // The guest's PDU; the server's PDUs
    std::vector<Bytes> send(const Bytes& pdu)
    {
        out = {};
        server.guest_pdu(pdu.data(), pdu.size(), &out);
        return out.pdus;
    }
    std::vector<Bytes> answer(uint8_t error, const Bytes& value = {})
    {
        REQUIRE(!out.host.empty());
        const uint64_t id = out.host.back().request;
        out = {};
        server.host_result(id, error, value, &out);
        return out.pdus;
    }
};

Bytes err(uint8_t op, uint16_t handle, uint8_t code) { return cat({{att::kErrorRsp, op}, le16(handle), {code}}); }

// ---- the controller with a fake host ----

struct FakeHost final : LeHost {
    struct Call {
        std::string what;  // scan, connect, gatt
        bool on = false;
        bool active = false;
        uint64_t peripheral = 0;
        GattRequest gatt;
    };
    std::mutex mu;
    std::vector<Call> calls;
    void scan(bool on, bool active) override
    {
        std::lock_guard lock(mu);
        calls.push_back({"scan", on, active, 0, {}});
    }
    void connect(uint64_t peripheral, bool on) override
    {
        std::lock_guard lock(mu);
        calls.push_back({"connect", on, false, peripheral, {}});
    }
    void gatt(const GattRequest& r) override
    {
        std::lock_guard lock(mu);
        calls.push_back({"gatt", false, false, r.peripheral, r});
    }
    std::vector<Call> take()
    {
        std::lock_guard lock(mu);
        std::vector<Call> c;
        c.swap(calls);
        return c;
    }
};

struct Packet {
    uint8_t type;   // h4::kEvent or h4::kAcl
    uint8_t code;   // an event's
    Bytes params;   // an event's parameters, an ACL packet's data
    uint16_t hf;    // an ACL packet's handle and flags
};

// The guest's side of the H4 stream: events and ACL, L2CAP reassembled
struct Guest {
    Bytes wire;
    size_t taken = 0;
    std::map<uint16_t, Bytes> rx;
    std::vector<Packet> packets()
    {
        std::vector<Packet> out;
        for (;;) {
            const size_t left = wire.size() - taken;
            const uint8_t* p = wire.data() + taken;
            if (left >= 3 && p[0] == h4::kEvent && left >= 3u + p[2]) {
                out.push_back({h4::kEvent, p[1], Bytes(p + 3, p + 3 + p[2]), 0});
                taken += 3u + p[2];
            } else if (left >= 5 && p[0] == h4::kAcl && left >= 5u + (p[3] | p[4] << 8)) {
                const size_t n = static_cast<size_t>(p[3] | p[4] << 8);
                out.push_back({h4::kAcl, 0, Bytes(p + 5, p + 5 + n), static_cast<uint16_t>(p[1] | p[2] << 8)});
                taken += 5 + n;
            } else {
                break;
            }
        }
        return out;
    }
};

// One L2CAP frame (cid, payload) of a handle from ACL packets; false while incomplete
bool l2cap(Guest& g, const Packet& a, uint16_t* cid, Bytes* payload)
{
    const uint16_t h = a.hf & 0x0fff;
    const unsigned pb = a.hf >> 12 & 3;
    if (pb == 2) g.rx[h] = a.params;
    else g.rx[h].insert(g.rx[h].end(), a.params.begin(), a.params.end());
    Bytes& b = g.rx[h];
    if (b.size() < 4 || b.size() < 4u + (b[0] | b[1] << 8)) return false;
    *cid = static_cast<uint16_t>(b[2] | b[3] << 8);
    *payload = Bytes(b.begin() + 4, b.begin() + 4 + (b[0] | b[1] << 8));
    b.clear();
    return true;
}

Bytes command(uint16_t op, const Bytes& params = {})
{
    Bytes b = {h4::kCommand, static_cast<uint8_t>(op), static_cast<uint8_t>(op >> 8),
               static_cast<uint8_t>(params.size())};
    b.insert(b.end(), params.begin(), params.end());
    return b;
}

// An ACL packet of the guest's (first: PB 0b00, else continuing)
Bytes acl(uint16_t handle, const Bytes& data, bool first = true)
{
    const uint16_t hf = static_cast<uint16_t>(handle | (first ? 0x0000 : 0x1000));
    return cat({{h4::kAcl}, le16(hf), le16(static_cast<uint16_t>(data.size())), data});
}

Bytes frame(uint16_t cid, const Bytes& payload)
{
    return cat({le16(static_cast<uint16_t>(payload.size())), le16(cid), payload});
}

constexpr uint16_t kReset = 0x0c03, kDisconnect = 0x0406, kReadRemoteVersion = 0x041d, kReadRssi = 0x1405,
                   kLeSetScanParameters = 0x200b, kLeSetScanEnable = 0x200c, kLeCreateConnection = 0x200d,
                   kLeCreateConnectionCancel = 0x200e, kLeClearAcceptList = 0x2010, kLeAddToAcceptList = 0x2011,
                   kLeRemoveFromAcceptList = 0x2012, kLeConnectionUpdate = 0x2013, kLeReadRemoteFeatures = 0x2016,
                   kLeStartEncryption = 0x2019, kLeSetDataLength = 0x2022;

struct Rig {
    ManualScheduler sched;
    CountingEntropy entropy;
    FakeHost fake;
    Guest guest;
    std::unique_ptr<HciController> hci;
    explicit Rig(bool with_host = true)
    {
        HciController::Options o;
        o.entropy = &entropy;
        o.address_salt = 0x1234;
        if (with_host) o.le_host = &fake;
        hci = std::make_unique<HciController>(&sched, o);
        hci->set_output([this](const uint8_t* d, size_t n) {
            guest.wire.insert(guest.wire.end(), d, d + n);
            return n;
        });
        hci->transport_open(true);
    }
    std::vector<Packet> send(const Bytes& b)
    {
        hci->receive(b.data(), b.size());
        return guest.packets();
    }
    std::vector<Packet> cmd(uint16_t op, const Bytes& params = {}) { return send(command(op, params)); }
    // A peripheral advertising (connectable, a name, the heart rate service)
    Advertisement advertisement(uint64_t id, const std::string& name = "Pulse")
    {
        Advertisement a;
        a.peripheral = id;
        a.rssi = -60;
        a.connectable = true;
        a.name = name;
        a.services = {u16(0x180d)};
        return a;
    }
    // Scan on (active), id reported, its address
    Address discover(uint64_t id)
    {
        cmd(kLeSetScanParameters, {1, 0x60, 0, 0x30, 0, 1, 0});
        cmd(kLeSetScanEnable, {1, 0});
        hci->le_advertisement(advertisement(id));
        guest.packets();
        fake.take();
        return *hci->le_address(id);
    }
    // id connected through the accept list: its handle
    uint16_t connect(uint64_t id, uint16_t mtu = 247)
    {
        const Address a = discover(id);
        cmd(kLeAddToAcceptList, cat({{1}, Bytes(a.begin(), a.end())}));
        cmd(kLeCreateConnection, cat({le16(0x60), le16(0x30), {1, 0}, Bytes(6, 0), {1}, le16(0x18), le16(0x28),
                                      le16(0), le16(0x1f4), le16(0), le16(0)}));
        fake.take();
        hci->le_connected(id, heart_rate_db(), mtu);
        for (const Packet& p : guest.packets()) {
            if (p.type == h4::kEvent && p.code == hci::kEvLeMeta && p.params[0] == hci::kLeConnectionComplete) {
                return static_cast<uint16_t>(p.params[2] | p.params[3] << 8);
            }
        }
        return 0;
    }
    // An ATT PDU over the link; the ATT PDUs back (other packets dropped)
    std::vector<Bytes> att(uint16_t handle, const Bytes& pdu)
    {
        return att_out(send(acl(handle, frame(4, pdu))));
    }
    std::vector<Bytes> att_out(const std::vector<Packet>& packets)
    {
        std::vector<Bytes> out;
        for (const Packet& p : packets) {
            uint16_t cid;
            Bytes payload;
            if (p.type == h4::kAcl && l2cap(guest, p, &cid, &payload) && cid == 4) out.push_back(payload);
        }
        return out;
    }
};

bool complete(const Packet& p, uint16_t op, Bytes* ret = nullptr)
{
    if (p.type != h4::kEvent || p.code != hci::kEvCommandComplete || p.params.size() < 4) return false;
    if ((p.params[1] | p.params[2] << 8) != op) return false;
    if (ret) *ret = Bytes(p.params.begin() + 3, p.params.end());
    return true;
}

bool status(const Packet& p, uint16_t op, uint8_t want)
{
    return p.type == h4::kEvent && p.code == hci::kEvCommandStatus && p.params.size() == 4 &&
           p.params[0] == want && (p.params[2] | p.params[3] << 8) == op;
}

const Packet* meta(const std::vector<Packet>& ps, uint8_t sub)
{
    for (const Packet& p : ps) {
        if (p.type == h4::kEvent && p.code == hci::kEvLeMeta && !p.params.empty() && p.params[0] == sub) return &p;
    }
    return nullptr;
}

const Packet* event(const std::vector<Packet>& ps, uint8_t code)
{
    for (const Packet& p : ps) {
        if (p.type == h4::kEvent && p.code == code) return &p;
    }
    return nullptr;
}

}  // namespace

TEST(uuid_forms)
{
    const Uuid hr = u16(0x180d);
    CHECK(hr.size == 2 && hr.be[0] == 0x18 && hr.be[1] == 0x0d);
    CHECK(hr.le() == Bytes({0x0d, 0x18}));
    CHECK(hr.att() == Bytes({0x0d, 0x18}));
    // the 128-bit form of a 16-bit UUID is still 16-bit for ATT
    const uint8_t base[16] = {0, 0, 0x18, 0x0d, 0, 0, 0x10, 0, 0x80, 0, 0, 0x80, 0x5f, 0x9b, 0x34, 0xfb};
    const Uuid long_hr = Uuid::of(base, 16);
    CHECK(long_hr.short16() && *long_hr.short16() == 0x180d);
    CHECK(long_hr.att() == Bytes({0x0d, 0x18}));
    CHECK(long_hr == hr);
    // a 32-bit UUID: 128 bits in ATT, 4 bytes in AD structures
    const uint8_t b32[4] = {0x12, 0x34, 0x56, 0x78};
    const Uuid u32 = Uuid::of(b32, 4);
    CHECK(!u32.short16());
    CHECK(u32.le() == Bytes({0x78, 0x56, 0x34, 0x12}));
    const Bytes a32 = u32.att();
    REQUIRE(a32.size() == 16);
    CHECK(a32[15] == 0x12 && a32[12] == 0x78 && a32[0] == 0xfb);
    // a custom 128-bit UUID, reversed
    const Uuid c = u128(0x9e);
    CHECK(c.att().front() == 0x9e && c.att().back() == 0x6e);
    CHECK(!Uuid::of(b32, 3).valid());
}

TEST(advertising_data_layout)
{
    Advertisement a;
    a.peripheral = 1;
    a.connectable = true;
    a.name = "Pulse";
    a.services = {u16(0x180d), u16(0x180f)};
    a.manufacturer = Bytes{0x4c, 0x00, 0x02};
    a.tx_power = -8;
    AdvertisingData d = build_advertising_data(a, true);
    CHECK(d.adv == Bytes({2, ad::kFlags, ad::kDiscoverable, 5, ad::kComplete16, 0x0d, 0x18, 0x0f, 0x18, 4,
                          ad::kManufacturer, 0x4c, 0x00, 0x02, 2, ad::kTxPower, 0xf8, 6, ad::kCompleteName, 'P',
                          'u', 'l', 's', 'e'}));
    CHECK(d.scan_response.empty());
    CHECK_EQ(d.dropped, 0u);
    // not connectable: not discoverable
    a.connectable = false;
    d = build_advertising_data(a, true);
    CHECK(d.adv[2] == ad::kNotDiscoverable);
    // service data of each size, solicited UUIDs
    Advertisement b;
    b.service_data = {{u16(0xfeaa), {1, 2}}, {u128(3), {9}}};
    b.solicited = {u16(0x1812)};
    d = build_advertising_data(b, true);
    CHECK(d.adv.size() == 3 + 6 + 19 && d.adv[4] == ad::kServiceData16 && d.adv[10] == ad::kServiceData128 &&
          d.adv[27] == 9);
    CHECK(d.scan_response == Bytes({3, ad::kSolicited16, 0x12, 0x18}));
}

TEST(advertising_data_overflow)
{
    // a 128-bit service fills the ADV: the name goes to the scan response
    Advertisement a;
    a.connectable = true;
    a.name = "A rather long peripheral name";
    a.services = {u128(1)};
    AdvertisingData d = build_advertising_data(a, true);
    CHECK_EQ(d.adv.size(), 3u + 18u);
    CHECK(d.adv[4] == ad::kComplete128);
    CHECK(d.scan_response.size() == 2 + a.name.size() && d.scan_response[1] == ad::kCompleteName);
    CHECK_EQ(d.dropped, 0u);
    // passive: one PDU, the name shortened into the room left (8 bytes)
    d = build_advertising_data(a, false);
    CHECK(d.scan_response.empty());
    CHECK_EQ(d.adv.size(), 31u);
    CHECK(d.adv[21] == 9 && d.adv[22] == ad::kShortName);
    CHECK(std::string(d.adv.begin() + 23, d.adv.end()) == "A rather");
    CHECK_EQ(d.dropped, 1u);
    // two 128-bit services: an incomplete list in the ADV, then in the
    // scan response the second is not there (its list was cut)
    a.services = {u128(1), u128(2)};
    a.name = "";
    d = build_advertising_data(a, true);
    CHECK(d.adv.size() == 21 && d.adv[4] == ad::kIncomplete128);
    CHECK_EQ(d.dropped, 1u);
    // a name cut at a UTF-8 boundary (3-byte characters)
    Advertisement u;
    u.services = {u128(1)};
    u.name = "\xe5\xbf\x83\xe7\x8e\x87\xe5\xb8\xa6";  // three CJK characters, 9 bytes
    d = build_advertising_data(u, false);
    // 31 - 21 = 10 left: 2 header bytes and 8 bytes: two characters (6)
    CHECK(d.adv.size() == 29 && d.adv[22] == ad::kShortName && d.adv[21] == 7);
    // manufacturer data that fits nowhere: dropped
    Advertisement m;
    m.manufacturer = Bytes(40, 0xab);
    d = build_advertising_data(m, true);
    CHECK(d.adv.size() == 3 && d.scan_response.empty() && d.dropped == 1);
}

TEST(address_map)
{
    AddressMap m(0x1234);
    std::map<Address, uint64_t> seen;
    for (uint64_t id = 1; id <= 2000; id++) {
        const Address a = m.address(id);
        CHECK((a[5] & 0xc0) == 0xc0);  // random static
        CHECK(seen.emplace(a, id).second);
        CHECK(m.address(id) == a);  // kept
        CHECK_EQ(m.peripheral(a), id);
    }
    CHECK_EQ(m.size(), 2000u);
    CHECK_EQ(m.peripheral(Address{1, 2, 3, 4, 5, 6}), 0u);
    AddressMap other(0x9999);
    CHECK(other.address(1) != m.address(1));  // another salt, another address
    AddressMap same(0x1234);
    CHECK(same.address(7) == m.address(7));
    // forgotten: unknown both ways, the same again when made again
    const Address seven = m.address(7);
    m.forget(7);
    CHECK(!m.known(7) && m.peripheral(seven) == 0 && m.size() == 1999u);
    CHECK(m.address(7) == seven && m.peripheral(seven) == 7u);
    m.forget(99999);
    CHECK_EQ(m.size(), 2000u);
}

TEST(gatt_table_layout)
{
    GattTable t;
    REQUIRE(t.build(heart_rate_db()));
    const auto& e = t.entries();
    REQUIRE(e.size() == 23);
    // GAP 1..5, GATT 6..9
    CHECK(e[0].group_end == 5 && e[0].value == Bytes({0x00, 0x18}));
    CHECK(e[1].value == cat({{prop::kRead}, le16(3), le16(0x2a00)}));
    CHECK(e[2].source == GattEntry::Source::DeviceName);
    CHECK(e[5].group_end == 9 && e[5].value == Bytes({0x01, 0x18}));
    CHECK(e[6].value == cat({{prop::kIndicate}, le16(8), le16(0x2a05)}));
    CHECK(e[7].source == GattEntry::Source::ServiceChanged);
    CHECK(e[8].source == GattEntry::Source::Cccd && e[8].characteristic == 8);
    CHECK_EQ(t.service_changed_handle(), 8u);
    // the heart rate service 10..18, including 19..23 (128-bit: no UUID)
    CHECK(e[9].group_end == 18 && e[9].value == Bytes({0x0d, 0x18}));
    CHECK(e[10].type == u16(gatt::kInclude) && e[10].value == cat({le16(19), le16(23)}));
    CHECK(e[11].value == cat({{prop::kNotify}, le16(13), le16(0x2a37)}));
    CHECK(e[12].source == GattEntry::Source::HostValue && e[12].host_id == 1);
    CHECK(e[13].source == GattEntry::Source::Cccd && e[13].characteristic == 13);  // the host's CCCD
    CHECK(e[14].value == cat({{prop::kRead}, le16(16), le16(0x2a38)}));
    CHECK(e[16].value == cat({{prop::kWrite}, le16(18), le16(0x2a39)}));
    CHECK(e[18].group_end == 23 && e[18].value.size() == 16);
    CHECK(e[19].value.size() == 19 && e[19].value[1] == 21);
    CHECK(e[21].source == GattEntry::Source::HostDescriptor && e[21].host_id == 6);
    CHECK(e[22].source == GattEntry::Source::Cccd && e[22].characteristic == 21);  // added
    CHECK_EQ(t.value_handle(1), 13u);
    CHECK_EQ(t.value_handle(5), 21u);
    CHECK_EQ(t.cccd_handle(13), 14u);
    CHECK_EQ(t.cccd_handle(21), 23u);
    CHECK_EQ(t.cccd_handle(16), 0u);
    // the host's own GAP service is left out, ours stand
    std::vector<GattAttribute> withgap = {{GattKind::PrimaryService, 9, u16(0x1800), 0, 0},
                                          {GattKind::Characteristic, 90, u16(0x2a00), prop::kRead, 0}};
    auto db = heart_rate_db();
    withgap.insert(withgap.end(), db.begin(), db.end());
    REQUIRE(t.build(withgap));
    CHECK_EQ(t.entries().size(), 23u);
    // malformed lists
    CHECK(!t.build({{GattKind::Characteristic, 1, u16(0x2a37), 0, 0}}));
    CHECK(!t.build({{GattKind::PrimaryService, 1, u16(0x180d), 0, 0}, {GattKind::Descriptor, 2, u16(0x2901), 0, 0}}));
    CHECK(!t.build({{GattKind::PrimaryService, 1, u16(0x180d), 0, 0}, {GattKind::Include, 0, {}, 0, 77}}));
    CHECK(!t.build({{GattKind::PrimaryService, 1, u16(0x180d), 0, 0}, {GattKind::Characteristic, 3, u16(1), 2, 0},
                    {GattKind::Characteristic, 3, u16(2), 2, 0}}));
    CHECK(!t.build({{GattKind::PrimaryService, 1, u16(0x180d), 0, 0}, {GattKind::Characteristic, 0, u16(1), 2, 0}}));
    CHECK(t.entries().size() == 23);  // the last good table stays
    // a secondary service; past 0xffff: refused
    REQUIRE(t.build({{GattKind::SecondaryService, 1, u16(0x1234), 0, 0}}));
    CHECK(t.entries()[9].type == u16(gatt::kSecondaryService));
    std::vector<GattAttribute> big = {{GattKind::PrimaryService, 1, u16(0x1234), 0, 0}};
    for (uint32_t i = 0; i < 33000; i++) big.push_back({GattKind::Characteristic, 10 + i, u16(0x2a00), 2, 0});
    CHECK(!t.build(big));
}

TEST(att_discovery)
{
    Att a;
    // MTU: the server's 185, the client's 517: 185
    auto r = a.send(cat({{att::kMtuReq}, le16(517)}));
    REQUIRE(r.size() == 1);
    CHECK(r[0] == cat({{att::kMtuRsp}, le16(185)}));
    CHECK_EQ(a.server.mtu(), 185u);
    a.send(cat({{att::kMtuReq}, le16(30)}));  // once only
    CHECK_EQ(a.server.mtu(), 185u);
    // primary services: 16-bit ones in one response, the 128-bit one next
    r = a.send(cat({{att::kReadByGroupReq}, le16(1), le16(0xffff), le16(0x2800)}));
    REQUIRE(r.size() == 1);
    CHECK(r[0] == cat({{att::kReadByGroupRsp, 6}, le16(1), le16(5), le16(0x1800), le16(6), le16(9), le16(0x1801),
                       le16(10), le16(18), le16(0x180d)}));
    r = a.send(cat({{att::kReadByGroupReq}, le16(19), le16(0xffff), le16(0x2800)}));
    REQUIRE(r.size() == 1 && r[0].size() == 2 + 20);
    CHECK(r[0][1] == 20 && r[0][2] == 19 && r[0][4] == 23);
    r = a.send(cat({{att::kReadByGroupReq}, le16(24), le16(0xffff), le16(0x2800)}));
    CHECK(r[0] == err(att::kReadByGroupReq, 24, att::kAttributeNotFound));
    r = a.send(cat({{att::kReadByGroupReq}, le16(1), le16(0xffff), le16(0x2803)}));
    CHECK(r[0] == err(att::kReadByGroupReq, 1, att::kUnsupportedGroupType));
    r = a.send(cat({{att::kReadByGroupReq}, le16(0), le16(0xffff), le16(0x2800)}));
    CHECK(r[0] == err(att::kReadByGroupReq, 0, att::kInvalidHandle));
    r = a.send(cat({{att::kReadByGroupReq}, le16(9), le16(8), le16(0x2800)}));
    CHECK(r[0] == err(att::kReadByGroupReq, 9, att::kInvalidHandle));
    // a service by UUID
    r = a.send(cat({{att::kFindByTypeReq}, le16(1), le16(0xffff), le16(0x2800), le16(0x180d)}));
    CHECK(r[0] == cat({{att::kFindByTypeRsp}, le16(10), le16(18)}));
    r = a.send(cat({{att::kFindByTypeReq}, le16(1), le16(0xffff), le16(0x2800), le16(0x1811)}));
    CHECK(r[0] == err(att::kFindByTypeReq, 1, att::kAttributeNotFound));
    // includes and characteristics of the heart rate service
    r = a.send(cat({{att::kReadByTypeReq}, le16(10), le16(18), le16(0x2802)}));
    CHECK(r[0] == cat({{att::kReadByTypeRsp, 6}, le16(11), le16(19), le16(23)}));
    r = a.send(cat({{att::kReadByTypeReq}, le16(10), le16(18), le16(0x2803)}));
    CHECK(r[0] == cat({{att::kReadByTypeRsp, 7}, le16(12), {prop::kNotify}, le16(13), le16(0x2a37), le16(15),
                       {prop::kRead}, le16(16), le16(0x2a38), le16(17), {prop::kWrite}, le16(18), le16(0x2a39)}));
    r = a.send(cat({{att::kReadByTypeReq}, le16(19), le16(23), le16(0x2803)}));
    CHECK(r[0].size() == 2 + 21 && r[0][1] == 21 && r[0][4] == 0x2e && r[0][5] == 21);
    // descriptors: 16-bit types together, a 128-bit one in its own response
    r = a.send(cat({{att::kFindInfoReq}, le16(13), le16(14)}));
    CHECK(r[0] == cat({{att::kFindInfoRsp, 1}, le16(13), le16(0x2a37), le16(14), le16(0x2902)}));
    r = a.send(cat({{att::kFindInfoReq}, le16(21), le16(23)}));
    CHECK(r[0].size() == 2 + 18 && r[0][1] == 2);
    r = a.send(cat({{att::kFindInfoReq}, le16(22), le16(23)}));
    CHECK(r[0] == cat({{att::kFindInfoRsp, 1}, le16(22), le16(0x2901), le16(23), le16(0x2902)}));
    r = a.send(cat({{att::kFindInfoReq}, le16(24), le16(30)}));
    CHECK(r[0] == err(att::kFindInfoReq, 24, att::kAttributeNotFound));
    // the GAP name by type, locally
    r = a.send(cat({{att::kReadByTypeReq}, le16(1), le16(0xffff), le16(0x2a00)}));
    CHECK(r[0] == cat({{att::kReadByTypeRsp, 7}, le16(3), {'P', 'u', 'l', 's', 'e'}}));
    CHECK(a.out.host.empty());
    // the GATT server's other features: not found; malformed: invalid PDU
    r = a.send(cat({{att::kReadByTypeReq}, le16(1), le16(0xffff), le16(0x2b3a)}));
    CHECK(r[0] == err(att::kReadByTypeReq, 1, att::kAttributeNotFound));
    r = a.send({att::kFindInfoReq, 1});
    CHECK(r[0] == err(att::kFindInfoReq, 0, att::kInvalidPdu));
    r = a.send({att::kReadMultipleReq, 3, 0, 16, 0});
    CHECK(r[0] == err(att::kReadMultipleReq, 0, att::kRequestNotSupported));
    r = a.send({0x30, 1, 2});  // no such request
    CHECK(r[0] == err(0x30, 0, att::kRequestNotSupported));
    CHECK(a.send({0x7f, 1}).empty());       // an unknown command: dropped
    CHECK(a.send({att::kReadRsp, 1}).empty());  // a server's PDU: ignored
}

TEST(att_reads)
{
    Att a;
    a.send(cat({{att::kMtuReq}, le16(23)}));
    // a host value: one host read; the response cut at MTU - 1
    auto r = a.send(cat({{att::kReadReq}, le16(16)}));
    CHECK(r.empty());
    REQUIRE(a.out.host.size() == 1);
    CHECK(a.out.host[0].op == GattOp::Read && a.out.host[0].attribute == 3 && a.out.host[0].peripheral == 7);
    Bytes value(40);
    for (size_t i = 0; i < value.size(); i++) value[i] = static_cast<uint8_t>(i);
    r = a.answer(0, value);
    REQUIRE(r.size() == 1);
    CHECK(r[0] == cat({{att::kReadRsp}, Bytes(value.begin(), value.begin() + 22)}));
    // its blobs from the value kept: no host read
    r = a.send(cat({{att::kReadBlobReq}, le16(16), le16(22)}));
    CHECK(a.out.host.empty());
    CHECK(r[0] == cat({{att::kReadBlobRsp}, Bytes(value.begin() + 22, value.end())}));
    r = a.send(cat({{att::kReadBlobReq}, le16(16), le16(40)}));
    CHECK(r[0] == Bytes({att::kReadBlobRsp}));
    r = a.send(cat({{att::kReadBlobReq}, le16(16), le16(41)}));
    CHECK(r[0] == err(att::kReadBlobReq, 16, att::kInvalidOffset));
    // a blob of another handle reads the host
    a.send(cat({{att::kReadBlobReq}, le16(22), le16(2)}));
    REQUIRE(a.out.host.size() == 1);
    CHECK(a.out.host[0].attribute == 6);
    r = a.answer(0, {'a', 'b', 'c'});
    CHECK(r[0] == Bytes({att::kReadBlobRsp, 'c'}));
    // a host error is the response's code
    a.send(cat({{att::kReadReq}, le16(21)}));
    r = a.answer(0x05);  // insufficient authentication
    CHECK(r[0] == err(att::kReadReq, 21, 0x05));
    // refused here: not readable, Service Changed, no such handle
    r = a.send(cat({{att::kReadReq}, le16(13)}));
    CHECK(r[0] == err(att::kReadReq, 13, att::kReadNotPermitted) && a.out.host.empty());
    r = a.send(cat({{att::kReadReq}, le16(8)}));
    CHECK(r[0] == err(att::kReadReq, 8, att::kReadNotPermitted));
    r = a.send(cat({{att::kReadReq}, le16(99)}));
    CHECK(r[0] == err(att::kReadReq, 99, att::kInvalidHandle));
    // local values: a declaration, the name, a CCCD, Appearance
    r = a.send(cat({{att::kReadReq}, le16(12)}));
    CHECK(r[0] == cat({{att::kReadRsp, prop::kNotify}, le16(13), le16(0x2a37)}));
    r = a.send(cat({{att::kReadReq}, le16(3)}));
    CHECK(r[0] == Bytes({att::kReadRsp, 'P', 'u', 'l', 's', 'e'}));
    r = a.send(cat({{att::kReadReq}, le16(14)}));
    CHECK(r[0] == Bytes({att::kReadRsp, 0, 0}));
    r = a.send(cat({{att::kReadReq}, le16(5)}));
    CHECK(r[0] == Bytes({att::kReadRsp, 0, 0}));
    // Read By Type of a host value: one host read, the first only
    a.send(cat({{att::kReadByTypeReq}, le16(1), le16(0xffff), le16(0x2a38)}));
    REQUIRE(a.out.host.size() == 1 && a.out.host[0].attribute == 3);
    r = a.answer(0, {0x01});
    CHECK(r[0] == cat({{att::kReadByTypeRsp, 3}, le16(16), {0x01}}));
    r = a.send(cat({{att::kReadByTypeReq}, le16(1), le16(0xffff), le16(0x2a37)}));
    CHECK(r[0] == err(att::kReadByTypeReq, 13, att::kReadNotPermitted));
    // a host value over 512 bytes is cut to 512
    a.send(cat({{att::kReadReq}, le16(21)}));
    a.answer(0, Bytes(600, 7));
    r = a.send(cat({{att::kReadBlobReq}, le16(21), le16(510)}));
    CHECK(r[0] == Bytes({att::kReadBlobRsp, 7, 7}));
}

TEST(att_writes)
{
    Att a;
    // a write request: the host's write, then the response
    auto r = a.send(cat({{att::kWriteReq}, le16(18), {0x01}}));
    CHECK(r.empty());
    REQUIRE(a.out.host.size() == 1);
    CHECK(a.out.host[0].op == GattOp::Write && a.out.host[0].attribute == 4 && a.out.host[0].value == Bytes({1}));
    r = a.answer(0);
    CHECK(r[0] == Bytes({att::kWriteRsp}));
    a.send(cat({{att::kWriteReq}, le16(18), {0x02}}));
    r = a.answer(0x80);  // an application error
    CHECK(r[0] == err(att::kWriteReq, 18, 0x80));
    // a write command: no response, the host writes without one
    r = a.send(cat({{att::kWriteCmd}, le16(21), {9, 9}}));
    CHECK(r.empty());
    REQUIRE(a.out.host.size() == 1);
    CHECK(a.out.host[0].op == GattOp::WriteNoResponse && a.out.host[0].value == Bytes({9, 9}));
    // ... to what takes none: dropped
    CHECK(a.send(cat({{att::kWriteCmd}, le16(16), {1}})).empty() && a.out.host.empty());
    // refused: not writable, a declaration, the name, no such handle, too long
    r = a.send(cat({{att::kWriteReq}, le16(16), {1}}));
    CHECK(r[0] == err(att::kWriteReq, 16, att::kWriteNotPermitted));
    r = a.send(cat({{att::kWriteReq}, le16(12), {1}}));
    CHECK(r[0] == err(att::kWriteReq, 12, att::kWriteNotPermitted));
    r = a.send(cat({{att::kWriteReq}, le16(3), {1}}));
    CHECK(r[0] == err(att::kWriteReq, 3, att::kWriteNotPermitted));
    r = a.send(cat({{att::kWriteReq}, le16(0x50), {1}}));
    CHECK(r[0] == err(att::kWriteReq, 0x50, att::kInvalidHandle));
    r = a.send(cat({{att::kWriteReq}, le16(18), Bytes(513, 1)}));
    CHECK(r[0] == err(att::kWriteReq, 18, att::kInvalidValueLength));
    // a descriptor's write: the host's
    a.send(cat({{att::kWriteReq}, le16(22), {'x'}}));
    REQUIRE(a.out.host.size() == 1 && a.out.host[0].attribute == 6);
    CHECK(a.answer(0)[0] == Bytes({att::kWriteRsp}));
    // a prepared write: echoed, then one host write of the whole value
    Bytes first(18, 1), second(10, 2);
    r = a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(0), first}));
    CHECK(r[0] == cat({{att::kPrepareWriteRsp}, le16(21), le16(0), first}));
    r = a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(18), second}));
    CHECK(r[0] == cat({{att::kPrepareWriteRsp}, le16(21), le16(18), second}));
    r = a.send(cat({{att::kPrepareWriteReq}, le16(18), le16(0), {7}}));
    CHECK(r.size() == 1 && a.out.host.empty());
    r = a.send({att::kExecuteWriteReq, 1});
    CHECK(r.empty());
    REQUIRE(a.out.host.size() == 1);
    CHECK(a.out.host[0].attribute == 5 && a.out.host[0].value == cat({first, second}));
    r = a.answer(0);
    CHECK(r.empty());
    REQUIRE(a.out.host.size() == 1);
    CHECK(a.out.host[0].attribute == 4 && a.out.host[0].value == Bytes({7}));
    r = a.answer(0);
    CHECK(r[0] == Bytes({att::kExecuteWriteRsp}));
    // a gap in the offsets: Invalid Offset; a cancel; not writable
    a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(4), {1}}));
    r = a.send({att::kExecuteWriteReq, 1});
    CHECK(r[0] == err(att::kExecuteWriteReq, 21, att::kInvalidOffset) && a.out.host.empty());
    a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(0), {1}}));
    r = a.send({att::kExecuteWriteReq, 0});
    CHECK(r[0] == Bytes({att::kExecuteWriteRsp}) && a.out.host.empty());
    r = a.send(cat({{att::kPrepareWriteReq}, le16(16), le16(0), {1}}));
    CHECK(r[0] == err(att::kPrepareWriteReq, 16, att::kWriteNotPermitted));
    // a host error on an execute: its handle's
    a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(0), {1}}));
    a.send({att::kExecuteWriteReq, 1});
    r = a.answer(0x0d);
    CHECK(r[0] == err(att::kExecuteWriteReq, 21, 0x0d));
    // the queue's limit
    for (size_t i = 0; i < AttServer::kMaxPrepared; i++) a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(0), {1}}));
    r = a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(0), {1}}));
    CHECK(r[0] == err(att::kPrepareWriteReq, 21, att::kPrepareQueueFull));
    a.send({att::kExecuteWriteReq, 0});
}

TEST(att_notifications)
{
    Att a;
    // not configured: dropped
    a.out = {};
    a.server.host_notification(1, {1, 2}, &a.out);
    CHECK(a.out.pdus.empty() && a.server.stats().dropped == 1);
    // the CCCD on: the host's notifications on, answered when it confirms
    auto r = a.send(cat({{att::kWriteReq}, le16(14), le16(1)}));
    CHECK(r.empty());
    REQUIRE(a.out.host.size() == 1);
    CHECK(a.out.host[0].op == GattOp::NotifyOn && a.out.host[0].attribute == 1);
    CHECK_EQ(a.server.cccd(14), 0u);
    r = a.answer(0);
    CHECK(r[0] == Bytes({att::kWriteRsp}));
    CHECK_EQ(a.server.cccd(14), 1u);
    r = a.send(cat({{att::kReadReq}, le16(14)}));
    CHECK(r[0] == Bytes({att::kReadRsp, 1, 0}));
    // a notification, cut at MTU - 3
    a.out = {};
    a.server.host_notification(1, Bytes(30, 5), &a.out);
    REQUIRE(a.out.pdus.size() == 1);
    CHECK(a.out.pdus[0] == cat({{att::kNotification}, le16(13), Bytes(20, 5)}));
    // indications only where the characteristic indicates
    r = a.send(cat({{att::kWriteReq}, le16(14), le16(2)}));
    CHECK(r[0] == err(att::kWriteReq, 14, att::kCccdImproper));
    r = a.send(cat({{att::kWriteReq}, le16(14), {1}}));
    CHECK(r[0] == err(att::kWriteReq, 14, att::kInvalidValueLength));
    // the 128-bit characteristic indicates: one at a time, until confirmed
    a.send(cat({{att::kWriteReq}, le16(23), le16(2)}));
    REQUIRE(a.out.host.size() == 1 && a.out.host[0].op == GattOp::NotifyOn && a.out.host[0].attribute == 5);
    a.answer(0);
    a.out = {};
    a.server.host_notification(5, {1}, &a.out);
    a.server.host_notification(5, {2}, &a.out);
    REQUIRE(a.out.pdus.size() == 1);
    CHECK(a.out.pdus[0] == cat({{att::kIndication}, le16(21), {1}}));
    r = a.send({att::kConfirmation});
    REQUIRE(r.size() == 1);
    CHECK(r[0] == cat({{att::kIndication}, le16(21), {2}}));
    CHECK(a.send({att::kConfirmation}).empty());
    CHECK(a.send({att::kConfirmation}).empty());  // none outstanding
    // indications wait at most kMaxIndications
    a.out = {};
    for (size_t i = 0; i < AttServer::kMaxIndications + 5; i++) {
        a.server.host_notification(5, {static_cast<uint8_t>(i)}, &a.out);
    }
    CHECK(a.out.pdus.size() == 1 && a.server.stats().dropped >= 5);
    // the CCCD off: the host's notifications off; a host error keeps it on
    a.send(cat({{att::kWriteReq}, le16(14), le16(0)}));
    REQUIRE(a.out.host.size() == 1 && a.out.host[0].op == GattOp::NotifyOff);
    r = a.answer(0x0e);
    CHECK(r[0] == err(att::kWriteReq, 14, 0x0e));
    CHECK_EQ(a.server.cccd(14), 1u);
    a.send(cat({{att::kWriteReq}, le16(14), le16(0)}));
    a.answer(0);
    CHECK_EQ(a.server.cccd(14), 0u);
    // Service Changed's CCCD: local, indications only
    r = a.send(cat({{att::kWriteReq}, le16(9), le16(2)}));
    CHECK(r[0] == Bytes({att::kWriteRsp}) && a.out.host.empty());
    r = a.send(cat({{att::kWriteReq}, le16(9), le16(1)}));
    CHECK(r[0] == err(att::kWriteReq, 9, att::kCccdImproper));
    // an unknown characteristic's notification: dropped
    a.out = {};
    a.server.host_notification(77, {1}, &a.out);
    CHECK(a.out.pdus.empty());
}

TEST(att_one_request_at_a_time)
{
    Att a;
    // a read waits for the host; the next request waits for it
    a.send(cat({{att::kReadReq}, le16(16)}));
    const uint64_t first = a.out.host[0].request;
    auto r = a.send(cat({{att::kReadReq}, le16(3)}));
    CHECK(r.empty() && a.out.host.empty() && a.server.waiting());
    // commands and confirmations go on meanwhile
    r = a.send(cat({{att::kWriteCmd}, le16(21), {1}}));
    CHECK(r.empty() && a.out.host.size() == 1);
    // a stale id: ignored
    a.out = {};
    a.server.host_result(first + 100, 0, {9}, &a.out);
    CHECK(a.out.pdus.empty());
    // the answer, then the queued request's
    a.out = {};
    a.server.host_result(first, 0, {4}, &a.out);
    REQUIRE(a.out.pdus.size() == 2);
    CHECK(a.out.pdus[0] == Bytes({att::kReadRsp, 4}));
    CHECK(a.out.pdus[1] == Bytes({att::kReadRsp, 'P', 'u', 'l', 's', 'e'}));
    CHECK(!a.server.waiting());
    // the same id again: ignored
    a.out = {};
    a.server.host_result(first, 0, {4}, &a.out);
    CHECK(a.out.pdus.empty());
}

TEST(att_database_change)
{
    Att a;
    a.send(cat({{att::kWriteReq}, le16(9), le16(2)}));  // Service Changed indications on
    a.send(cat({{att::kWriteReq}, le16(14), le16(1)}));
    a.answer(0);
    CHECK_EQ(a.server.cccd(14), 1u);
    // a changed database: Service Changed for the whole range, CCCDs reset
    auto db = heart_rate_db();
    db.erase(db.begin() + 1);
    db.resize(5);  // the heart rate service only, without its include
    a.out = {};
    REQUIRE(a.server.set_database(db, &a.out));
    REQUIRE(a.out.pdus.size() == 1);
    CHECK(a.out.pdus[0] == cat({{att::kIndication}, le16(8), le16(1), le16(0xffff)}));
    CHECK_EQ(a.server.cccd(14), 0u);
    CHECK_EQ(a.server.cccd(9), 2u);
    CHECK_EQ(a.server.table().last_handle(), 17u);
    // a refused one leaves the table
    a.out = {};
    CHECK(!a.server.set_database({{GattKind::Descriptor, 1, u16(1), 0, 0}}, &a.out));
    CHECK_EQ(a.server.table().last_handle(), 17u);
    // MTU from the host clamped
    uint64_t ids = 0;
    AttServer small(1, &ids, 5);
    AttServer large(1, &ids, 9000);
    AttServer::Out o;
    small.set_database({}, &o);
    const Bytes mtu = cat({{att::kMtuReq}, le16(600)});
    small.guest_pdu(mtu.data(), mtu.size(), &o);
    large.guest_pdu(mtu.data(), mtu.size(), &o);
    REQUIRE(o.pdus.size() == 2);
    CHECK(o.pdus[0] == cat({{att::kMtuRsp}, le16(23)}));
    CHECK(o.pdus[1] == cat({{att::kMtuRsp}, le16(517)}));
    CHECK_EQ(large.mtu(), 517u);
}

TEST(att_database_change_mid_operation)
{
    // the heart rate database without its include: from handle 11 on each
    // handle names another attribute than in the old table
    auto moved = heart_rate_db();
    moved.erase(moved.begin() + 1);
    {
        // an Execute Write in progress: it fails at once, its remaining
        // write never reaches what the new table holds at its handle (21:
        // the 128-bit characteristic's value, now a descriptor), the old
        // write's late answer is ignored
        Att a;
        a.send(cat({{att::kPrepareWriteReq}, le16(18), le16(0), {7}}));
        a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(0), {8}}));
        a.send({att::kExecuteWriteReq, 1});
        REQUIRE(a.out.host.size() == 1 && a.out.host[0].attribute == 4);
        const uint64_t first = a.out.host[0].request;
        a.out = {};
        REQUIRE(a.server.set_database(moved, &a.out));
        REQUIRE(a.out.pdus.size() == 1);
        CHECK(a.out.pdus[0] == err(att::kExecuteWriteReq, 18, att::kUnlikely));
        CHECK(a.out.host.empty() && !a.server.waiting());
        a.out = {};
        a.server.host_result(first, 0, {}, &a.out);
        CHECK(a.out.pdus.empty() && a.out.host.empty());
    }
    {
        // the request waiting for the host and those queued behind it: each
        // answered Unlikely Error, none served against the new table
        Att a;
        a.send(cat({{att::kReadReq}, le16(16)}));
        const uint64_t first = a.out.host[0].request;
        a.send(cat({{att::kReadReq}, le16(21)}));
        a.send(cat({{att::kWriteReq}, le16(18), {1}}));
        CHECK(a.out.host.empty());
        a.out = {};
        REQUIRE(a.server.set_database(moved, &a.out));
        REQUIRE(a.out.pdus.size() == 3);
        CHECK(a.out.pdus[0] == err(att::kReadReq, 16, att::kUnlikely));
        CHECK(a.out.pdus[1] == err(att::kReadReq, 21, att::kUnlikely));
        CHECK(a.out.pdus[2] == err(att::kWriteReq, 18, att::kUnlikely));
        CHECK(a.out.host.empty() && !a.server.waiting());
        a.out = {};
        a.server.host_result(first, 0, {4}, &a.out);
        CHECK(a.out.pdus.empty() && a.out.host.empty());
        // the next request: the new table's (15: 0x2a38's value)
        a.send(cat({{att::kReadReq}, le16(15)}));
        REQUIRE(a.out.host.size() == 1);
        CHECK(a.out.host[0].attribute == 3);
    }
    {
        // a CCCD's write waiting: its late confirmation configures nothing
        // of the new table (14: a characteristic declaration now)
        Att a;
        a.send(cat({{att::kWriteReq}, le16(14), le16(1)}));
        REQUIRE(a.out.host.size() == 1);
        const uint64_t id = a.out.host[0].request;
        a.out = {};
        REQUIRE(a.server.set_database(moved, &a.out));
        REQUIRE(a.out.pdus.size() == 1);
        CHECK(a.out.pdus[0] == err(att::kWriteReq, 14, att::kUnlikely));
        a.out = {};
        a.server.host_result(id, 0, {}, &a.out);
        CHECK(a.out.pdus.empty());
        CHECK_EQ(a.server.cccd(14), 0u);
    }
    {
        // a Prepare Write queue the change dropped: its Execute Write fails
        // with nothing written; the next long write goes as usual
        Att a;
        a.send(cat({{att::kPrepareWriteReq}, le16(21), le16(0), {1}}));
        a.out = {};
        REQUIRE(a.server.set_database(moved, &a.out));
        CHECK(a.out.pdus.empty());
        a.send(cat({{att::kPrepareWriteReq}, le16(17), le16(0), {2}}));
        auto r = a.send({att::kExecuteWriteReq, 1});
        REQUIRE(r.size() == 1);
        CHECK(r[0] == err(att::kExecuteWriteReq, 21, att::kUnlikely));
        CHECK(a.out.host.empty());
        a.send(cat({{att::kPrepareWriteReq}, le16(17), le16(0), {3}}));
        r = a.send({att::kExecuteWriteReq, 1});
        CHECK(r.empty());
        REQUIRE(a.out.host.size() == 1);
        CHECK(a.out.host[0].attribute == 4 && a.out.host[0].value == Bytes({3}));
        CHECK(a.answer(0)[0] == Bytes({att::kExecuteWriteRsp}));
        // a queued Execute Write answered with the change takes the queue
        // with it: the next long write goes as usual
        a.send(cat({{att::kPrepareWriteReq}, le16(17), le16(0), {4}}));
        a.send(cat({{att::kReadReq}, le16(15)}));
        REQUIRE(a.out.host.size() == 1);
        a.send({att::kExecuteWriteReq, 1});
        a.out = {};
        REQUIRE(a.server.set_database(moved, &a.out));
        REQUIRE(a.out.pdus.size() == 2);
        CHECK(a.out.pdus[0] == err(att::kReadReq, 15, att::kUnlikely));
        CHECK(a.out.pdus[1] == err(att::kExecuteWriteReq, 0, att::kUnlikely));
        a.send(cat({{att::kPrepareWriteReq}, le16(17), le16(0), {5}}));
        r = a.send({att::kExecuteWriteReq, 1});
        CHECK(r.empty());
        REQUIRE(a.out.host.size() == 1);
        CHECK(a.out.host[0].attribute == 4 && a.out.host[0].value == Bytes({5}));
        CHECK(a.answer(0)[0] == Bytes({att::kExecuteWriteRsp}));
        // ... and a cancelled one just ends
        a.send(cat({{att::kPrepareWriteReq}, le16(17), le16(0), {1}}));
        a.out = {};
        REQUIRE(a.server.set_database(heart_rate_db(), &a.out));
        r = a.send({att::kExecuteWriteReq, 0});
        CHECK(r.size() == 1 && r[0] == Bytes({att::kExecuteWriteRsp}));
        r = a.send({att::kExecuteWriteReq, 1});
        CHECK(r.size() == 1 && r[0] == Bytes({att::kExecuteWriteRsp}));
    }
}

TEST(hci_le_scan)
{
    Rig rig;
    // an advertisement while not scanning: nothing
    rig.hci->le_advertisement(rig.advertisement(5));
    CHECK(rig.guest.packets().empty());
    // an active scan: the host's scan on, active
    auto ps = rig.cmd(kLeSetScanParameters, {1, 0x60, 0, 0x30, 0, 1, 0});
    CHECK(ps.size() == 1 && complete(ps[0], kLeSetScanParameters));
    CHECK(rig.fake.take().empty());
    rig.cmd(kLeSetScanEnable, {1, 0});
    auto calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "scan" && calls[0].on && calls[0].active);
    // a report: ADV_IND with the random static address, then no scan
    // response (all fits)
    rig.hci->le_advertisement(rig.advertisement(5));
    ps = rig.guest.packets();
    REQUIRE(ps.size() == 1);
    const Packet* rep = meta(ps, hci::kLeAdvertisingReport);
    REQUIRE(rep);
    const Address addr = *rig.hci->le_address(5);
    CHECK(rep->params[1] == 1 && rep->params[2] == adv::kInd && rep->params[3] == 0x01);
    CHECK(Address({rep->params[4], rep->params[5], rep->params[6], rep->params[7], rep->params[8], rep->params[9]}) ==
          addr);
    const Bytes data = build_advertising_data(rig.advertisement(5), true).adv;
    CHECK(rep->params[10] == data.size() && Bytes(rep->params.begin() + 11, rep->params.end() - 1) == data);
    CHECK(static_cast<int8_t>(rep->params.back()) == -60);
    // the same report within 100 ms: coalesced; after it, again
    rig.hci->le_advertisement(rig.advertisement(5));
    CHECK(rig.guest.packets().empty());
    rig.sched.clock_.now += 101 * kNsPerMs;
    rig.hci->le_advertisement(rig.advertisement(5));
    CHECK_EQ(rig.guest.packets().size(), 1u);
    // a changed one at once
    rig.hci->le_advertisement(rig.advertisement(5, "Pulse 2"));
    CHECK_EQ(rig.guest.packets().size(), 1u);
    // a long name: the scan response follows
    Advertisement big = rig.advertisement(6, "A heart rate sensor with a name");
    big.services = {u128(1)};
    rig.hci->le_advertisement(big);
    ps = rig.guest.packets();
    REQUIRE(ps.size() == 2);
    CHECK(ps[0].params[2] == adv::kInd && ps[1].params[2] == adv::kScanRsp);
    CHECK(ps[0].params[4] == ps[1].params[4]);
    // non-connectable: ADV_SCAN_IND with a scan response, else ADV_NONCONN_IND
    big.connectable = false;
    rig.hci->le_advertisement(big);
    ps = rig.guest.packets();
    REQUIRE(ps.size() == 2);
    CHECK(ps[0].params[2] == adv::kScanInd);
    Advertisement beacon;
    beacon.peripheral = 7;
    beacon.manufacturer = Bytes{0x4c, 0, 2, 0x15};
    rig.hci->le_advertisement(beacon);
    ps = rig.guest.packets();
    REQUIRE(ps.size() == 1);
    CHECK(ps[0].params[2] == adv::kNonconnInd && static_cast<int8_t>(ps[0].params.back()) == 127);
    // passive: one report, no scan response, the host's scan passive
    rig.cmd(kLeSetScanParameters, {0, 0x60, 0, 0x30, 0, 1, 0});
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "scan" && calls[0].on && !calls[0].active);
    big.connectable = true;
    big.name = "Another long name that will not fit";
    rig.hci->le_advertisement(big);
    ps = rig.guest.packets();
    CHECK(ps.size() == 1 && ps[0].params[2] == adv::kInd);
    // off
    rig.cmd(kLeSetScanEnable, {0, 0});
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "scan" && !calls[0].on);
    rig.hci->le_advertisement(rig.advertisement(5));
    CHECK(rig.guest.packets().empty());
    CHECK(rig.hci->stats().le_scans == 1 && rig.hci->stats().le_reports == 9);
    // filter duplicates: one report per address per enable
    rig.cmd(kLeSetScanEnable, {1, 1});
    rig.fake.take();
    rig.hci->le_advertisement(rig.advertisement(8, "a"));
    rig.hci->le_advertisement(rig.advertisement(8, "b"));
    CHECK_EQ(rig.guest.packets().size(), 1u);
    rig.cmd(kLeSetScanEnable, {0, 0});
    rig.cmd(kLeSetScanEnable, {1, 1});
    rig.hci->le_advertisement(rig.advertisement(8, "c"));
    CHECK_EQ(rig.guest.packets().size(), 1u);
    // accept list only: the listed address alone
    rig.cmd(kLeSetScanEnable, {0, 0});
    const Address a8 = *rig.hci->le_address(8);
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(a8.begin(), a8.end())}));
    rig.cmd(kLeSetScanParameters, {1, 0x60, 0, 0x30, 0, 1, 1});
    rig.cmd(kLeSetScanEnable, {1, 0});
    rig.hci->le_advertisement(rig.advertisement(5, "x"));
    rig.hci->le_advertisement(rig.advertisement(8, "y"));
    ps = rig.guest.packets();
    REQUIRE(ps.size() == 1);
    CHECK(ps[0].params[4] == a8[0] && ps[0].params[9] == a8[5]);
}

TEST(hci_without_host)
{
    // no host: the scan finds nothing, LE Create Connection waits, pushes
    // are ignored (the controller of today)
    Rig rig(false);
    rig.cmd(kLeSetScanParameters, {1, 0x60, 0, 0x30, 0, 1, 0});
    rig.cmd(kLeSetScanEnable, {1, 0});
    rig.hci->le_advertisement(rig.advertisement(5));
    CHECK(rig.guest.packets().empty());
    CHECK(!rig.hci->le_address(5));
    auto ps = rig.cmd(kLeCreateConnection, cat({le16(0x60), le16(0x30), {0, 1}, Bytes(6, 1), {1}, le16(0x18),
                                                le16(0x28), le16(0), le16(0x1f4), le16(0), le16(0)}));
    CHECK(ps.size() == 1 && status(ps[0], kLeCreateConnection, 0));
    rig.hci->le_connected(5, heart_rate_db(), 23);
    CHECK(rig.guest.packets().empty());
    ps = rig.cmd(kLeCreateConnectionCancel);
    REQUIRE(ps.size() == 2);
    CHECK(complete(ps[0], kLeCreateConnectionCancel) && ps[1].params[1] == hci::kUnknownConnection);
    CHECK_EQ(rig.hci->stats().le_scans, 0u);
}

TEST(hci_le_connect)
{
    Rig rig;
    const Address a = rig.discover(5);
    rig.discover(6);
    // the accept list holds it; LE Create Connection asks the host
    auto ps = rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(a.begin(), a.end())}));
    CHECK(ps.size() == 1 && complete(ps[0], kLeAddToAcceptList));
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(6, 0x77)}));  // not a host peripheral
    ps = rig.cmd(kLeCreateConnection, cat({le16(0x60), le16(0x30), {1, 0}, Bytes(6, 0), {1}, le16(0x18),
                                           le16(0x28), le16(2), le16(0x1f4), le16(0), le16(0)}));
    CHECK(ps.size() == 1 && status(ps[0], kLeCreateConnection, 0));
    auto calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "connect" && calls[0].on && calls[0].peripheral == 5);
    // a second one meanwhile: disallowed
    ps = rig.cmd(kLeCreateConnection, cat({le16(0x60), le16(0x30), {1, 0}, Bytes(6, 0), {1}, le16(0x18),
                                           le16(0x28), le16(0), le16(0x1f4), le16(0), le16(0)}));
    CHECK(status(ps[0], kLeCreateConnection, hci::kCommandDisallowed));
    // a peripheral not asked for that connects: refused
    rig.hci->le_connected(6, heart_rate_db(), 23);
    calls = rig.fake.take();
    CHECK(calls.size() == 1 && calls[0].what == "connect" && !calls[0].on && calls[0].peripheral == 6);
    CHECK(rig.guest.packets().empty());
    // the host connected it with its database: LE Connection Complete
    rig.hci->le_connected(5, heart_rate_db(), 517);
    ps = rig.guest.packets();
    const Packet* cc = meta(ps, hci::kLeConnectionComplete);
    REQUIRE(cc);
    const uint16_t h = static_cast<uint16_t>(cc->params[2] | cc->params[3] << 8);
    CHECK(cc->params[1] == 0 && h >= 1 && h <= 0x0eff && cc->params[4] == 0 && cc->params[5] == 1);
    CHECK(Address({cc->params[6], cc->params[7], cc->params[8], cc->params[9], cc->params[10], cc->params[11]}) == a);
    CHECK(cc->params[12] == 0x18 && cc->params[14] == 2 && cc->params[16] == 0xf4 && cc->params[17] == 0x01);
    CHECK_EQ(rig.hci->le_links(), 1u);
    // a cancel now: nothing pending
    ps = rig.cmd(kLeCreateConnectionCancel);
    CHECK(ps.size() == 1 && complete(ps[0], kLeCreateConnectionCancel));
    Bytes ret;
    complete(ps[0], kLeCreateConnectionCancel, &ret);
    CHECK(ret == Bytes({hci::kCommandDisallowed}));
    // ATT over ACL: each packet completed, the MTU, a read through the host
    ps = rig.send(acl(h, frame(4, cat({{att::kMtuReq}, le16(517)}))));
    const Packet* done = event(ps, hci::kEvNumberOfCompletedPackets);
    REQUIRE(done);
    CHECK(done->params == cat({{1}, le16(h), le16(1)}));
    auto att = rig.att_out(ps);
    REQUIRE(att.size() == 1);
    CHECK(att[0] == cat({{att::kMtuRsp}, le16(517)}));
    att = rig.att(h, cat({{att::kReadReq}, le16(16)}));
    CHECK(att.empty());
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1 && calls[0].what == "gatt");
    CHECK(calls[0].gatt.op == GattOp::Read && calls[0].gatt.attribute == 3 && calls[0].gatt.peripheral == 5);
    rig.hci->le_gatt_result(5, calls[0].gatt.request, 0, {0x02});
    att = rig.att_out(rig.guest.packets());
    REQUIRE(att.size() == 1);
    CHECK(att[0] == Bytes({att::kReadRsp, 0x02}));
    // notifications on, then one of 300 bytes: two fragments of 251 at most
    rig.att(h, cat({{att::kWriteReq}, le16(14), le16(1)}));
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1 && calls[0].gatt.op == GattOp::NotifyOn);
    rig.hci->le_gatt_result(5, calls[0].gatt.request, 0, {});
    CHECK(rig.att_out(rig.guest.packets())[0] == Bytes({att::kWriteRsp}));
    rig.hci->le_notification(5, 1, Bytes(300, 0x33));
    ps = rig.guest.packets();
    REQUIRE(ps.size() == 2);
    CHECK(ps[0].params.size() == 251 && (ps[0].hf >> 12) == 2 && (ps[1].hf >> 12) == 1);
    att = rig.att_out(ps);
    REQUIRE(att.size() == 1);
    CHECK(att[0].size() == 3 + 300 && att[0][0] == att::kNotification);
    // the guest's frame in two ACL packets
    const Bytes f = frame(4, cat({{att::kWriteReq}, le16(18), Bytes(100, 1)}));
    rig.send(acl(h, Bytes(f.begin(), f.begin() + 50)));
    CHECK(rig.fake.take().empty());
    ps = rig.send(acl(h, Bytes(f.begin() + 50, f.end()), false));
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].gatt.op == GattOp::Write && calls[0].gatt.value == Bytes(100, 1));
    CHECK(rig.hci->stats().acl_in == 5 && rig.hci->stats().le_connections == 1);
    // ACL to another handle: dropped, no completion
    ps = rig.send(acl(0x0123, frame(4, {att::kMtuReq, 23, 0})));
    CHECK(ps.empty());
    // Disconnect: the host's connect off, Disconnection Complete 0x16
    ps = rig.cmd(kDisconnect, cat({le16(h), {0x13}}));
    REQUIRE(ps.size() == 2);
    CHECK(status(ps[0], kDisconnect, 0));
    CHECK(ps[1].code == hci::kEvDisconnectionComplete && ps[1].params == cat({{0}, le16(h), {0x16}}));
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "connect" && !calls[0].on && calls[0].peripheral == 5);
    // late results and notifications: ignored
    rig.hci->le_gatt_result(5, calls[0].gatt.request, 0, {1});
    rig.hci->le_notification(5, 1, {1});
    CHECK(rig.guest.packets().empty());
    CHECK_EQ(rig.hci->le_links(), 0u);
    // the host's end of a link: the peripheral's (0x13), lost (0x08)
    const uint16_t h2 = rig.connect(5);
    REQUIRE(h2 != 0 && h2 != h);
    rig.hci->le_disconnected(5, LeReason::Remote);
    ps = rig.guest.packets();
    REQUIRE(ps.size() == 1);
    CHECK(ps[0].params == cat({{0}, le16(h2), {0x13}}));
    const uint16_t h3 = rig.connect(5);
    rig.hci->le_disconnected(5, LeReason::Timeout);
    ps = rig.guest.packets();
    CHECK(ps.size() == 1 && ps[0].params == cat({{0}, le16(h3), {0x08}}));
}

TEST(hci_le_connect_cancel_and_failure)
{
    Rig rig;
    const Address a = rig.discover(5);
    const Address b = rig.discover(6);
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(a.begin(), a.end())}));
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(b.begin(), b.end())}));
    const Bytes create = cat({le16(0x60), le16(0x30), {1, 0}, Bytes(6, 0), {1}, le16(0x18), le16(0x28), le16(0),
                              le16(0x1f4), le16(0), le16(0)});
    rig.cmd(kLeCreateConnection, create);
    auto calls = rig.fake.take();
    CHECK(calls.size() == 2 && calls[0].on && calls[1].on);
    // the list changes meanwhile: the host's attempt of the removed one cancelled
    rig.cmd(kLeRemoveFromAcceptList, cat({{1}, Bytes(b.begin(), b.end())}));
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(!calls[0].on && calls[0].peripheral == 6);
    // the cancel: the host's attempts off, LE Connection Complete 0x02
    auto ps = rig.cmd(kLeCreateConnectionCancel);
    REQUIRE(ps.size() == 2);
    CHECK(complete(ps[0], kLeCreateConnectionCancel) && ps[1].params[1] == hci::kUnknownConnection);
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(!calls[0].on && calls[0].peripheral == 5);
    // connected after the cancel: refused
    rig.hci->le_connected(5, heart_rate_db(), 23);
    calls = rig.fake.take();
    CHECK(calls.size() == 1 && !calls[0].on);
    CHECK(rig.guest.packets().empty());
    // the host could not connect: 0x3e with its address
    rig.cmd(kLeCreateConnection, create);
    rig.fake.take();
    rig.hci->le_disconnected(5, LeReason::Failed);
    ps = rig.guest.packets();
    const Packet* cc = meta(ps, hci::kLeConnectionComplete);
    REQUIRE(cc);
    CHECK(cc->params[1] == hci::kFailedToEstablish && cc->params[6] == a[0] && cc->params[11] == a[5]);
    CHECK_EQ(rig.hci->stats().le_failed, 1u);
    // a database the table cannot hold: failed too
    rig.cmd(kLeCreateConnection, create);
    rig.fake.take();
    rig.hci->le_connected(5, {{GattKind::Descriptor, 1, u16(1), 0, 0}}, 23);
    ps = rig.guest.packets();
    cc = meta(ps, hci::kLeConnectionComplete);
    CHECK(cc && cc->params[1] == hci::kFailedToEstablish);
    calls = rig.fake.take();
    CHECK(calls.size() == 1 && !calls[0].on && calls[0].peripheral == 5);
    // a direct connection (policy 0) to the peer address
    rig.cmd(kLeClearAcceptList);
    rig.cmd(kLeCreateConnection, cat({le16(0x60), le16(0x30), {0, 1}, Bytes(b.begin(), b.end()), {1}, le16(0x18),
                                      le16(0x28), le16(0), le16(0x1f4), le16(0), le16(0)}));
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].on && calls[0].peripheral == 6);
    rig.cmd(kLeCreateConnectionCancel);
    // the accept list's size
    for (uint8_t i = 0; i < 16; i++) rig.cmd(kLeAddToAcceptList, {1, i, 1, 1, 1, 1, 1});
    ps = rig.cmd(kLeAddToAcceptList, {1, 99, 1, 1, 1, 1, 1});
    Bytes ret;
    CHECK(complete(ps[0], kLeAddToAcceptList, &ret) && ret == Bytes({hci::kMemoryFull}));
}

TEST(hci_le_peers_bounded)
{
    // at most 1024 peers (Options::peer_limit): a new one lets the one seen
    // longest ago go that is neither linked, asked for nor listed, with its
    // address (the same again when it is seen again)
    Rig rig;
    REQUIRE(rig.connect(1) != 0);
    rig.hci->le_advertisement(rig.advertisement(2));
    const Address a2 = *rig.hci->le_address(2);
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(a2.begin(), a2.end())}));
    for (uint64_t id = 3; id <= 1024; id++) rig.hci->le_advertisement(rig.advertisement(id));
    REQUIRE(rig.hci->le_address(3) && rig.hci->le_address(4));
    const Address a3 = *rig.hci->le_address(3), a4 = *rig.hci->le_address(4);
    rig.guest.packets();
    rig.fake.take();
    rig.hci->le_advertisement(rig.advertisement(1025));
    CHECK(!rig.hci->le_address(3));
    CHECK(rig.hci->le_address(1) && rig.hci->le_address(2) && rig.hci->le_address(4) && rig.hci->le_address(1025));
    rig.hci->le_advertisement(rig.advertisement(1026));
    CHECK(!rig.hci->le_address(4));
    // seen again: its address again, reported
    rig.hci->le_advertisement(rig.advertisement(3));
    CHECK(rig.hci->le_address(3) == a3);
    CHECK(meta(rig.guest.packets(), hci::kLeAdvertisingReport));
    CHECK(!rig.hci->le_address(5));
    // a let-go address the guest lists for an LE Create Connection: asked
    // for once the host sees it again
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(a4.begin(), a4.end())}));
    rig.cmd(kLeCreateConnection, cat({le16(0x60), le16(0x30), {1, 0}, Bytes(6, 0), {1}, le16(0x18), le16(0x28),
                                      le16(0), le16(0x1f4), le16(0), le16(0)}));
    auto calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "connect" && calls[0].on && calls[0].peripheral == 2);
    rig.hci->le_advertisement(rig.advertisement(4));
    CHECK(rig.hci->le_address(4) == a4);
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    CHECK(calls[0].what == "connect" && calls[0].on && calls[0].peripheral == 4);
}

TEST(hci_le_link_commands)
{
    Rig rig;
    const uint16_t h = rig.connect(5);
    REQUIRE(h);
    auto ps = rig.cmd(kReadRemoteVersion, le16(h));
    REQUIRE(ps.size() == 2);
    CHECK(status(ps[0], kReadRemoteVersion, 0) && ps[1].code == hci::kEvReadRemoteVersionComplete);
    CHECK(ps[1].params == cat({{0}, le16(h), {0x08}, le16(0xffff), le16(0)}));
    ps = rig.cmd(kLeReadRemoteFeatures, le16(h));
    REQUIRE(ps.size() == 2);
    const Packet* f = meta(ps, hci::kLeReadRemoteFeaturesComplete);
    CHECK(f && f->params == cat({{hci::kLeReadRemoteFeaturesComplete, 0}, le16(h), {1, 0, 0, 0, 0, 0, 0, 0}}));
    ps = rig.cmd(kLeConnectionUpdate, cat({le16(h), le16(0x30), le16(0x40), le16(1), le16(0x200), le16(0), le16(0)}));
    const Packet* u = meta(ps, hci::kLeConnectionUpdateComplete);
    CHECK(status(ps[0], kLeConnectionUpdate, 0) && u &&
          u->params == cat({{hci::kLeConnectionUpdateComplete, 0}, le16(h), le16(0x30), le16(1), le16(0x200)}));
    ps = rig.cmd(kLeStartEncryption, cat({le16(h), Bytes(8 + 2 + 16, 0)}));
    REQUIRE(ps.size() == 2);
    CHECK(ps[1].code == hci::kEvEncryptionChange && ps[1].params == cat({{hci::kKeyMissing}, le16(h), {0}}));
    ps = rig.cmd(kLeSetDataLength, cat({le16(h), le16(251), le16(2120)}));
    REQUIRE(ps.size() == 2);
    Bytes ret;
    CHECK(complete(ps[0], kLeSetDataLength, &ret) && ret == cat({{0}, le16(h)}));
    const Packet* dl = meta(ps, hci::kLeDataLengthChange);
    CHECK(dl && dl->params == cat({{hci::kLeDataLengthChange}, le16(h), le16(251), le16(2120), le16(251),
                                   le16(2120)}));
    ps = rig.cmd(kReadRssi, le16(h));
    CHECK(complete(ps[0], kReadRssi, &ret) && ret == cat({{0}, le16(h), {static_cast<uint8_t>(-60)}}));
    // an unknown handle: Unknown Connection Identifier
    for (uint16_t op : {kDisconnect, kReadRemoteVersion, kLeReadRemoteFeatures, kLeStartEncryption}) {
        ps = rig.cmd(op, cat({le16(0x0e00), {0x13}}));
        CHECK(ps.size() == 1 && status(ps[0], op, hci::kUnknownConnection));
    }
    ps = rig.cmd(kLeSetDataLength, cat({le16(0x0e00), le16(27), le16(328)}));
    CHECK(complete(ps[0], kLeSetDataLength, &ret) && ret[0] == hci::kUnknownConnection);
    ps = rig.cmd(kReadRssi, le16(0x0e00));
    CHECK(complete(ps[0], kReadRssi, &ret) && ret[0] == hci::kUnknownConnection);
}

TEST(hci_l2cap_signalling_and_smp)
{
    Rig rig;
    const uint16_t h = rig.connect(5);
    REQUIRE(h);
    auto frames = [&](const std::vector<Packet>& ps) {
        std::vector<std::pair<uint16_t, Bytes>> out;
        for (const Packet& p : ps) {
            uint16_t cid;
            Bytes payload;
            if (p.type == h4::kAcl && l2cap(rig.guest, p, &cid, &payload)) out.emplace_back(cid, payload);
        }
        return out;
    };
    // SMP: a Pairing Request gets Pairing Failed, Pairing Not Supported
    auto out = frames(rig.send(acl(h, frame(6, {0x01, 0x03, 0x00, 0x01, 0x10, 0x07, 0x07}))));
    REQUIRE(out.size() == 1);
    CHECK(out[0].first == 6 && out[0].second == Bytes({0x05, 0x05}));
    CHECK(frames(rig.send(acl(h, frame(6, {0x03, 1, 2})))).empty());
    CHECK_EQ(rig.hci->stats().smp_refused, 1u);
    // LE signalling: a credit based connection refused, other requests rejected
    out = frames(rig.send(acl(h, frame(5, {0x14, 7, 10, 0, 0x27, 0, 0x40, 0, 0x00, 2, 0xf7, 0, 1, 0}))));
    REQUIRE(out.size() == 1);
    CHECK(out[0].first == 5 && out[0].second == Bytes({0x15, 7, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0}));
    out = frames(rig.send(acl(h, frame(5, {0x12, 9, 8, 0, 6, 0, 6, 0, 0, 0, 0xf4, 1}))));
    REQUIRE(out.size() == 1);
    CHECK(out[0].second == Bytes({0x01, 9, 2, 0, 0, 0}));
    CHECK(frames(rig.send(acl(h, frame(5, {0x13, 9, 2, 0, 0, 0})))).empty());
    // another CID: dropped (but completed)
    auto ps = rig.send(acl(h, frame(0x40, {1, 2, 3})));
    CHECK(ps.size() == 1 && ps[0].code == hci::kEvNumberOfCompletedPackets);
    // a frame over the limit, a continuation without its start: dropped
    ps = rig.send(acl(h, cat({le16(5000), le16(4), Bytes(10, 0)})));
    CHECK(frames(ps).empty());
    ps = rig.send(acl(h, Bytes(8, 0), false));
    CHECK(frames(ps).empty() && ps.size() == 1);
}

TEST(hci_le_resets_turn_the_host_off)
{
    Rig rig;
    const uint16_t h = rig.connect(5);
    REQUIRE(h);
    const Address b = *rig.hci->le_address(5);
    rig.discover(6);
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(b.begin(), b.end())}));
    const Address c = *rig.hci->le_address(6);
    rig.cmd(kLeAddToAcceptList, cat({{1}, Bytes(c.begin(), c.end())}));
    rig.cmd(kLeCreateConnection, cat({le16(0x60), le16(0x30), {1, 0}, Bytes(6, 0), {1}, le16(0x18), le16(0x28),
                                      le16(0), le16(0x1f4), le16(0), le16(0)}));
    auto calls = rig.fake.take();
    REQUIRE(calls.size() == 1 && calls[0].peripheral == 6);  // 5 is connected already
    // a reset: the link, the attempt and the scan off
    rig.cmd(kReset);
    calls = rig.fake.take();
    REQUIRE(calls.size() == 3);
    CHECK(calls[0].what == "connect" && !calls[0].on && calls[0].peripheral == 5);
    CHECK(calls[1].what == "connect" && !calls[1].on && calls[1].peripheral == 6);
    CHECK(calls[2].what == "scan" && !calls[2].on);
    CHECK_EQ(rig.hci->le_links(), 0u);
    // the transport's close: the same
    rig.connect(5);
    rig.fake.take();
    rig.hci->transport_open(false);
    calls = rig.fake.take();
    REQUIRE(calls.size() == 2);
    CHECK(calls[0].what == "connect" && !calls[0].on);
    CHECK(calls[1].what == "scan" && !calls[1].on);
    // the address stays the controller's
    CHECK(*rig.hci->le_address(5) == b);
}

TEST(hci_disconnect_in_an_operation)
{
    Rig rig;
    const uint16_t h = rig.connect(5);
    REQUIRE(h);
    rig.att(h, cat({{att::kReadReq}, le16(16)}));
    auto calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    rig.hci->le_disconnected(5, LeReason::Remote);
    rig.guest.packets();
    // the read's late answer reaches nobody; a new link starts afresh
    rig.hci->le_gatt_result(5, calls[0].gatt.request, 0, {1});
    CHECK(rig.guest.packets().empty());
    const uint16_t h2 = rig.connect(5);
    REQUIRE(h2);
    auto att = rig.att(h2, cat({{att::kReadReq}, le16(3)}));
    REQUIRE(att.size() == 1);
    CHECK(att[0] == Bytes({att::kReadRsp, 'P', 'u', 'l', 's', 'e'}));
    // a write in flight and the guest's own Disconnect
    rig.att(h2, cat({{att::kWriteReq}, le16(18), {1}}));
    calls = rig.fake.take();
    REQUIRE(calls.size() == 1);
    rig.cmd(kDisconnect, cat({le16(h2), {0x13}}));
    rig.hci->le_gatt_result(5, calls[0].gatt.request, 0, {});
    CHECK(rig.att_out(rig.guest.packets()).empty());
}

// The host's threads push while the guest's commands and ACL come and the
// host answers from inside its calls; stop() in the middle: nothing reaches
// the host after it
TEST(hci_le_teardown_under_threads)
{
    for (int round = 0; round < 20; round++) {
        struct Echo final : LeHost {
            HciController* hci = nullptr;
            std::atomic<bool> stopped{false};
            std::atomic<int> after{0};
            std::atomic<int> calls{0};
            void scan(bool, bool) override { note(); }
            void connect(uint64_t peripheral, bool on) override
            {
                note();
                if (on) hci->le_connected(peripheral, heart_rate_db(), 100);  // from inside the call
            }
            void gatt(const GattRequest& r) override
            {
                note();
                hci->le_gatt_result(r.peripheral, r.request, 0, {1, 2, 3});
            }
            void note()
            {
                calls++;
                if (stopped) after++;
            }
        } echo;
        ManualScheduler sched;
        HciController::Options o;
        o.le_host = &echo;
        o.address_salt = 99;
        HciController hci(&sched, o);
        echo.hci = &hci;
        std::atomic<size_t> wire{0};
        hci.set_output([&](const uint8_t*, size_t n) {
            wire += n;
            return n;
        });
        hci.transport_open(true);
        auto send = [&](const Bytes& b) { hci.receive(b.data(), b.size()); };
        send(command(kLeSetScanParameters, {1, 0x60, 0, 0x30, 0, 1, 0}));
        send(command(kLeSetScanEnable, {1, 0}));
        Advertisement a;
        a.peripheral = 5;
        a.connectable = true;
        hci.le_advertisement(a);
        const Address addr = *hci.le_address(5);
        send(command(kLeAddToAcceptList, cat({{1}, Bytes(addr.begin(), addr.end())})));
        std::atomic<bool> run{true};
        std::thread pusher([&] {
            uint64_t n = 0;
            while (run) {
                Advertisement x;
                x.peripheral = 10 + n % 7;
                x.name = std::to_string(n++);
                hci.le_advertisement(x);
                hci.le_notification(5, 1, {1, 2});
                hci.le_disconnected(5 + n % 2, LeReason::Remote);
            }
        });
        std::thread guest([&] {
            while (run) {
                send(command(kLeCreateConnection, cat({le16(0x60), le16(0x30), {1, 0}, Bytes(6, 0), {1}, le16(0x18),
                                                       le16(0x28), le16(0), le16(0x1f4), le16(0), le16(0)})));
                for (uint16_t h = 1; h < 4; h++) {
                    send(acl(h, frame(4, cat({{att::kReadReq}, le16(16)}))));
                    send(acl(h, frame(4, cat({{att::kWriteReq}, le16(14), le16(1)}))));
                }
                send(command(kLeCreateConnectionCancel));
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        hci.stop();
        echo.stopped = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        run = false;
        pusher.join();
        guest.join();
        CHECK_EQ(echo.after.load(), 0);
        CHECK(echo.calls.load() > 0);
    }
}
