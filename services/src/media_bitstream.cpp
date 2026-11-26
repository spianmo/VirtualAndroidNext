// SPDX-License-Identifier: GPL-2.0-or-later
//
// H.264 7.3.2.1.1 / E.1.1 and H.265 7.3.2.2.1 / 7.3.3 field by field, only
// as far as the size, the reorder depth and (H.264) the colour need.
#include "media_bitstream.h"

#include <algorithm>

namespace van::services::media {
namespace {

// Reads the RBSP of a NAL unit (emulation prevention bytes removed).
class Bits {
public:
    Bits(const uint8_t* data, size_t size)
    {
        rbsp_.reserve(size);
        size_t zeros = 0;
        for (size_t i = 0; i < size; i++) {
            if (zeros >= 2 && data[i] == 3) {
                zeros = 0;
                continue;
            }
            zeros = data[i] == 0 ? zeros + 1 : 0;
            rbsp_.push_back(data[i]);
        }
    }

    bool u(unsigned n, uint32_t& v)
    {
        v = 0;
        if (n > 32 || pos_ + n > rbsp_.size() * 8) return fail();
        for (unsigned i = 0; i < n; i++, pos_++) v = v << 1 | ((rbsp_[pos_ / 8] >> (7 - pos_ % 8)) & 1);
        return true;
    }
    bool flag(bool& b)
    {
        uint32_t v = 0;
        if (!u(1, v)) return false;
        b = v;
        return true;
    }
    bool skip(unsigned n)
    {
        if (pos_ + n > rbsp_.size() * 8) return fail();
        pos_ += n;
        return true;
    }
    // ue(v), at most 32 bits of value
    bool ue(uint32_t& v)
    {
        unsigned zeros = 0;
        uint32_t bit = 0;
        while (true) {
            if (!u(1, bit)) return false;
            if (bit) break;
            if (++zeros > 31) return fail();
        }
        uint32_t rest = 0;
        if (!u(zeros, rest)) return false;
        v = static_cast<uint32_t>((uint64_t{1} << zeros) - 1 + rest);
        return true;
    }
    bool se(int32_t& v)
    {
        uint32_t k = 0;
        if (!ue(k)) return false;
        v = (k & 1) ? static_cast<int32_t>((k + 1) / 2) : -static_cast<int32_t>(k / 2);
        return true;
    }
    bool ok() const { return ok_; }

private:
    bool fail()
    {
        ok_ = false;
        return false;
    }
    std::vector<uint8_t> rbsp_;
    size_t pos_ = 0;
    bool ok_ = true;
};

bool skip_scaling_list(Bits& b, int size)
{
    int32_t last = 8, next = 8;
    for (int j = 0; j < size; j++) {
        if (next != 0) {
            int32_t delta = 0;
            if (!b.se(delta)) return false;
            next = (last + delta + 256) % 256;
        }
        last = next == 0 ? last : next;
    }
    return true;
}

bool skip_hrd(Bits& b)
{
    uint32_t cpb = 0, v = 0;
    if (!b.ue(cpb) || cpb > 31 || !b.skip(8)) return false;
    for (uint32_t i = 0; i <= cpb; i++) {
        if (!b.ue(v) || !b.ue(v) || !b.skip(1)) return false;
    }
    return b.skip(20);
}

// H.264 Table A-1: MaxDpbMbs by level_idc (9 and 1b: 396).
uint32_t max_dpb_mbs(uint32_t level, bool set3)
{
    if (level == 9 || (level == 11 && set3)) return 396;
    switch (level) {
    case 10: return 396;
    case 11: return 900;
    case 12: case 13: case 20: return 2376;
    case 21: return 4752;
    case 22: case 30: return 8100;
    case 31: return 18000;
    case 32: return 20480;
    case 40: case 41: return 32768;
    case 42: return 34816;
    case 50: return 110400;
    case 51: case 52: return 184320;
    default: return 696320;
    }
}

}  // namespace

std::vector<Nal> split_annex_b(const uint8_t* data, size_t size)
{
    std::vector<Nal> out;
    size_t i = 0, start = SIZE_MAX;
    while (i + 3 <= size) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            if (start != SIZE_MAX) {
                size_t end = i;
                while (end > start && data[end - 1] == 0) end--;  // a 4-byte code's zero, trailing zeros
                if (end > start) out.push_back(Nal{data + start, end - start});
            }
            i += 3;
            start = i;
            continue;
        }
        i++;
    }
    if (start != SIZE_MAX && start < size) out.push_back(Nal{data + start, size - start});
    return out;
}

