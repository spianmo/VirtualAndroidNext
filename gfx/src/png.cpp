// SPDX-License-Identifier: GPL-2.0-or-later
//
// van_gfx_write_png(): RGBA8 PNG with an uncompressed (stored) zlib stream,
// so screenshots need no compression library.
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "van/gfx/van_gfx.h"

namespace {

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len)
{
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < len; i++) crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

void put_be32(std::vector<uint8_t>& out, uint32_t v)
{
    const uint8_t b[4] = {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16),
                          static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    out.insert(out.end(), b, b + 4);
}

void put_chunk(std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& data)
{
    put_be32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put_be32(out, crc32_update(0, out.data() + start, out.size() - start));
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int van_gfx_write_png(
    const char* path, const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride)
{
    if (!path || !rgba || !width || !height || stride < width * 4) return -1;
    const size_t row = size_t{width} * 4 + 1;
    const size_t raw_size = row * height;
    if (raw_size > (size_t{1} << 31)) return -1;

    // zlib: header, stored deflate blocks of at most 65535 bytes, Adler-32.
    std::vector<uint8_t> z = {0x78, 0x01};
    z.reserve(raw_size + raw_size / 65535 * 5 + 16);
    uint32_t a = 1, b = 0;
    size_t block_left = 0;
    size_t remaining = raw_size;
    auto emit = [&](uint8_t byte) {
        if (block_left == 0) {
            const size_t n = remaining < 65535 ? remaining : 65535;
            z.push_back(n == remaining ? 1 : 0);  // BFINAL, BTYPE = stored
            z.push_back(static_cast<uint8_t>(n));
            z.push_back(static_cast<uint8_t>(n >> 8));
            z.push_back(static_cast<uint8_t>(~n));
            z.push_back(static_cast<uint8_t>(~n >> 8));
            block_left = n;
        }
        z.push_back(byte);
        block_left--;
        remaining--;
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    };
    for (uint32_t y = 0; y < height; y++) {
        emit(0);  // filter: none
        const uint8_t* src = rgba + size_t{y} * stride;
        for (size_t x = 0; x < size_t{width} * 4; x++) emit(src[x]);
    }
    put_be32(z, (b << 16) | a);

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    std::vector<uint8_t> ihdr;
    put_be32(ihdr, width);
    put_be32(ihdr, height);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA, deflate, no filter set, no interlace
    put_chunk(png, "IHDR", ihdr);
    put_chunk(png, "IDAT", z);
    put_chunk(png, "IEND", {});

    FILE* f = std::fopen(path, "wb");
    if (!f) return -1;
    const bool ok = std::fwrite(png.data(), 1, png.size(), f) == png.size();
    return (std::fclose(f) == 0 && ok) ? 0 : -1;
}
