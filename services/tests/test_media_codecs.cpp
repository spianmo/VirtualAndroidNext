// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host media codecs' protocol (media_codecs.h) as the guest's
// c2.goldfish decoders use it, on the synthetic decoder: parameters and
// results in a slot of the process's media block, images to guest memory
// and to colour buffers, bounds, several decoders and handles, teardown.
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "../src/media_bitstream.h"
#include "van/services/media_codecs.h"

using namespace van::services::media;
using van::devices::goldfish::kMediaBlockSize;

namespace {

// GoldfishMediaTransportImpl + MediaH264Decoder / MediaHevcDecoder over a
// host buffer that stands for the block.
struct Guest {
    explicit Guest(MediaCodecService& s, uint32_t h = 7) : svc(s), handle(h), block(kMediaBlockSize, 0) {}
    MediaCodecService& svc;
    uint32_t handle;
    std::vector<uint8_t> block;

    uint8_t* at(uint32_t slot) { return block.data() + uint64_t{slot} * kSlotSize; }
    void param(uint32_t slot, unsigned n, uint64_t v) { std::memcpy(at(slot) + 8 * n, &v, 8); }
    template <typename T>
    T ret(uint32_t slot, unsigned byte)
    {
        T v{};
        std::memcpy(&v, at(slot) + kResultOffset + byte, sizeof(T));
        return v;
    }
    void send(Codec c, Op op, uint32_t slot)
    {
        const uint64_t md = uint64_t{static_cast<uint8_t>(c)} << 56 | uint64_t{slot} << 8 | static_cast<uint8_t>(op);
        svc.ping(handle, md, block.data(), block.size());
    }

    uint64_t init(Codec c, uint32_t slot, uint32_t version, uint32_t w, uint32_t h)
    {
        param(slot, 0, version);
        param(slot, 1, w);
        param(slot, 2, h);
        param(slot, 3, w);
        param(slot, 4, h);
        param(slot, 5, 1);  // YUV420P
        send(c, Op::InitContext, slot);
        return ret<uint64_t>(slot, 0);
    }
    // decodeFrame(): the input at the slot's 4096
    std::pair<uint64_t, int32_t> decode(Codec c, uint32_t slot, uint64_t id, const std::vector<uint8_t>& au,
                                        uint64_t pts)
    {
        std::memcpy(at(slot) + 4096, au.data(), au.size());
        param(slot, 0, id);
        param(slot, 1, 4096);
        param(slot, 2, au.size());
        param(slot, 3, pts);
        send(c, Op::DecodeImage, slot);
        return {ret<uint64_t>(slot, 0), ret<int32_t>(slot, 8)};
    }
    // getImage() / renderOnHostAndReturnImageMetadata()
    int32_t get(Codec c, uint32_t slot, uint64_t id, int64_t cb = -1)
    {
        param(slot, 0, id);
        param(slot, 1, 4096);
        param(slot, 2, static_cast<uint64_t>(cb));
        send(c, Op::GetImage, slot);
        return ret<int32_t>(slot, 0);
    }
    void op(Codec c, Op o, uint32_t slot, uint64_t id)
    {
        param(slot, 0, id);
        send(c, o, slot);
    }
};

// Annex B access units: H.264 SPS/PPS, an IDR slice, a non-IDR slice.
const std::vector<uint8_t> kSps = {0, 0, 0, 1, 0x67, 0x42, 0, 0x1e, 0xe9};
const std::vector<uint8_t> kPps = {0, 0, 0, 1, 0x68, 0xce, 0x38, 0x80};
const std::vector<uint8_t> kIdr = {0, 0, 0, 1, 0x65, 0x88, 0x84, 0, 0x33};
const std::vector<uint8_t> kSlice = {0, 0, 1, 0x41, 0x9a, 0x02};
const std::vector<uint8_t> kHevcSlice = {0, 0, 0, 1, 0x02, 0x01, 0xd0, 0x10};  // TRAIL_R

bool synthetic_image(const uint8_t* p, uint32_t w, uint32_t h, uint64_t pts)
{
    const size_t n = i420_size(w, h);
    for (size_t i = 0; i < n; i++) {
        if (p[i] != synthetic_byte(pts, i)) return false;
    }
    return true;
}

struct Rig {
    struct Write {
        uint32_t handle, w, h;
        std::vector<uint8_t> data;
    };
    std::vector<Write> writes;
    std::mutex log_mu;
    std::vector<std::string> logs;
    bool writer_fails = false;
    std::unique_ptr<MediaCodecService> svc;

