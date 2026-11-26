// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/modem/sim_card.h"

#include <algorithm>

namespace van::devices::modem {

namespace {

// Status words (TS 31.101 10.2) as AT+CRSM gives them: decimal sw1,sw2
constexpr std::string_view kOk = "144,0";                 // 9000
constexpr std::string_view kNotFound = "106,130";         // 6A82 file not found
constexpr std::string_view kNoRecord = "106,131";         // 6A83 record not found
constexpr std::string_view kBadP1P2 = "106,134";          // 6A86 incorrect P1 P2
constexpr std::string_view kWrongOffset = "107,0";        // 6B00 wrong parameters P1 P2
constexpr std::string_view kWrongStructure = "105,129";   // 6981 incompatible with the file structure
constexpr std::string_view kReadOnly = "105,130";         // 6982 security status not satisfied
constexpr std::string_view kNoInstruction = "109,0";      // 6D00 instruction not supported

constexpr int kEfIccid = 0x2fe2;
constexpr int kEfImsi = 0x6f07;
constexpr int kEfAd = 0x6fad;
constexpr int kEfSpn = 0x6f46;
constexpr int kEfMsisdn = 0x6f40;

// The alpha identifier of the EF_MSISDN record (unused, FF)
constexpr size_t kMsisdnAlpha = 14;

int digit(char c) { return c >= '0' && c <= '9' ? c - '0' : 0xf; }

// Digits as swapped-nibble BCD: the first digit in the low nibble, F after
// an odd last digit
std::vector<uint8_t> swapped_bcd(std::string_view digits)
{
    std::vector<uint8_t> b;
    for (size_t i = 0; i < digits.size(); i += 2) {
        const int lo = digit(digits[i]);
        const int hi = i + 1 < digits.size() ? digit(digits[i + 1]) : 0xf;
        b.push_back(static_cast<uint8_t>(hi << 4 | lo));
    }
    return b;
}

void append_hex(std::string& s, const uint8_t* p, size_t n)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < n; i++) {
        s += kHex[p[i] >> 4];
        s += kHex[p[i] & 0xf];
    }
}

}  // namespace

std::vector<uint8_t> SimCard::iccid_bytes(std::string_view digits) { return swapped_bcd(digits); }

std::vector<uint8_t> SimCard::imsi_bytes(std::string_view digits)
{
    // TS 31.102 4.2.2: the length, then the first digit over the identity
    // type (IMSI, 001) and its parity bit (1: an odd count of digits), then
    // the other digits as swapped-nibble BCD
    std::vector<uint8_t> b;
    if (digits.empty()) return b;
    const int type = (digits.size() & 1) ? 0x9 : 0x1;
    std::vector<uint8_t> rest = swapped_bcd(digits.substr(1));
    b.push_back(static_cast<uint8_t>(1 + rest.size()));
    b.push_back(static_cast<uint8_t>(digit(digits[0]) << 4 | type));
    b.insert(b.end(), rest.begin(), rest.end());
    return b;
}

std::vector<uint8_t> SimCard::dialling_record(std::string_view number, size_t alpha_len)
{
    std::vector<uint8_t> r(alpha_len, 0xff);
    const bool international = !number.empty() && number[0] == '+';
    std::string_view digits = international ? number.substr(1) : number;
    std::vector<uint8_t> bcd = swapped_bcd(digits);
    bcd.resize(10, 0xff);
    // TS 31.102 4.4.2.3: the bytes of TON/NPI and number, TON/NPI, the
    // number (10 bytes), capability and extension identifiers (unused)
    r.push_back(static_cast<uint8_t>(1 + (digits.size() + 1) / 2));
    r.push_back(international ? 0x91 : 0x81);
    r.insert(r.end(), bcd.begin(), bcd.end());
    r.push_back(0xff);
    r.push_back(0xff);
    return r;
}

bool SimCard::luhn_valid(std::string_view digits)
{
    if (digits.empty()) return false;
    int sum = 0;
    bool twice = false;
    for (size_t i = digits.size(); i-- > 0;) {
        if (digits[i] < '0' || digits[i] > '9') return false;
        int d = digits[i] - '0';
        if (twice) d = d * 2 > 9 ? d * 2 - 9 : d * 2;
        sum += d;
        twice = !twice;
    }
    return sum % 10 == 0;
}

