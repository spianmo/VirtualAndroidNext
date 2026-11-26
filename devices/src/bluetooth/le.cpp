// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host's LE central's pure parts (le.h): UUIDs, the advertising data
// of an advertisement, the peripherals' random static addresses.
#include "van/devices/bluetooth/le.h"

#include <algorithm>
#include <cstring>

namespace van::devices::bluetooth {
namespace {

// The Bluetooth base UUID, 00000000-0000-1000-8000-00805f9b34fb, as written
constexpr uint8_t kBase[16] = {0, 0, 0, 0, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb};

// The 128-bit form as written
std::array<uint8_t, 16> full(const Uuid& u)
{
    std::array<uint8_t, 16> b{};
    std::memcpy(b.data(), kBase, 16);
    if (u.size == 2) {
        b[2] = u.be[0];
        b[3] = u.be[1];
    } else if (u.size == 4) {
        std::memcpy(b.data(), u.be.data(), 4);
    } else if (u.size == 16) {
        std::memcpy(b.data(), u.be.data(), 16);
    }
    return b;
}

uint64_t mix(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

using Bytes = std::vector<uint8_t>;

Bytes structure(uint8_t type, const Bytes& data)
{
    Bytes s;
    s.reserve(2 + data.size());
    s.push_back(static_cast<uint8_t>(1 + data.size()));
    s.push_back(type);
    s.insert(s.end(), data.begin(), data.end());
    return s;
}

// The longest prefix of s of at most n bytes that ends at a UTF-8 boundary
size_t utf8_prefix(const std::string& s, size_t n)
{
    if (n >= s.size()) return s.size();
    while (n > 0 && (static_cast<uint8_t>(s[n]) & 0xc0) == 0x80) n--;
    return n;
}

class Packer {
public:
    explicit Packer(bool scan_response) : scan_response_(scan_response) {}

    AdvertisingData out;

    size_t room(const Bytes& v) const { return ad::kMax - v.size(); }
    // The part with the most room for a cut structure
    Bytes& roomiest()
    {
        if (scan_response_ && room(out.scan_response) > room(out.adv)) return out.scan_response;
        return out.adv;
    }
    bool place(const Bytes& s)
    {
        if (s.size() <= room(out.adv)) {
            out.adv.insert(out.adv.end(), s.begin(), s.end());
            return true;
        }
        if (scan_response_ && s.size() <= room(out.scan_response)) {
            out.scan_response.insert(out.scan_response.end(), s.begin(), s.end());
            return true;
        }
        return false;
    }
    void other(const Bytes& s)
    {
        if (!place(s)) out.dropped++;
    }
    // A UUID list of one size: complete where it fits, else as many as fit
    void list(const std::vector<Uuid>& uuids, uint8_t size, uint8_t complete, uint8_t incomplete)
    {
        Bytes data;
        for (const Uuid& u : uuids) {
            if (u.size != size) continue;
            const Bytes le = u.le();
            data.insert(data.end(), le.begin(), le.end());
        }
        if (data.empty() || place(structure(complete, data))) return;
        // the ADV where one fits there (a passive scan sees only it)
        Bytes& v = !scan_response_ || room(out.adv) >= 2u + size ? out.adv : out.scan_response;
        const size_t fit = room(v) >= 2 ? (room(v) - 2) / size : 0;
        out.dropped++;
        if (fit == 0) return;
        data.resize(fit * size);
        const Bytes s = structure(incomplete, data);
        v.insert(v.end(), s.begin(), s.end());
    }
    void name(const std::string& n)
    {
        if (n.empty()) return;
        if (place(structure(ad::kCompleteName, Bytes(n.begin(), n.end())))) return;
        Bytes& v = roomiest();
        out.dropped++;
        if (room(v) < 3) return;
        const size_t len = utf8_prefix(n, room(v) - 2);
        if (len == 0) return;
        const Bytes s = structure(ad::kShortName, Bytes(n.begin(), n.begin() + static_cast<std::ptrdiff_t>(len)));
        v.insert(v.end(), s.begin(), s.end());
    }

private:
    bool scan_response_;
};

}  // namespace

Uuid Uuid::of16(uint16_t v)
{
    Uuid u;
    u.be[0] = static_cast<uint8_t>(v >> 8);
    u.be[1] = static_cast<uint8_t>(v);
    u.size = 2;
    return u;
}

Uuid Uuid::of(const uint8_t* be, size_t len)
{
    Uuid u;
    if (len != 2 && len != 4 && len != 16) return u;
    std::memcpy(u.be.data(), be, len);
    u.size = static_cast<uint8_t>(len);
    return u;
}

std::optional<uint16_t> Uuid::short16() const
{
    if (size == 2) return static_cast<uint16_t>(be[0] << 8 | be[1]);
    if (size != 4 && size != 16) return std::nullopt;
    const std::array<uint8_t, 16> b = full(*this);
    if (b[0] != 0 || b[1] != 0 || std::memcmp(b.data() + 4, kBase + 4, 12) != 0) return std::nullopt;
    return static_cast<uint16_t>(b[2] << 8 | b[3]);
}

std::vector<uint8_t> Uuid::att() const
{
    if (const auto s = short16()) return {static_cast<uint8_t>(*s), static_cast<uint8_t>(*s >> 8)};
    if (!valid()) return {};
    const std::array<uint8_t, 16> b = full(*this);
    return std::vector<uint8_t>(b.rbegin(), b.rend());
}

std::vector<uint8_t> Uuid::le() const
{
    if (!valid()) return {};
    return std::vector<uint8_t>(be.rbegin() + (16 - size), be.rend());
}

bool Uuid::operator==(const Uuid& o) const
{
    if (!valid() || !o.valid()) return size == o.size;
    return full(*this) == full(o);
}

AdvertisingData build_advertising_data(const Advertisement& a, bool scan_response)
{
    Packer p(scan_response);
    p.other(structure(ad::kFlags, {a.connectable ? ad::kDiscoverable : ad::kNotDiscoverable}));
    p.list(a.services, 2, ad::kComplete16, ad::kIncomplete16);
    p.list(a.services, 4, ad::kComplete32, ad::kIncomplete32);
    p.list(a.services, 16, ad::kComplete128, ad::kIncomplete128);
    if (a.manufacturer) p.other(structure(ad::kManufacturer, *a.manufacturer));
    for (const ServiceData& sd : a.service_data) {
        if (!sd.uuid.valid()) continue;
        const uint8_t type = sd.uuid.size == 2   ? ad::kServiceData16
                             : sd.uuid.size == 4 ? ad::kServiceData32
                                                 : ad::kServiceData128;
        Bytes data = sd.uuid.le();
        data.insert(data.end(), sd.data.begin(), sd.data.end());
        p.other(structure(type, data));
    }
    if (a.tx_power) p.other(structure(ad::kTxPower, {static_cast<uint8_t>(*a.tx_power)}));
    const std::pair<uint8_t, uint8_t> solicited[] = {{2, ad::kSolicited16}, {4, ad::kSolicited32},
                                                     {16, ad::kSolicited128}};
    for (const auto& [size, type] : solicited) {
        Bytes data;
        for (const Uuid& u : a.solicited) {
            if (u.size != size) continue;
            const Bytes le = u.le();
            data.insert(data.end(), le.begin(), le.end());
        }
        if (!data.empty()) p.other(structure(type, data));
    }
    p.name(a.name);
    return p.out;
}

Address AddressMap::address(uint64_t peripheral)
{
    if (auto it = by_id_.find(peripheral); it != by_id_.end()) return it->second;
    constexpr uint64_t kRandomBits = (uint64_t{1} << 46) - 1;
    for (uint64_t n = 0;; n++) {
        const uint64_t x = mix(salt_ ^ mix(peripheral + n * 0x9e3779b97f4a7c15ull));
        const uint64_t random = x & kRandomBits;
        if (random == 0 || random == kRandomBits) continue;
        Address a{};
        const uint64_t v = random | uint64_t{3} << 46;  // static random: top bits 11
        for (int i = 0; i < 6; i++) a[static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i));
        if (by_address_.count(a)) continue;
        by_id_[peripheral] = a;
        by_address_[a] = peripheral;
        return a;
    }
}

void AddressMap::forget(uint64_t peripheral)
{
    auto it = by_id_.find(peripheral);
    if (it == by_id_.end()) return;
    by_address_.erase(it->second);
    by_id_.erase(it);
}

uint64_t AddressMap::peripheral(const Address& address) const
{
    auto it = by_address_.find(address);
    return it == by_address_.end() ? 0 : it->second;
}

}  // namespace van::devices::bluetooth
