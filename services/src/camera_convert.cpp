// SPDX-License-Identifier: GPL-2.0-or-later
//
// NV21 -> guest camera pixel formats, from the previous VirtualAndroid
// project's camera_convert.c.
#include "camera_convert.h"

#include <cstring>

namespace van::services::camera {

bool format_supported(uint32_t format)
{
    switch (format) {
    case kNv12:
    case kNv21:
    case kYuv420:
    case kYvu420:
    case kRgb32:
        return true;
    default:
        return false;
    }
}

size_t frame_size(uint32_t format, int width, int height)
{
    if (width <= 0 || height <= 0) return 0;
    const size_t px = size_t(width) * size_t(height);
    switch (format) {
    case kNv12:
    case kNv21:
    case kYuv420:
    case kYvu420:
        return px * 3 / 2;
    case kRgb32:
        return px * 4;
    default:
        return 0;
    }
}

void fill_black_nv21(uint8_t* dst, int width, int height)
{
    const size_t px = size_t(width) * size_t(height);
    std::memset(dst, 16, px);
    std::memset(dst + px, 128, px / 2);
}

namespace {

uint8_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : uint8_t(v); }

}  // namespace

void convert_nv21(const uint8_t* src, int width, int height, uint32_t format, uint8_t* dst)
{
    const size_t px = size_t(width) * size_t(height);
    const uint8_t* y = src;
    const uint8_t* vu = src + px;  // V U V U ...
    const size_t chroma = (size_t(width) / 2) * (size_t(height) / 2);

    switch (format) {
    case kNv21:
        std::memcpy(dst, src, px * 3 / 2);
        return;
    case kNv12:
        std::memcpy(dst, y, px);
        for (size_t i = 0; i < chroma; i++) {
            dst[px + 2 * i] = vu[2 * i + 1];
            dst[px + 2 * i + 1] = vu[2 * i];
        }
        return;
    case kYuv420:
    case kYvu420: {
        uint8_t* u = dst + px;
        uint8_t* v = dst + px + chroma;
        if (format == kYvu420) {
            v = dst + px;
            u = dst + px + chroma;
        }
        std::memcpy(dst, y, px);
        for (size_t i = 0; i < chroma; i++) {
            v[i] = vu[2 * i];
            u[i] = vu[2 * i + 1];
        }
        return;
    }
    case kRgb32:
        // BT.601 limited range.
        for (int row = 0; row < height; row++) {
            const uint8_t* yr = y + size_t(row) * size_t(width);
            const uint8_t* vur = vu + size_t(row / 2) * size_t(width);
            uint8_t* out = dst + size_t(row) * size_t(width) * 4;
            for (int col = 0; col < width; col++) {
                const int c = (yr[col] - 16) * 298;
                const int vv = vur[col & ~1] - 128;
                const int uu = vur[(col & ~1) + 1] - 128;
                out[0] = clamp8((c + 409 * vv + 128) >> 8);
                out[1] = clamp8((c - 100 * uu - 208 * vv + 128) >> 8);
                out[2] = clamp8((c + 516 * uu + 128) >> 8);
                out[3] = 0xff;
                out += 4;
            }
        }
        return;
    default:
        return;
    }
}

void scale_nv21(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh)
{
    if (sw == dw && sh == dh) {
        std::memcpy(dst, src, size_t(sw) * size_t(sh) * 3 / 2);
        return;
    }
    for (int row = 0; row < dh; row++) {
        const int sr = int(int64_t(row) * sh / dh);
        for (int col = 0; col < dw; col++) {
            dst[size_t(row) * size_t(dw) + size_t(col)] = src[size_t(sr) * size_t(sw) + size_t(int64_t(col) * sw / dw)];
        }
    }
    const uint8_t* svu = src + size_t(sw) * size_t(sh);
    uint8_t* dvu = dst + size_t(dw) * size_t(dh);
    for (int row = 0; row < dh / 2; row++) {
        const int sr = int(int64_t(row) * (sh / 2) / (dh / 2));
        for (int col = 0; col < dw / 2; col++) {
            const int sc = int(int64_t(col) * (sw / 2) / (dw / 2));
            dvu[size_t(row) * size_t(dw) + 2 * size_t(col)] = svu[size_t(sr) * size_t(sw) + 2 * size_t(sc)];
            dvu[size_t(row) * size_t(dw) + 2 * size_t(col) + 1] = svu[size_t(sr) * size_t(sw) + 2 * size_t(sc) + 1];
        }
    }
}

}  // namespace van::services::camera