SimCard::SimCard()
{
    files_.push_back({kEfIccid, Structure::Transparent, 0, iccid_bytes(kIccid)});
    files_.push_back({kEfImsi, Structure::Transparent, 0, imsi_bytes(kImsi)});
    // TS 31.102 4.2.18: normal operation, no ciphering indicator, a 3-digit MNC
    files_.push_back({kEfAd, Structure::Transparent, 0, {0x00, 0x00, 0x00, 0x03}});
    // TS 31.102 4.2.12: display condition 0 (in the home network the
    // name, not the network's), the name in the GSM default alphabet
    // (8-bit, its ASCII letters), padded with FF to 16 bytes
    static_assert(kServiceProvider.size() <= 16);
    std::vector<uint8_t> spn(17, 0xff);
    spn[0] = 0x00;
    std::copy(kServiceProvider.begin(), kServiceProvider.end(), spn.begin() + 1);
    files_.push_back({kEfSpn, Structure::Transparent, 0, std::move(spn)});
    std::vector<uint8_t> msisdn = dialling_record(kMsisdn, kMsisdnAlpha);
    const size_t record_len = msisdn.size();
    files_.push_back({kEfMsisdn, Structure::LinearFixed, record_len, std::move(msisdn)});
}

const SimCard::File* SimCard::find(int id) const
{
    for (const File& f : files_)
        if (f.id == id) return &f;
    return nullptr;
}

std::string SimCard::io(int command, int file_id, int p1, int p2, int p3) const
{
    if (command == kStatus) return std::string(kOk);
    const bool known = command == kReadBinary || command == kReadRecord || command == kGetResponse ||
                       command == kUpdateBinary || command == kUpdateRecord;
    if (!known) return std::string(kNoInstruction);
    const File* f = find(file_id);
    if (!f) return std::string(kNotFound);
    std::string s;
    switch (command) {
    case kGetResponse: {
        // TS 51.011 9.2.1: RFU, the file's size, its id, an EF, RFU, the
        // access conditions (read always, the rest the administrator's),
        // not invalidated, 2 bytes follow: the structure, the record length
        const size_t size = f->bytes.size();
        const uint8_t r[15] = {0x00,
                               0x00,
                               static_cast<uint8_t>(size >> 8),
                               static_cast<uint8_t>(size),
                               static_cast<uint8_t>(f->id >> 8),
                               static_cast<uint8_t>(f->id),
                               0x04,
                               0x00,
                               0x0a,
                               0xff,
                               0xaa,
                               0x01,
                               0x02,
                               static_cast<uint8_t>(f->structure),
                               static_cast<uint8_t>(f->record_len)};
        s = std::string(kOk) + ",";
        append_hex(s, r, sizeof(r));
        return s;
    }
    case kReadBinary: {
        if (f->structure != Structure::Transparent) return std::string(kWrongStructure);
        const size_t offset = static_cast<size_t>(p1) << 8 | static_cast<size_t>(p2);
        if (p1 < 0 || p2 < 0 || p1 > 0x7f || p2 > 0xff || offset >= f->bytes.size())
            return std::string(kWrongOffset);
        size_t n = f->bytes.size() - offset;
        if (p3 > 0) n = std::min(n, static_cast<size_t>(p3));
        s = std::string(kOk) + ",";
        append_hex(s, f->bytes.data() + offset, n);
        return s;
    }
    case kReadRecord: {
        if (f->structure != Structure::LinearFixed) return std::string(kWrongStructure);
        if (p2 != 4) return std::string(kBadP1P2);
        const size_t count = f->bytes.size() / f->record_len;
        if (p1 < 1 || static_cast<size_t>(p1) > count) return std::string(kNoRecord);
        s = std::string(kOk) + ",";
        append_hex(s, f->bytes.data() + (static_cast<size_t>(p1) - 1) * f->record_len, f->record_len);
        return s;
    }
    default:
        return std::string(kReadOnly);
    }
}

}  // namespace van::devices::modem
