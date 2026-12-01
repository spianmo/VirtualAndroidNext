// SPDX-License-Identifier: GPL-2.0-or-later
//
// ASN.1 BER/DER as ITU-T X.690 defines it: 8.1 (identifier and length
// octets, the indefinite form), 8.3 (INTEGER), 8.7 (OCTET STRING), 8.19
// (OBJECT IDENTIFIER), 10 and 11 (DER's restrictions: definite lengths, SET OF
// sorted), 11.7 and 11.8 (the time types' forms).
#include "der.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>

namespace van::pack::der {

namespace {

void put_length(Bytes &b, std::size_t len)
{
    if (len < 0x80) {
        b.push_back(std::uint8_t(len));
        return;
    }
    std::uint8_t tmp[8];
    int n = 0;
    while (len) {
        tmp[n++] = std::uint8_t(len);
        len >>= 8;
    }
    b.push_back(std::uint8_t(0x80 | n));
    while (n)
        b.push_back(tmp[--n]);
}

} // namespace

Bytes tlv(std::uint8_t tag, const void *value, std::size_t len)
{
    Bytes b;
    b.reserve(len + 6);
    b.push_back(tag);
    put_length(b, len);
    put_bytes(b, value, len);
    return b;
}

Bytes tlv(std::uint8_t tag, const Bytes &value) { return tlv(tag, value.data(), value.size()); }

Bytes seq(std::initializer_list<Bytes> items)
{
    Bytes body;
    for (const Bytes &i : items)
        put_bytes(body, i);
    return tlv(SEQUENCE, body);
}

Bytes set_of(std::vector<Bytes> items)
{
    // X.690 11.6: the encodings in ascending order, as octet strings with the
    // shorter one padded with zeros at its end
    std::sort(items.begin(), items.end(), [](const Bytes &a, const Bytes &b) {
        std::size_t n = std::max(a.size(), b.size());
        for (std::size_t i = 0; i < n; i++) {
            std::uint8_t x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
            if (x != y)
                return x < y;
        }
        return false;
    });
    Bytes body;
    for (const Bytes &i : items)
        put_bytes(body, i);
    return tlv(SET, body);
}

Bytes oid(std::string_view dotted)
{
    std::vector<std::uint64_t> arcs;
    std::size_t pos = 0;
    while (pos <= dotted.size()) {
        std::size_t dot = dotted.find('.', pos);
        if (dot == std::string_view::npos)
            dot = dotted.size();
        std::uint64_t v = 0;
        std::from_chars(dotted.data() + pos, dotted.data() + dot, v);
        arcs.push_back(v);
        pos = dot + 1;
    }
    Bytes body;
    auto put_arc = [&](std::uint64_t v) {
        std::uint8_t tmp[10];
        int n = 0;
        do {
            tmp[n++] = std::uint8_t(v & 0x7f);
            v >>= 7;
        } while (v);
        while (n > 1)
            body.push_back(tmp[--n] | 0x80);
        body.push_back(tmp[0]);
    };
    put_arc(arcs.size() >= 2 ? arcs[0] * 40 + arcs[1] : 0);
    for (std::size_t i = 2; i < arcs.size(); i++)
        put_arc(arcs[i]);
    return tlv(OID, body);
}

Bytes integer_bytes(const Bytes &magnitude)
{
    std::size_t i = 0;
    while (i + 1 < magnitude.size() && magnitude[i] == 0)
        i++;
    Bytes body;
    if (magnitude.empty() || (magnitude[i] & 0x80))
        body.push_back(0);
    body.insert(body.end(), magnitude.begin() + std::ptrdiff_t(i), magnitude.end());
    return tlv(INTEGER, body);
}

Bytes integer_u64(std::uint64_t v)
{
    Bytes mag;
    for (int i = 7; i >= 0; i--)
        mag.push_back(std::uint8_t(v >> (8 * i)));
    return integer_bytes(mag);
}

Bytes null() { return Bytes{NULL_, 0}; }
Bytes octets(const Bytes &b) { return tlv(OCTET_STRING, b); }
Bytes octets(std::string_view s) { return tlv(OCTET_STRING, s.data(), s.size()); }
Bytes utf8(std::string_view s) { return tlv(UTF8_STRING, s.data(), s.size()); }
Bytes printable(std::string_view s) { return tlv(PRINTABLE_STRING, s.data(), s.size()); }

Bytes context(std::uint8_t number, const Bytes &value, bool constructed)
{
    return tlv(std::uint8_t(0x80 | (constructed ? 0x20 : 0) | number), value);
}

// Days from 1970-01-01 of a proleptic Gregorian date (the civil-days algorithm:
// eras of 400 years, the year starting on 1 March).
std::int64_t unix_from_civil(int year, int month, int day, int hour, int minute, int second)
{
    std::int64_t y = year - (month <= 2 ? 1 : 0);
    std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    std::int64_t yoe = y - era * 400;
    std::int64_t mp = (month + 9) % 12;
    std::int64_t doy = (153 * mp + 2) / 5 + day - 1;
    std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    std::int64_t days = era * 146097 + doe - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

void civil_from_unix(std::int64_t t, int &year, int &month, int &day, int &hour, int &minute, int &second)
{
    std::int64_t days = t / 86400, rem = t % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    hour = int(rem / 3600);
    minute = int(rem / 60 % 60);
    second = int(rem % 60);
    std::int64_t z = days + 719468;
    std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    std::int64_t doe = z - era * 146097;
    std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    std::int64_t mp = (5 * doy + 2) / 153;
    day = int(doy - (153 * mp + 2) / 5 + 1);
    month = int(mp < 10 ? mp + 3 : mp - 9);
    year = int(yoe + era * 400 + (month <= 2 ? 1 : 0));
}

Bytes time(std::int64_t unix_seconds)
{
    int y, mo, d, h, mi, s;
    civil_from_unix(unix_seconds, y, mo, d, h, mi, s);
    char buf[32];
    if (y >= 1950 && y < 2050) {
        std::snprintf(buf, sizeof buf, "%02d%02d%02d%02d%02d%02dZ", y % 100, mo, d, h, mi, s);
        return tlv(UTC_TIME, buf, std::strlen(buf));
    }
    std::snprintf(buf, sizeof buf, "%04d%02d%02d%02d%02d%02dZ", y, mo, d, h, mi, s);
    return tlv(GENERALIZED_TIME, buf, std::strlen(buf));
}

// ---- reader ------------------------------------------------------------------------

bool Reader::fail(const char *what)
{
    error_ = what;
    p_ = end_;
    return false;
}

namespace {

// The length of the content of an indefinite-length element starting at
// `value`: up to its end-of-contents octets (nested elements skipped).
bool indefinite_extent(const std::uint8_t *value, const std::uint8_t *end, std::size_t &content,
                       std::size_t &total, int depth);

bool element_extent(const std::uint8_t *p, const std::uint8_t *end, std::size_t &header, std::size_t &content,
                    bool &indefinite, int depth)
{
    if (end - p < 2 || depth > 32)
        return false;
    if ((p[0] & 0x1f) == 0x1f)
        return false;   // high tag numbers are not used here
    std::size_t off = 1;
    std::uint8_t l = p[off++];
    indefinite = false;
    if (l < 0x80) {
        content = l;
    } else if (l == 0x80) {
        if (!(p[0] & 0x20))
            return false;
        indefinite = true;
        std::size_t total = 0;
        if (!indefinite_extent(p + off, end, content, total, depth + 1))
            return false;
        header = off;
        return true;
    } else {
        int n = l & 0x7f;
        if (n > 8 || std::size_t(end - p) < off + std::size_t(n))
            return false;
        content = 0;
        for (int i = 0; i < n; i++)
            content = content << 8 | p[off++];
    }
    header = off;
    return content <= std::size_t(end - p) - off;
}

bool indefinite_extent(const std::uint8_t *value, const std::uint8_t *end, std::size_t &content,
                       std::size_t &total, int depth)
{
    const std::uint8_t *q = value;
    while (true) {
        if (end - q < 2)
            return false;
        if (q[0] == 0 && q[1] == 0) {
            content = std::size_t(q - value);
            total = content + 2;
            return true;
        }
        std::size_t h = 0, c = 0;
        bool ind = false;
        if (!element_extent(q, end, h, c, ind, depth))
            return false;
        q += h + c + (ind ? 2 : 0);
    }
}

} // namespace

bool Reader::next(Element &out)
{
    if (p_ >= end_)
        return fail("unexpected end of data");
    std::size_t header = 0, content = 0;
    bool indefinite = false;
    if (!element_extent(p_, end_, header, content, indefinite, 0))
        return fail("malformed ASN.1 element");
    out.tag = p_[0];
    out.start = p_;
    out.value = p_ + header;
    out.length = content;
    out.size = header + content + (indefinite ? 2 : 0);
    p_ += out.size;
    return true;
}

bool Reader::expect(std::uint8_t tag, Element &out)
{
    if (!next(out))
        return false;
    if (out.tag != tag) {
        char msg[64];
        std::snprintf(msg, sizeof msg, "ASN.1 tag 0x%02x where 0x%02x was expected", out.tag, tag);
        error_ = msg;
        p_ = end_;
        return false;
    }
    return true;
}

bool Reader::optional(std::uint8_t tag, Element &out)
{
    if (p_ >= end_ || p_[0] != tag)
        return false;
    return next(out);
}

bool octet_string(const Element &e, Bytes &out)
{
    if (e.tag == OCTET_STRING) {
        out.insert(out.end(), e.value, e.value + e.length);
        return true;
    }
    if (e.tag != (OCTET_STRING | 0x20))
        return false;
    Reader r(e);
    while (!r.at_end()) {
        Element part;
        if (!r.next(part) || !octet_string(part, out))
            return false;
    }
    return true;
}

std::string oid_to_string(const Element &e)
{
    std::string s;
    std::uint64_t v = 0;
    bool first = true;
    for (std::size_t i = 0; i < e.length; i++) {
        v = v << 7 | (e.value[i] & 0x7f);
        if (e.value[i] & 0x80)
            continue;
        if (first) {
            std::uint64_t a = v < 80 ? v / 40 : 2;
            s = std::to_string(a) + "." + std::to_string(v - a * 40);
            first = false;
        } else {
            s += "." + std::to_string(v);
        }
        v = 0;
    }
    return s;
}

std::optional<std::int64_t> parse_time(const Element &e)
{
    std::string_view s(reinterpret_cast<const char *>(e.value), e.length);
    auto num = [&](std::size_t pos, std::size_t n) -> int {
        int v = 0;
        for (std::size_t i = 0; i < n; i++) {
            char c = s[pos + i];
            if (c < '0' || c > '9')
                return -1;
            v = v * 10 + (c - '0');
        }
        return v;
    };
    int year;
    std::size_t pos;
    if (e.tag == UTC_TIME) {
        if (s.size() != 13 || s[12] != 'Z')
            return std::nullopt;
        year = num(0, 2);
        if (year < 0)
            return std::nullopt;
        year += year < 50 ? 2000 : 1900;
        pos = 2;
    } else if (e.tag == GENERALIZED_TIME) {
        if (s.size() != 15 || s[14] != 'Z')
            return std::nullopt;
        year = num(0, 4);
        pos = 4;
    } else {
        return std::nullopt;
    }
    int mo = num(pos, 2), d = num(pos + 2, 2), h = num(pos + 4, 2), mi = num(pos + 6, 2), sec = num(pos + 8, 2);
    if (year < 0 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || sec < 0 ||
        sec > 60)
        return std::nullopt;
    return unix_from_civil(year, mo, d, h, mi, sec);
}

std::optional<std::string> parse_string(const Element &e)
{
    switch (e.tag) {
    case UTF8_STRING:
    case PRINTABLE_STRING:
    case IA5_STRING:
    case T61_STRING:
        return std::string(reinterpret_cast<const char *>(e.value), e.length);
    case BMP_STRING: {
        std::string out;
        for (std::size_t i = 0; i + 1 < e.length; i += 2) {
            unsigned c = unsigned(e.value[i]) << 8 | e.value[i + 1];
            if (c < 0x80) {
                out.push_back(char(c));
            } else if (c < 0x800) {
                out.push_back(char(0xc0 | c >> 6));
                out.push_back(char(0x80 | (c & 0x3f)));
            } else {
                out.push_back(char(0xe0 | c >> 12));
                out.push_back(char(0x80 | (c >> 6 & 0x3f)));
                out.push_back(char(0x80 | (c & 0x3f)));
            }
        }
        return out;
    }
    default:
        return std::nullopt;
    }
}

} // namespace van::pack::der