    explicit Rig(MediaCodecService::Limits limits = {})
    {
        svc = std::make_unique<MediaCodecService>(
            make_synthetic_factory(),
            [this](uint32_t handle, uint32_t w, uint32_t h, std::shared_ptr<const Picture> pic) {
                if (writer_fails) return false;
                std::vector<uint8_t> data(i420_size(w, h));
                if (!pic->write_i420(data.data(), w, h)) return false;
                writes.push_back(Write{handle, w, h, std::move(data)});
                return true;
            },
            [this](const std::string& l) {
                std::lock_guard lock(log_mu);  // requests of several threads log
                logs.push_back(l);
            },
            limits);
    }
};

}  // namespace

TEST(annex_b_split)
{
    std::vector<uint8_t> au = kSps;
    au.insert(au.end(), kPps.begin(), kPps.end());
    au.insert(au.end(), kSlice.begin(), kSlice.end());
    auto nals = split_annex_b(au.data(), au.size());
    REQUIRE(nals.size() == 3u);
    CHECK_EQ(h264::type(nals[0]), h264::kSps);
    CHECK_EQ(nals[0].size, 5u);
    CHECK_EQ(h264::type(nals[1]), h264::kPps);
    CHECK_EQ(h264::type(nals[2]), 1);
    CHECK_EQ(nals[2].size, 3u);
    const uint8_t none[] = {1, 2, 3, 4};
    CHECK(split_annex_b(none, sizeof none).empty());
    CHECK(split_annex_b(nullptr, 0).empty());
}

namespace {

// An RBSP written bit by bit, as a NAL unit (emulation prevention added).
class BitWriter {
public:
    void u(unsigned n, uint32_t v)
    {
        for (unsigned i = n; i-- > 0;) bits_.push_back((v >> i) & 1);
    }
    void ue(uint32_t v)
    {
        const uint64_t x = uint64_t{v} + 1;
        unsigned len = 0;
        while ((x >> len) > 1) len++;
        u(len, 0);
        for (unsigned i = len + 1; i-- > 0;) bits_.push_back((x >> i) & 1);
    }
    std::vector<uint8_t> nal(uint8_t header)
    {
        bits_.push_back(1);  // rbsp_stop_one_bit
        while (bits_.size() % 8) bits_.push_back(0);
        std::vector<uint8_t> out = {header};
        int zeros = 0;
        for (size_t i = 0; i < bits_.size(); i += 8) {
            uint8_t b = 0;
            for (size_t j = 0; j < 8; j++) b = static_cast<uint8_t>(b << 1 | bits_[i + j]);
            if (zeros >= 2 && b <= 3) {
                out.push_back(3);
                zeros = 0;
            }
            out.push_back(b);
            zeros = b == 0 ? zeros + 1 : 0;
        }
        return out;
    }

private:
    std::vector<int> bits_;
};

// A High profile SPS: 1920x1080 (cropped from 1088), BT.709 limited range,
// max_num_reorder_frames 2 (id 1)
std::vector<uint8_t> high_sps()
{
    BitWriter h;
    h.u(8, 100);
    h.u(8, 0);
    h.u(8, 40);
    h.ue(1);
    h.ue(1);  // chroma 4:2:0
    h.ue(0);
    h.ue(0);
    h.u(1, 0);
    h.u(1, 0);  // no scaling matrix
    h.ue(0);
    h.ue(0);  // pic_order_cnt_type 0
    h.ue(2);
    h.ue(4);
    h.u(1, 0);
    h.ue(119);
    h.ue(67);
    h.u(1, 1);
    h.u(1, 1);
    h.u(1, 1);  // cropping: bottom 4 (x2 lines)
    h.ue(0);
    h.ue(0);
    h.ue(0);
    h.ue(4);
    h.u(1, 1);  // VUI
    h.u(1, 0);  // aspect
    h.u(1, 0);  // overscan
    h.u(1, 1);  // video signal type
    h.u(3, 5);
    h.u(1, 0);  // limited range
    h.u(1, 1);
    h.u(8, 1);
    h.u(8, 1);
    h.u(8, 1);
    h.u(1, 0);  // chroma location
    h.u(1, 0);  // timing
    h.u(1, 0);
    h.u(1, 0);  // no HRD
    h.u(1, 0);  // pic_struct
    h.u(1, 1);  // bitstream restriction
    h.u(1, 1);
    h.ue(0);
    h.ue(0);
    h.ue(16);
    h.ue(16);
    h.ue(2);  // max_num_reorder_frames
    h.ue(4);
    return h.nal(0x67);
}

}  // namespace

