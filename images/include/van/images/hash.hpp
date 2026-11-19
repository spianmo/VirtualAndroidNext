// SPDX-License-Identifier: GPL-2.0-or-later
//
// SHA-1 (FIPS 180-4; the SDK index publishes only SHA-1 checksums), CRC32C
// (Castagnoli; ext4 metadata_csum) and CRC32 (IEEE; zip entries).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace van::images {

class Sha1 {
public:
    Sha1();
    void update(const void *data, std::size_t len);
    void update(std::string_view s) { update(s.data(), s.size()); }
    std::array<std::uint8_t, 20> digest();   // finishes; the object is then reset
    std::string hex_digest();                 // lower-case hex

private:
    void block(const std::uint8_t *p);
    std::uint32_t h_[5];
    std::uint64_t length_ = 0;
    std::uint8_t buf_[64];
    std::size_t used_ = 0;
};

std::string sha1_hex(std::string_view data);

// Raw CRC32C update without pre- or post-inversion: the convention of the
// Linux kernel's crc32c() and of ext4 (seed with ~0 where ext4 does).
std::uint32_t crc32c(std::uint32_t crc, const void *data, std::size_t len);

// Standard CRC-32 (zip, gzip): crc32_ieee(0, data, len) for a fresh sum.
std::uint32_t crc32_ieee(std::uint32_t crc, const void *data, std::size_t len);

std::string to_hex(const std::uint8_t *p, std::size_t n);

} // namespace van::images
