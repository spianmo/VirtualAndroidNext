// SPDX-License-Identifier: GPL-2.0-or-later
//
// ASN.1 encoding (ITU-T X.690): a DER writer and a reader that also takes the
// BER forms CMS producers use (indefinite lengths, constructed strings), for
// certificates, CMS SignedData and provisioning profiles.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "bytes.h"

namespace van::pack::der {

// Tags (class and constructed bits included) the code signature uses.
enum : std::uint8_t {
    BOOLEAN = 0x01,
    INTEGER = 0x02,
    BIT_STRING = 0x03,
    OCTET_STRING = 0x04,
    NULL_ = 0x05,
    OID = 0x06,
    UTF8_STRING = 0x0c,
    PRINTABLE_STRING = 0x13,
    T61_STRING = 0x14,
    IA5_STRING = 0x16,
    UTC_TIME = 0x17,
    GENERALIZED_TIME = 0x18,
    BMP_STRING = 0x1e,
    SEQUENCE = 0x30,
    SET = 0x31,
    CONTEXT_0 = 0xa0,   // [0] constructed
    CONTEXT_1 = 0xa1,
    CONTEXT_3 = 0xa3,
};

// ---- writer ------------------------------------------------------------------------

Bytes tlv(std::uint8_t tag, const Bytes &value);
Bytes tlv(std::uint8_t tag, const void *value, std::size_t len);
Bytes seq(std::initializer_list<Bytes> items);
// a SET OF in DER order (the encodings sorted, X.690 11.6)
Bytes set_of(std::vector<Bytes> items);
Bytes oid(std::string_view dotted);
Bytes integer_u64(std::uint64_t v);
// an INTEGER from big-endian magnitude bytes (a leading zero added when the
// top bit is set, redundant leading zeros dropped)
Bytes integer_bytes(const Bytes &magnitude);
Bytes null();
Bytes octets(const Bytes &b);
Bytes octets(std::string_view s);
Bytes utf8(std::string_view s);
Bytes printable(std::string_view s);
// UTCTime "YYMMDDhhmmssZ" for 1950..2049, else GeneralizedTime (RFC 5280 4.1.2.5)
Bytes time(std::int64_t unix_seconds);
Bytes context(std::uint8_t number, const Bytes &value, bool constructed = true);

// ---- reader ------------------------------------------------------------------------

struct Element {
    std::uint8_t tag = 0;
    const std::uint8_t *start = nullptr;   // the whole encoding (tag first)
    std::size_t size = 0;                  // of the whole encoding
    const std::uint8_t *value = nullptr;   // content octets
    std::size_t length = 0;                // of the content (for an indefinite
                                           // length: up to the end-of-contents)
    bool constructed() const { return tag & 0x20; }
    Bytes encoding() const { return Bytes(start, start + size); }
    Bytes content() const { return Bytes(value, value + length); }
};

class Reader {
public:
    Reader() = default;
    Reader(const std::uint8_t *data, std::size_t len) : p_(data), end_(data + len) {}
    explicit Reader(const Element &e) : p_(e.value), end_(e.value + e.length) {}

    bool at_end() const { return p_ >= end_; }
    // the next element; false (and error() set) on malformed input
    bool next(Element &out);
    // the next element if its tag is `tag`
    bool expect(std::uint8_t tag, Element &out);
    // the next element if its tag is `tag`, else nothing consumed
    bool optional(std::uint8_t tag, Element &out);
    const std::string &error() const { return error_; }

private:
    bool fail(const char *what);
    const std::uint8_t *p_ = nullptr;
    const std::uint8_t *end_ = nullptr;
    std::string error_;
};

// Content of an OCTET STRING, primitive or constructed (BER segments joined).
bool octet_string(const Element &e, Bytes &out);
std::string oid_to_string(const Element &e);
// a time element (UTCTime or GeneralizedTime) as Unix seconds
std::optional<std::int64_t> parse_time(const Element &e);
// a string element (UTF8String, PrintableString, IA5String, T61String) as UTF-8
std::optional<std::string> parse_string(const Element &e);

// Unix seconds from a civil date and time in UTC
std::int64_t unix_from_civil(int year, int month, int day, int hour, int minute, int second);
void civil_from_unix(std::int64_t t, int &year, int &month, int &day, int &hour, int &minute, int &second);

} // namespace van::pack::der