TEST(h264_sps_size_and_depth)
{
    // Baseline 1280x720 (80 x 45 MBs), picture order type 2: no reordering
    BitWriter b;
    b.u(8, 66);
    b.u(8, 0xc0);
    b.u(8, 31);
    b.ue(0);   // sps id
    b.ue(0);   // log2_max_frame_num_minus4
    b.ue(2);   // pic_order_cnt_type
    b.ue(1);   // max_num_ref_frames
    b.u(1, 0);
    b.ue(79);  // width in MBs - 1
    b.ue(44);
    b.u(1, 1);  // frame_mbs_only
    b.u(1, 1);
    b.u(1, 0);  // no cropping
    b.u(1, 0);  // no VUI
    const auto sps = b.nal(0x67);
    SpsInfo info;
    REQUIRE(parse_h264_sps(Nal{sps.data(), sps.size()}, info));
    CHECK_EQ(info.width, 1280u);
    CHECK_EQ(info.height, 720u);
    CHECK_EQ(info.reorder, 0u);
    // broken units fail, never read past their end
    for (size_t n = 0; n < sps.size(); n++) {
        SpsInfo s;
        (void)parse_h264_sps(Nal{sps.data(), n}, s);
    }
    CHECK(!parse_h264_sps(Nal{kPps.data() + 4, kPps.size() - 4}, info));

    // High 1920x1080 (cropped from 1088), BT.709, two pictures of reordering
    const auto high = high_sps();
    REQUIRE(parse_h264_sps(Nal{high.data(), high.size()}, info));
    CHECK_EQ(info.id, 1u);
    CHECK_EQ(info.width, 1920u);
    CHECK_EQ(info.height, 1080u);
    CHECK_EQ(info.reorder, 2u);
    CHECK(info.reorder_known);
    CHECK_EQ(info.color.primaries, 1u);
    CHECK_EQ(info.color.matrix, 1u);
    CHECK_EQ(info.color.range, 1u);
}

TEST(decode_to_guest_memory_in_order)
{
    Rig rig;
    Guest g(*rig.svc);
    const uint64_t id = g.init(Codec::H264, 0, 100, 64, 48);
    CHECK(id != 0);
    // parameter sets only: consumed, no picture
    auto r = g.decode(Codec::H264, 0, id, kSps, 0);
    CHECK_EQ(r.first, kSps.size());
    CHECK_EQ(r.second, 0);
    CHECK_EQ(g.get(Codec::H264, 0, id), kNoDecodedFrame);
    for (uint64_t pts = 1; pts <= 5; pts++) {
        r = g.decode(Codec::H264, 0, id, pts == 1 ? kIdr : kSlice, pts * 33333);
        CHECK_EQ(r.first, (pts == 1 ? kIdr : kSlice).size());
        const int32_t n = g.get(Codec::H264, 0, id);
        CHECK_EQ(n, static_cast<int32_t>(i420_size(64, 48)));
        CHECK_EQ(g.ret<uint32_t>(0, 8), 64u);
        CHECK_EQ(g.ret<uint32_t>(0, 16), 48u);
        CHECK_EQ(g.ret<uint64_t>(0, 24), pts * 33333);
        CHECK(synthetic_image(g.at(0) + 4096, 64, 48, pts * 33333));
        CHECK_EQ(g.get(Codec::H264, 0, id), kNoDecodedFrame);
    }
    const ServiceStats s = rig.svc->stats();
    CHECK_EQ(s.contexts_live, 1u);
    CHECK_EQ(s.images_to_guest, 5u);
    CHECK_EQ(s.decoders.pictures, 5u);
    CHECK_EQ(s.bad_requests, 0u);
    g.op(Codec::H264, Op::DestroyContext, 0, id);
    CHECK_EQ(rig.svc->stats().contexts_live, 0u);
    // a destroyed decoder answers as one that never was
    r = g.decode(Codec::H264, 0, id, kSlice, 9);
    CHECK_EQ(r.first, kSlice.size());
    CHECK_EQ(r.second, kInitContextFailed);
    CHECK_EQ(g.get(Codec::H264, 0, id), kInitContextFailed);
}

