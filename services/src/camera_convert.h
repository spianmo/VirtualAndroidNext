// SPDX-License-Identifier: GPL-2.0-or-later
//
// NV21 frames of the host camera to the guest camera HAL's pixel formats,
// ported from the previous VirtualAndroid project's camera_convert.c.
#pragma once

#include <cstddef>
#include <cstdint>

namespace van::services::camera {

constexpr uint32_t fourcc(char a, char b, char c, char d)
{
    return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) | (uint32_t(uint8_t(c)) << 16) |
           (uint32_t(uint8_t(d)) << 24);
}

// V4L2 fourccs the guest HAL uses.
inline constexpr uint32_t kNv12 = fourcc('N', 'V', '1', '2');
inline constexpr uint32_t kNv21 = fourcc('N', 'V', '2', '1');
inline constexpr uint32_t kYuv420 = fourcc('Y', 'U', '1', '2');  // I420
inline constexpr uint32_t kYvu420 = fourcc('Y', 'V', '1', '2');  // YV12
inline constexpr uint32_t kRgb32 = fourcc('R', 'G', 'B', '4');   // bytes R G B A

bool format_supported(uint32_t format);
// Bytes of a tightly packed frame, 0 for an unsupported format.
size_t frame_size(uint32_t format, int width, int height);
// src: NV21, full range (JFIF), width x height (even dimensions); dst:
// frame_size() bytes.
void convert_nv21(const uint8_t* src, int width, int height, uint32_t format, uint8_t* dst);
// Black in full range: Y 0, U and V 128
void fill_black_nv21(uint8_t* dst, int width, int height);
// Nearest-neighbour scaling of an NV21 frame (even dimensions).
void scale_nv21(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh);

}  // namespace van::services::camera
