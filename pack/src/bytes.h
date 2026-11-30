// SPDX-License-Identifier: GPL-2.0-or-later
//
// Byte buffers and fixed-endian stores and loads shared by pack/'s writers
// and readers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace van::pack {

using Bytes = std::vector<std::uint8_t>;

inline void put_u8(Bytes &b, std::uint8_t v) { b.push_back(v); }

inline void put_le16(Bytes &b, std::uint16_t v)
{
    b.push_back(std::uint8_t(v));
    b.push_back(std::uint8_t(v >> 8));
}

inline void put_le32(Bytes &b, std::uint32_t v)
{
    for (int i = 0; i < 4; i++)
        b.push_back(std::uint8_t(v >> (8 * i)));
}

inline void put_le64(Bytes &b, std::uint64_t v)
{
    for (int i = 0; i < 8; i++)
        b.push_back(std::uint8_t(v >> (8 * i)));
}

inline void put_be32(Bytes &b, std::uint32_t v)
{
    for (int i = 3; i >= 0; i--)
        b.push_back(std::uint8_t(v >> (8 * i)));
}

inline void put_be64(Bytes &b, std::uint64_t v)
{
    for (int i = 7; i >= 0; i--)
        b.push_back(std::uint8_t(v >> (8 * i)));
}

inline void put_bytes(Bytes &b, const void *data, std::size_t len)
{
    const auto *p = static_cast<const std::uint8_t *>(data);
    b.insert(b.end(), p, p + len);
}

inline void put_bytes(Bytes &b, const Bytes &more) { b.insert(b.end(), more.begin(), more.end()); }

inline void put_str(Bytes &b, std::string_view s) { put_bytes(b, s.data(), s.size()); }

// a NUL-terminated string
inline void put_cstr(Bytes &b, std::string_view s)
{
    put_str(b, s);
    b.push_back(0);
}

inline void pad_to(Bytes &b, std::size_t align)
{
    while (b.size() % align)
        b.push_back(0);
}

inline void set_le32(std::uint8_t *p, std::uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = std::uint8_t(v >> (8 * i));
}

inline void set_le64(std::uint8_t *p, std::uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = std::uint8_t(v >> (8 * i));
}

inline void set_be32(std::uint8_t *p, std::uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = std::uint8_t(v >> (8 * (3 - i)));
}

inline std::uint32_t get_le32(const std::uint8_t *p)
{
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 |
           std::uint32_t(p[3]) << 24;
}

inline std::uint64_t get_le64(const std::uint8_t *p)
{
    return std::uint64_t(get_le32(p)) | std::uint64_t(get_le32(p + 4)) << 32;
}

inline std::uint32_t get_be32(const std::uint8_t *p)
{
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 |
           std::uint32_t(p[3]);
}

inline std::uint64_t get_be64(const std::uint8_t *p)
{
    return std::uint64_t(get_be32(p)) << 32 | std::uint64_t(get_be32(p + 4));
}

inline std::uint64_t align_up(std::uint64_t v, std::uint64_t align) { return (v + align - 1) / align * align; }

// Unsigned LEB128, as the export trie and the function starts use it.
inline void put_uleb(Bytes &b, std::uint64_t v)
{
    do {
        std::uint8_t byte = v & 0x7f;
        v >>= 7;
        if (v)
            byte |= 0x80;
        b.push_back(byte);
    } while (v);
}

inline std::size_t uleb_size(std::uint64_t v)
{
    std::size_t n = 1;
    while (v >>= 7)
        n++;
    return n;
}

std::string to_hex(const std::uint8_t *data, std::size_t len);
inline std::string to_hex(const Bytes &b) { return to_hex(b.data(), b.size()); }

} // namespace van::pack