TEST(decode_to_color_buffer)
{
    Rig rig;
    Guest g(*rig.svc);
    const uint64_t id = g.init(Codec::Hevc, 16, 200, 32, 16);
    REQUIRE(id != 0);
    g.decode(Codec::Hevc, 16, id, kHevcSlice, 1000);
    std::memset(g.at(16) + 4096, 0xee, i420_size(32, 16));
    CHECK_EQ(g.get(Codec::Hevc, 16, id, 42), static_cast<int32_t>(i420_size(32, 16)));
    REQUIRE(rig.writes.size() == 1u);
    CHECK_EQ(rig.writes[0].handle, 42u);
    CHECK_EQ(rig.writes[0].w, 32u);
    CHECK_EQ(rig.writes[0].h, 16u);
    CHECK(synthetic_image(rig.writes[0].data.data(), 32, 16, 1000));
    CHECK_EQ(g.at(16)[4096], 0xee);  // guest memory untouched
    CHECK_EQ(g.ret<uint64_t>(16, 24), 1000u);
    // the drain's getImage() names no colour buffer: guest memory
    g.decode(Codec::Hevc, 16, id, kHevcSlice, 2000);
    CHECK_EQ(g.get(Codec::Hevc, 16, id, -1), static_cast<int32_t>(i420_size(32, 16)));
    CHECK(synthetic_image(g.at(16) + 4096, 32, 16, 2000));
    // a colour buffer that fails: the picture's work still finishes
    rig.writer_fails = true;
    g.decode(Codec::Hevc, 16, id, kHevcSlice, 3000);
    CHECK_EQ(g.get(Codec::Hevc, 16, id, 43), static_cast<int32_t>(i420_size(32, 16)));
    CHECK_EQ(g.ret<uint64_t>(16, 24), 3000u);
    const ServiceStats s = rig.svc->stats();
    CHECK_EQ(s.images_to_color_buffer, 1u);
    CHECK_EQ(s.images_to_guest, 1u);
    CHECK_EQ(s.color_buffer_failures, 1u);
}

TEST(two_decoders_two_slots)
{
    Rig rig;
    Guest g(*rig.svc);
    const uint64_t a = g.init(Codec::H264, 0, 100, 16, 16);
    const uint64_t b = g.init(Codec::H264, 16, 100, 32, 32);
    REQUIRE(a && b && a != b);
    g.decode(Codec::H264, 0, a, kIdr, 1);
    g.decode(Codec::H264, 16, b, kIdr, 2);
    CHECK_EQ(g.get(Codec::H264, 16, b), static_cast<int32_t>(i420_size(32, 32)));
    CHECK(synthetic_image(g.at(16) + 4096, 32, 32, 2));
    CHECK_EQ(g.get(Codec::H264, 0, a), static_cast<int32_t>(i420_size(16, 16)));
    CHECK(synthetic_image(g.at(0) + 4096, 16, 16, 1));
    // a decoder of another codec type, or of another process, is not found
    CHECK_EQ(g.get(Codec::Hevc, 0, a), kInitContextFailed);
    Guest other(*rig.svc, 8);
    CHECK_EQ(other.get(Codec::H264, 0, a), kInitContextFailed);
    CHECK_EQ(rig.svc->stats().contexts_live, 2u);
}