bool parse_h264_sps(const Nal& sps, SpsInfo& out)
{
    if (sps.size < 4 || h264::type(sps) != h264::kSps) return false;
    Bits b(sps.data + 1, sps.size - 1);
    uint32_t profile = 0, constraints = 0, level = 0, id = 0;
    if (!b.u(8, profile) || !b.u(8, constraints) || !b.u(8, level) || !b.ue(id) || id > 31) return false;
    SpsInfo s;
    s.id = id;
    uint32_t chroma = 1;
    bool separate = false;
    switch (profile) {
    case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139:
    case 134: case 135: {
        uint32_t depth_luma = 0, depth_chroma = 0;
        bool bypass = false, matrix = false;
        if (!b.ue(chroma) || chroma > 3) return false;
        if (chroma == 3 && !b.flag(separate)) return false;
        if (!b.ue(depth_luma) || !b.ue(depth_chroma) || depth_luma > 6 || !b.flag(bypass) || !b.flag(matrix)) {
            return false;
        }
        s.bit_depth = 8 + depth_luma;
        if (matrix) {
            for (int i = 0; i < (chroma != 3 ? 8 : 12); i++) {
                bool present = false;
                if (!b.flag(present)) return false;
                if (present && !skip_scaling_list(b, i < 6 ? 16 : 64)) return false;
            }
        }
        break;
    }
    default:
        break;
    }
    s.chroma_format = chroma;
    uint32_t v = 0, poc_type = 0;
    if (!b.ue(v) || !b.ue(poc_type) || poc_type > 2) return false;  // log2_max_frame_num_minus4
    if (poc_type == 0) {
        if (!b.ue(v)) return false;
    } else if (poc_type == 1) {
        int32_t sv = 0;
        uint32_t cycle = 0;
        if (!b.skip(1) || !b.se(sv) || !b.se(sv) || !b.ue(cycle) || cycle > 255) return false;
        for (uint32_t i = 0; i < cycle; i++) {
            if (!b.se(sv)) return false;
        }
    }
    uint32_t refs = 0, w_mbs = 0, h_units = 0;
    bool frame_mbs_only = false, cropping = false;
    if (!b.ue(refs) || !b.skip(1) || !b.ue(w_mbs) || !b.ue(h_units) || !b.flag(frame_mbs_only)) return false;
    if (!frame_mbs_only && !b.skip(1)) return false;
    if (!b.skip(1) || !b.flag(cropping)) return false;  // direct_8x8_inference
    if (w_mbs >= 1024 || h_units >= 1024) return false;
    const uint32_t mbs_w = w_mbs + 1, mbs_h = (2 - frame_mbs_only) * (h_units + 1);
    uint32_t width = mbs_w * 16, height = mbs_h * 16;
    if (cropping) {
        uint32_t l = 0, r = 0, t = 0, bo = 0;
        if (!b.ue(l) || !b.ue(r) || !b.ue(t) || !b.ue(bo)) return false;
        const uint32_t array_type = separate ? 0 : chroma;
        const uint32_t cx = array_type == 0 ? 1 : (chroma == 3 ? 1 : 2);
        const uint32_t cy = (array_type == 0 ? 1 : (chroma == 1 ? 2 : 1)) * (2 - frame_mbs_only);
        const uint64_t dx = uint64_t{cx} * (l + r), dy = uint64_t{cy} * (t + bo);
        if (dx >= width || dy >= height) return false;
        width -= static_cast<uint32_t>(dx);
        height -= static_cast<uint32_t>(dy);
    }
    s.width = width;
    s.height = height;
    // No stated depth: none for profiles without B pictures, else what the
    // level's DPB holds (FFmpeg's guess too), at most the guest's output delay.
    const bool set3 = constraints & 0x10;
    const bool intra = set3 && (profile == 44 || profile == 86 || profile == 100 || profile == 110 ||
                                profile == 122 || profile == 244);
    if (profile == 66 || profile == 83 || intra || poc_type == 2) {
        s.reorder = 0;
    } else {
        s.reorder = std::min<uint32_t>(max_dpb_mbs(level, set3) / (mbs_w * mbs_h), 16);
    }
    bool vui = false;
    if (!b.flag(vui)) return false;
    if (vui) {
        bool f = false;
        if (!b.flag(f)) return false;
        if (f) {
            uint32_t idc = 0;
            if (!b.u(8, idc) || (idc == 255 && !b.skip(32))) return false;
        }
        if (!b.flag(f) || (f && !b.skip(1))) return false;  // overscan
        if (!b.flag(f)) return false;                       // video_signal_type
        if (f) {
            bool full = false, desc = false;
            if (!b.skip(3) || !b.flag(full) || !b.flag(desc)) return false;
            s.color.range = full ? 2 : 1;
            if (desc) {
                if (!b.u(8, s.color.primaries) || !b.u(8, s.color.transfer) || !b.u(8, s.color.matrix)) {
                    return false;
                }
            }
        }
        if (!b.flag(f) || (f && (!b.ue(v) || !b.ue(v)))) return false;  // chroma_loc
        if (!b.flag(f) || (f && !b.skip(65))) return false;              // timing
        bool nal_hrd = false, vcl_hrd = false;
        if (!b.flag(nal_hrd) || (nal_hrd && !skip_hrd(b))) return false;
        if (!b.flag(vcl_hrd) || (vcl_hrd && !skip_hrd(b))) return false;
        if ((nal_hrd || vcl_hrd) && !b.skip(1)) return false;
        bool restriction = false;
        if (!b.skip(1) || !b.flag(restriction)) return false;  // pic_struct_present
        if (restriction) {
            uint32_t reorder = 0;
            if (!b.skip(1) || !b.ue(v) || !b.ue(v) || !b.ue(v) || !b.ue(v) || !b.ue(reorder) || !b.ue(v)) {
                return false;
            }
            s.reorder = std::min<uint32_t>(reorder, 16);
            s.reorder_known = true;
        }
    }
    s.reorder = std::min(s.reorder, kMaxReorder);
    out = s;
    return true;
}

