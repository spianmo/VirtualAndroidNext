// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/images/hash.hpp"

#include <algorithm>
#include <cstring>

#include <zlib.h>

namespace van::images {

namespace {

inline std::uint32_t rol(std::uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

inline std::uint32_t load_be32(const std::uint8_t *p)
{
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
           (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}

struct Crc32cTable {
    std::uint32_t t[8][256];
    Crc32cTable()
    {
        for (std::uint32_t i = 0; i < 256; i++) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
            t[0][i] = c;
        }
        for (std::uint32_t i = 0; i < 256; i++)
            for (int s = 1; s < 8; s++)
                t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xff];
    }
};

const Crc32cTable &crc32c_table()
{
    static const Crc32cTable table;
    return table;
}

} // namespace

Sha1::Sha1()
{
    h_[0] = 0x67452301u;
    h_[1] = 0xEFCDAB89u;
    h_[2] = 0x98BADCFEu;
    h_[3] = 0x10325476u;
    h_[4] = 0xC3D2E1F0u;
}

void Sha1::block(const std::uint8_t *p)
{
    std::uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = load_be32(p + 4 * i);
    for (int i = 16; i < 80; i++)
        w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    std::uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];
    for (int i = 0; i < 80; i++) {
        std::uint32_t f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        std::uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol(b, 30);
        b = a;
        a = t;
    }
    h_[0] += a;
    h_[1] += b;
    h_[2] += c;
    h_[3] += d;
    h_[4] += e;
}

void Sha1::update(const void *data, std::size_t len)
{
    const auto *p = static_cast<const std::uint8_t *>(data);
    length_ += len;
    if (used_) {
        std::size_t n = std::min(len, sizeof buf_ - used_);
        std::memcpy(buf_ + used_, p, n);
        used_ += n;
        p += n;
        len -= n;
        if (used_ < sizeof buf_)
            return;
        block(buf_);
        used_ = 0;
    }
    while (len >= 64) {
        block(p);
        p += 64;
        len -= 64;
    }
    if (len) {
        std::memcpy(buf_, p, len);
        used_ = len;
    }
}

std::array<std::uint8_t, 20> Sha1::digest()
{
    std::uint64_t bits = length_ * 8;
    std::uint8_t pad = 0x80;
    update(&pad, 1);
    std::uint8_t zero = 0;
    while (used_ != 56)
        update(&zero, 1);
    std::uint8_t len_be[8];
    for (int i = 0; i < 8; i++)
        len_be[i] = std::uint8_t(bits >> (56 - 8 * i));
    update(len_be, 8);
    std::array<std::uint8_t, 20> out{};
    for (int i = 0; i < 5; i++) {
        out[4 * i] = std::uint8_t(h_[i] >> 24);
        out[4 * i + 1] = std::uint8_t(h_[i] >> 16);
        out[4 * i + 2] = std::uint8_t(h_[i] >> 8);
        out[4 * i + 3] = std::uint8_t(h_[i]);
    }
    *this = Sha1();
    return out;
}

std::string Sha1::hex_digest()
{
    auto d = digest();
    return to_hex(d.data(), d.size());
}

std::string sha1_hex(std::string_view data)
{
    Sha1 s;
    s.update(data);
    return s.hex_digest();
}

std::uint32_t crc32c(std::uint32_t crc, const void *data, std::size_t len)
{
    const auto &t = crc32c_table().t;
    const auto *p = static_cast<const std::uint8_t *>(data);
    while (len >= 8) {
        std::uint32_t lo = crc ^ (std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 |
                                  std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24);
        crc = t[7][lo & 0xff] ^ t[6][(lo >> 8) & 0xff] ^ t[5][(lo >> 16) & 0xff] ^
              t[4][lo >> 24] ^ t[3][p[4]] ^ t[2][p[5]] ^ t[1][p[6]] ^ t[0][p[7]];
        p += 8;
        len -= 8;
    }
    while (len--)
        crc = (crc >> 8) ^ t[0][(crc ^ *p++) & 0xff];
    return crc;
}

std::uint32_t crc32_ieee(std::uint32_t crc, const void *data, std::size_t len)
{
    const auto *p = static_cast<const Bytef *>(data);
    uLong c = crc;
    while (len) {
        uInt n = len > (1u << 30) ? (1u << 30) : uInt(len);
        c = ::crc32(c, p, n);
        p += n;
        len -= n;
    }
    return std::uint32_t(c);
}

std::string to_hex(const std::uint8_t *p, std::size_t n)
{
    static const char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (std::size_t i = 0; i < n; i++) {
        s.push_back(digits[p[i] >> 4]);
        s.push_back(digits[p[i] & 15]);
    }
    return s;
}

} // namespace van::images