TEST(reset_and_flush)
{
    Rig rig;
    Guest g(*rig.svc);
    const uint64_t id = g.init(Codec::H264, 0, 100, 16, 16);
    g.decode(Codec::H264, 0, id, kIdr, 5);
    g.op(Codec::H264, Op::Flush, 0, id);
    CHECK_EQ(g.get(Codec::H264, 0, id), static_cast<int32_t>(i420_size(16, 16)));
    // resetH264Context(): a new size, the same handle
    g.param(0, 0, id);
    g.param(0, 1, 64);
    g.param(0, 2, 32);
    g.send(Codec::H264, Op::Reset, 0);
    g.decode(Codec::H264, 0, id, kIdr, 6);
    CHECK_EQ(g.get(Codec::H264, 0, id), static_cast<int32_t>(i420_size(64, 32)));
    CHECK_EQ(g.ret<uint32_t>(0, 8), 64u);
    CHECK(synthetic_image(g.at(0) + 4096, 64, 32, 6));
    // sendMetadata(): the container's colour stands in for unspecified fields
    g.param(0, 0, id);
    g.param(0, 1, 1);
    g.param(0, 2, 1);  // BT.709 primaries
    g.param(0, 3, 2);
    g.param(0, 4, 1);
    g.send(Codec::H264, Op::SendMetadata, 0);
    g.decode(Codec::H264, 0, id, kSlice, 7);
    g.get(Codec::H264, 0, id);
    CHECK_EQ(g.ret<uint32_t>(0, 32), 1u);
}

TEST(bad_requests_stay_in_the_block)
{
    Rig rig;
    Guest g(*rig.svc);
    // refused contexts answer handle 0
    CHECK_EQ(g.init(Codec::H264, 0, 300, 16, 16), 0u);
    CHECK_EQ(g.init(Codec::H264, 0, 100, 0, 16), 0u);
    CHECK_EQ(g.init(Codec::H264, 0, 100, 16, kMaxDimension + 1), 0u);
    // VP8/VP9 (another parameter layout) and unknown operations are refused
    g.param(1, 0, 100);
    g.send(Codec::Vp9, Op::InitContext, 1);
    CHECK_EQ(g.ret<uint64_t>(1, 0), 0u);
    const uint64_t id = g.init(Codec::H264, 31, 100, 16, 16);
    REQUIRE(id != 0);
    g.param(31, 0, id);
    g.send(Codec::H264, static_cast<Op>(9), 31);
    // an input past the block's end: consumed, an error, nothing read
    g.param(31, 0, id);
    g.param(31, 1, 4096);
    g.param(31, 2, kMediaBlockSize);
    g.param(31, 3, 1);
    g.send(Codec::H264, Op::DecodeImage, 31);
    CHECK_EQ(g.ret<uint64_t>(31, 0), kMediaBlockSize);
    CHECK_EQ(g.ret<int32_t>(31, 8), -1);
    g.param(31, 1, ~uint64_t{0} - 8);  // an offset that would wrap
    g.param(31, 2, 64);
    g.send(Codec::H264, Op::DecodeImage, 31);
    CHECK_EQ(g.ret<int32_t>(31, 8), -1);
    g.param(31, 1, 8);  // over the parameters
    g.send(Codec::H264, Op::DecodeImage, 31);
    CHECK_EQ(g.ret<int32_t>(31, 8), -1);
    // an image that does not fit after slot 31: not written, no picture
    // answered
    const uint64_t big = g.init(Codec::H264, 30, 100, 4096, 2048);
    REQUIRE(big != 0);
    g.decode(Codec::H264, 30, big, kIdr, 1);
    std::vector<uint8_t> before(g.block.end() - 4096, g.block.end());
    CHECK_EQ(g.get(Codec::H264, 30, big), kNoDecodedFrame);
    CHECK(std::equal(before.begin(), before.end(), g.block.end() - 4096));
    // an image over the parameters: refused before its picture is taken
    // (the results' other words untouched), which a GetImage with a good
    // range then gets
    const uint64_t small = g.init(Codec::H264, 1, 100, 16, 16);
    REQUIRE(small != 0);
    g.decode(Codec::H264, 1, small, kIdr, 5);
    std::memset(g.at(1) + kResultOffset + 8, 0x5a, 56);
    g.param(1, 0, small);
    g.param(1, 1, 8);
    g.param(1, 2, ~uint64_t{0});
    g.send(Codec::H264, Op::GetImage, 1);
    CHECK_EQ(g.ret<int32_t>(1, 0), kNoDecodedFrame);
    CHECK_EQ(g.ret<uint32_t>(1, 8), 0x5a5a5a5au);
    CHECK_EQ(g.ret<uint64_t>(1, 24), 0x5a5a5a5a5a5a5a5aull);
    CHECK_EQ(g.get(Codec::H264, 1, small), static_cast<int32_t>(i420_size(16, 16)));
    CHECK_EQ(g.ret<uint64_t>(1, 24), 5u);
    CHECK(synthetic_image(g.at(1) + 4096, 16, 16, 5));
    // a slot past the block (a block smaller than the guest's)
    const uint64_t md = uint64_t{2} << 56 | uint64_t{31} << 8;
    rig.svc->ping(7, md, g.block.data(), 31 * kSlotSize);
    rig.svc->ping(7, uint64_t{2} << 56 | uint64_t{40} << 8, g.block.data(), g.block.size());
    rig.svc->ping(7, md, nullptr, 0);
    const ServiceStats s = rig.svc->stats();
    CHECK(s.bad_requests >= 9u);
    CHECK_EQ(s.contexts_refused, 3u);
    CHECK_EQ(s.contexts_live, 3u);
}