bool parse_hevc_sps(const Nal& sps, SpsInfo& out)
{
    if (sps.size < 4 || hevc::type(sps) != hevc::kSps) return false;
    Bits b(sps.data + 2, sps.size - 2);
    uint32_t v = 0, sub_layers = 0;
    if (!b.u(4, v) || !b.u(3, sub_layers) || !b.skip(1)) return false;
    // profile_tier_level(1, sub_layers)
    if (!b.skip(96)) return false;
    bool profile_present[8] = {}, level_present[8] = {};
    for (uint32_t i = 0; i < sub_layers; i++) {
        if (!b.flag(profile_present[i]) || !b.flag(level_present[i])) return false;
    }
    if (sub_layers > 0 && !b.skip(2 * (8 - sub_layers))) return false;
    for (uint32_t i = 0; i < sub_layers; i++) {
        if ((profile_present[i] && !b.skip(88)) || (level_present[i] && !b.skip(8))) return false;
    }
    SpsInfo s;
    uint32_t chroma = 0, width = 0, height = 0;
    bool separate = false, window = false;
    if (!b.ue(s.id) || s.id > 15 || !b.ue(chroma) || chroma > 3) return false;
    if (chroma == 3 && !b.flag(separate)) return false;
    if (!b.ue(width) || !b.ue(height) || !b.flag(window)) return false;
    if (!width || !height || width > 16888 || height > 16888) return false;
    if (window) {
        uint32_t l = 0, r = 0, t = 0, bo = 0;
        if (!b.ue(l) || !b.ue(r) || !b.ue(t) || !b.ue(bo)) return false;
        const uint32_t cx = (chroma == 1 || chroma == 2) && !separate ? 2 : 1;
        const uint32_t cy = chroma == 1 && !separate ? 2 : 1;
        const uint64_t dx = uint64_t{cx} * (l + r), dy = uint64_t{cy} * (t + bo);
        if (dx >= width || dy >= height) return false;
        width -= static_cast<uint32_t>(dx);
        height -= static_cast<uint32_t>(dy);
    }
    uint32_t depth = 0, depth_c = 0, lsb = 0;
    bool ordering = false;
    if (!b.ue(depth) || depth > 8 || !b.ue(depth_c) || !b.ue(lsb) || !b.flag(ordering)) return false;
    uint32_t reorder = 0;
    for (uint32_t i = ordering ? 0 : sub_layers; i <= sub_layers; i++) {
        uint32_t dec = 0, num = 0, lat = 0;
        if (!b.ue(dec) || !b.ue(num) || !b.ue(lat)) return false;
        reorder = num;  // the highest sub-layer's comes last
    }
    s.width = width;
    s.height = height;
    s.chroma_format = chroma;
    s.bit_depth = 8 + depth;
    s.reorder = std::min(std::min<uint32_t>(reorder, 16), kMaxReorder);
    s.reorder_known = true;
    out = s;
    return true;
}

int h264_pps_id(const Nal& pps)
{
    if (pps.size < 2 || h264::type(pps) != h264::kPps) return -1;
    Bits b(pps.data + 1, pps.size - 1);
    uint32_t id = 0;
    return b.ue(id) && id <= 255 ? static_cast<int>(id) : -1;
}

int hevc_pps_id(const Nal& pps)
{
    if (pps.size < 3 || hevc::type(pps) != hevc::kPps) return -1;
    Bits b(pps.data + 2, pps.size - 2);
    uint32_t id = 0;
    return b.ue(id) && id <= 63 ? static_cast<int>(id) : -1;
}

}  // namespace van::services::media
