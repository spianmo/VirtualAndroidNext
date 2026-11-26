// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the host media codecs read of H.264 (ITU-T H.264) and HEVC (ITU-T
// H.265) bitstreams: NAL units of an Annex B access unit, and of a
// sequence parameter set the picture size, the reorder depth and the
// colour. Bounded reads only: a short or broken unit fails.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "van/services/media_codecs.h"

namespace van::services::media {

struct Nal {
    const uint8_t* data = nullptr;  // from the NAL header, start code removed
    size_t size = 0;
};

// The NAL units of an Annex B buffer (3- or 4-byte start codes); empty
// when it has no start code.
std::vector<Nal> split_annex_b(const uint8_t* data, size_t size);

namespace h264 {
inline constexpr int kSliceNonIdr = 1;
inline constexpr int kSliceIdr = 5;
inline constexpr int kSps = 7;
inline constexpr int kPps = 8;
inline int type(const Nal& n) { return n.size ? n.data[0] & 0x1f : -1; }
inline bool vcl(int t) { return t >= 1 && t <= 5; }
}  // namespace h264

namespace hevc {
inline constexpr int kVps = 32;
inline constexpr int kSps = 33;
inline constexpr int kPps = 34;
inline int type(const Nal& n) { return n.size >= 2 ? (n.data[0] >> 1) & 0x3f : -1; }
inline bool vcl(int t) { return t >= 0 && t <= 31; }
inline bool irap(int t) { return t >= 16 && t <= 23; }
}  // namespace hevc

struct SpsInfo {
    uint32_t id = 0;
    uint32_t width = 0;   // after cropping
    uint32_t height = 0;
    uint32_t reorder = 0;  // pictures to hold back for display order
    bool reorder_known = false;  // stated by the stream (else a bound from the level)
    uint32_t bit_depth = 8;
    uint32_t chroma_format = 1;
    ColorAspects color;
};

// The SPS NAL unit with its header; false if it cannot be read.
bool parse_h264_sps(const Nal& sps, SpsInfo& out);
bool parse_hevc_sps(const Nal& sps, SpsInfo& out);
// The id of a PPS (its first field after the header), or -1.
int h264_pps_id(const Nal& pps);
int hevc_pps_id(const Nal& pps);

}  // namespace van::services::media