TEST(limits)
{
    Rig rig(MediaCodecService::Limits{3});
    Guest g(*rig.svc);
    CHECK(g.init(Codec::H264, 0, 100, 16, 16) != 0);
    CHECK(g.init(Codec::H264, 1, 100, 16, 16) != 0);
    CHECK(g.init(Codec::Hevc, 2, 100, 16, 16) != 0);
    CHECK_EQ(g.init(Codec::Hevc, 3, 100, 16, 16), 0u);
    CHECK_EQ(rig.svc->stats().contexts_refused, 1u);
}

TEST(close_tears_down_the_handle)
{
    Rig rig;
    Guest a(*rig.svc, 1), b(*rig.svc, 2);
    const uint64_t x = a.init(Codec::H264, 0, 100, 16, 16);
    const uint64_t y = a.init(Codec::Hevc, 16, 200, 16, 16);
    const uint64_t z = b.init(Codec::H264, 0, 100, 16, 16);
    REQUIRE(x && y && z);
    a.decode(Codec::H264, 0, x, kIdr, 1);
    CHECK_EQ(rig.svc->stats().contexts_live, 3u);
    rig.svc->close(1);  // the codec process died
    CHECK_EQ(rig.svc->stats().contexts_live, 1u);
    CHECK_EQ(a.get(Codec::H264, 0, x), kInitContextFailed);
    b.decode(Codec::H264, 0, z, kIdr, 2);
    CHECK_EQ(b.get(Codec::H264, 0, z), static_cast<int32_t>(i420_size(16, 16)));
    rig.svc->close(1);  // twice: nothing
    rig.svc->close_all();
    CHECK_EQ(rig.svc->stats().contexts_live, 0u);
    CHECK_EQ(rig.svc->stats().contexts_created, 3u);
}

TEST(create_destroy_100_times)
{
    Rig rig;
    Guest g(*rig.svc);
    for (int i = 0; i < 100; i++) {
        const uint64_t id = g.init(i % 2 ? Codec::Hevc : Codec::H264, 0, 100, 32, 32);
        REQUIRE(id != 0);
        g.decode(i % 2 ? Codec::Hevc : Codec::H264, 0, id, i % 2 ? kHevcSlice : kIdr, static_cast<uint64_t>(i));
        g.op(i % 2 ? Codec::Hevc : Codec::H264, Op::DestroyContext, 0, id);
    }
    const ServiceStats s = rig.svc->stats();
    CHECK_EQ(s.contexts_created, 100u);
    CHECK_EQ(s.contexts_live, 0u);
    CHECK_EQ(s.decoders.pictures, 100u);
}

TEST(concurrent_requests)
{
    Rig rig;
    std::vector<std::thread> threads;
    std::vector<int> ok(4, 0);
    for (uint32_t t = 0; t < 4; t++) {
        threads.emplace_back([&, t] {
            Guest g(*rig.svc, 10 + t);
            for (int i = 0; i < 50; i++) {
                const uint64_t id = g.init(Codec::H264, t * 8, 100, 16, 16);
                if (!id) continue;
                g.decode(Codec::H264, t * 8, id, kIdr, static_cast<uint64_t>(i));
                if (g.get(Codec::H264, t * 8, id) > 0 && synthetic_image(g.at(t * 8) + 4096, 16, 16, i)) ok[t]++;
                if (i != 49) g.op(Codec::H264, Op::DestroyContext, t * 8, id);  // the last goes with close()
            }
            rig.svc->close(10 + t);
        });
    }
    for (auto& th : threads) th.join();
    for (int n : ok) CHECK_EQ(n, 50);
    CHECK_EQ(rig.svc->stats().contexts_live, 0u);
}

TEST(synthetic_display_order)
{
    // the SPS's reorder depth (2): decode order 0 3 1 2 6 4 5 comes out
    // as 0 1 2 3 4 5 6, the last two at the drain
    Rig rig;
    Guest g(*rig.svc);
    const uint64_t id = g.init(Codec::H264, 0, 100, 16, 16);
    std::vector<uint8_t> sps = {0, 0, 0, 1};
    const auto nal = high_sps();
    sps.insert(sps.end(), nal.begin(), nal.end());
    g.decode(Codec::H264, 0, id, sps, 0);
    std::vector<uint64_t> got;
    for (uint64_t pts : {0, 3, 1, 2, 6, 4, 5}) {
        g.decode(Codec::H264, 0, id, pts ? kSlice : kIdr, pts);
        while (g.get(Codec::H264, 0, id) > 0) got.push_back(g.ret<uint64_t>(0, 24));
    }
    CHECK_EQ(got.size(), 5u);  // two held
    g.op(Codec::H264, Op::Flush, 0, id);
    while (g.get(Codec::H264, 0, id) > 0) got.push_back(g.ret<uint64_t>(0, 24));
    CHECK((got == std::vector<uint64_t>{0, 1, 2, 3, 4, 5, 6}));
}

TEST(no_decoder_gives_blanks)
{
    // a factory without the codec: each access unit with a slice gets a blank
    class None final : public DecoderFactory {
    public:
        bool supports(Codec) const override { return false; }
        std::unique_ptr<Decoder> create(Codec, uint32_t, uint32_t) override { return nullptr; }
        const char* name() const override { return "none"; }
    };
    MediaCodecService svc(std::make_shared<None>(), nullptr);
    Guest g(svc);
    const uint64_t id = g.init(Codec::H264, 0, 100, 16, 8);
    REQUIRE(id != 0);
    g.decode(Codec::H264, 0, id, kSps, 0);
    CHECK_EQ(g.get(Codec::H264, 0, id), kNoDecodedFrame);
    g.decode(Codec::H264, 0, id, kIdr, 77);
    CHECK_EQ(g.get(Codec::H264, 0, id), static_cast<int32_t>(i420_size(16, 8)));
    CHECK_EQ(g.ret<uint64_t>(0, 24), 77u);
    CHECK_EQ(g.at(0)[4096], 16);       // black Y
    CHECK_EQ(g.at(0)[4096 + 128], 128);  // neutral chroma
    CHECK_EQ(svc.stats().decoders.blanks, 1u);
}

TEST(copy_crops_and_pads)
{
    // NV12 4x2 into I420 6x4: the picture top left, black around it
    const uint8_t y[] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint8_t uv[] = {10, 20, 11, 21};
    std::vector<uint8_t> out(i420_size(6, 4));
    copy_to_i420(out.data(), 6, 4, y, 4, uv, nullptr, 4, 4, 2);
    CHECK_EQ(out[0], 1);
    CHECK_EQ(out[3], 4);
    CHECK_EQ(out[4], 16);
    CHECK_EQ(out[6], 5);
    CHECK_EQ(out[12], 16);
    CHECK_EQ(out[24], 10);  // U
    CHECK_EQ(out[25], 11);
    CHECK_EQ(out[26], 128);
    CHECK_EQ(out[30], 20);  // V
    CHECK_EQ(out[33], 128);
    // a larger picture is cropped
    std::vector<uint8_t> small(i420_size(2, 2));
    copy_to_i420(small.data(), 2, 2, y, 4, uv, nullptr, 4, 4, 2);
    CHECK_EQ(small[1], 2);
    CHECK_EQ(small[2], 5);
    CHECK_EQ(small[4], 10);
    CHECK_EQ(small[5], 20);
}

