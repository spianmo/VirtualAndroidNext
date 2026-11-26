// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host media codecs' VideoToolbox decoders through the guest's protocol
// (media_codecs.h): streams the test encodes itself (VTCompressionSession,
// with B pictures, two key frames), sent as the guest's c2.goldfish
// decoders send them (the codec configuration as two access units, then
// one access unit per sample), against a reference decode of the same
// samples straight through VideoToolbox: every picture in display order
// with its time stamp and the same bytes, to guest memory and to colour
// buffers; sessions and memory back after 100 decoders; the pause.
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <mach/mach.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

#include "check.h"
#include "van/services/media_codecs.h"

using namespace van::services::media;
using van::devices::goldfish::kMediaBlockSize;

namespace {

constexpr int kFrames = 24;
constexpr int kKeyInterval = 12;
constexpr uint64_t kFrameUs = 33333;

using Bytes = std::vector<uint8_t>;

uint64_t fnv(const uint8_t* p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

// A frame of the source: a gradient that moves, a square that moves,
// deterministic noise.
Bytes source_frame(int i, uint32_t w, uint32_t h)
{
    Bytes f(i420_size(w, h));
    uint32_t seed = 12345u + static_cast<uint32_t>(i) * 7919u;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            seed = seed * 1103515245u + 12345u;
            int v = static_cast<int>((x + y + static_cast<uint32_t>(i) * 4) % 200) + 28 + static_cast<int>((seed >> 16) % 9);
            const uint32_t sx = (static_cast<uint32_t>(i) * 6) % (w - 40), sy = (static_cast<uint32_t>(i) * 3) % (h - 40);
            if (x >= sx && x < sx + 40 && y >= sy && y < sy + 40) v = 230;
            f[size_t{y} * w + x] = static_cast<uint8_t>(v);
        }
    }
    uint8_t* u = f.data() + size_t{w} * h;
    uint8_t* v = u + size_t{w / 2} * (h / 2);
    for (uint32_t y = 0; y < h / 2; y++) {
        for (uint32_t x = 0; x < w / 2; x++) {
            u[size_t{y} * (w / 2) + x] = static_cast<uint8_t>(96 + (x + static_cast<uint32_t>(i)) % 64);
            v[size_t{y} * (w / 2) + x] = static_cast<uint8_t>(160 - (y + static_cast<uint32_t>(i)) % 64);
        }
    }
    return f;
}

CVPixelBufferRef nv12_buffer(const Bytes& i420, uint32_t w, uint32_t h)
{
    CVPixelBufferRef buf = nullptr;
    if (CVPixelBufferCreate(kCFAllocatorDefault, w, h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, nullptr,
                            &buf) != kCVReturnSuccess) {
        return nullptr;
    }
    CVPixelBufferLockBaseAddress(buf, 0);
    auto* y = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 0));
    auto* uv = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 1));
    const size_t ys = CVPixelBufferGetBytesPerRowOfPlane(buf, 0), uvs = CVPixelBufferGetBytesPerRowOfPlane(buf, 1);
    for (uint32_t r = 0; r < h; r++) std::memcpy(y + r * ys, i420.data() + size_t{r} * w, w);
    const uint8_t* u = i420.data() + size_t{w} * h;
    const uint8_t* v = u + size_t{w / 2} * (h / 2);
    for (uint32_t r = 0; r < h / 2; r++) {
        for (uint32_t x = 0; x < w / 2; x++) {
            uv[r * uvs + 2 * x] = u[size_t{r} * (w / 2) + x];
            uv[r * uvs + 2 * x + 1] = v[size_t{r} * (w / 2) + x];
        }
    }
    CVPixelBufferUnlockBaseAddress(buf, 0);
    return buf;
}

struct Sample {
    Bytes avcc;  // length-prefixed NAL units
    uint64_t pts = 0;
    bool key = false;
};

struct Stream {
    CMVideoFormatDescriptionRef format = nullptr;
    std::vector<Sample> samples;  // decode order
    std::vector<Bytes> sets;      // parameter sets (VPS,) SPS, PPS
    ~Stream()
    {
        if (format) CFRelease(format);
    }
};

void encoded(void* opaque, void*, OSStatus status, VTEncodeInfoFlags, CMSampleBufferRef sample)
{
    auto* s = static_cast<Stream*>(opaque);
    if (status != noErr || !sample) return;
    if (!s->format) {
        s->format = CMSampleBufferGetFormatDescription(sample);
        CFRetain(s->format);
    }
    Sample out;
    CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
    out.avcc.resize(CMBlockBufferGetDataLength(block));
    CMBlockBufferCopyDataBytes(block, 0, out.avcc.size(), out.avcc.data());
    const CMTime t = CMSampleBufferGetPresentationTimeStamp(sample);
    out.pts = static_cast<uint64_t>(t.value) * 1000000 / static_cast<uint64_t>(t.timescale);
    out.key = true;
    CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    if (att && CFArrayGetCount(att) > 0) {
        auto d = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(att, 0));
        const void* not_sync = CFDictionaryGetValue(d, kCMSampleAttachmentKey_NotSync);
        out.key = !(not_sync && CFBooleanGetValue(static_cast<CFBooleanRef>(not_sync)));
    }
    s->samples.push_back(std::move(out));
}

bool encode(Codec codec, uint32_t w, uint32_t h, Stream& s)
{
    VTCompressionSessionRef enc = nullptr;
    const CMVideoCodecType type = codec == Codec::Hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264;
    if (VTCompressionSessionCreate(kCFAllocatorDefault, static_cast<int32_t>(w), static_cast<int32_t>(h), type,
                                   nullptr, nullptr, nullptr, encoded, &s, &enc) != noErr) {
        return false;
    }
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanTrue);
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_RealTime, kCFBooleanFalse);
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_ProfileLevel,
                         codec == Codec::Hevc ? kVTProfileLevel_HEVC_Main_AutoLevel
                                              : kVTProfileLevel_H264_High_AutoLevel);
    int interval = kKeyInterval;
    CFNumberRef n = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &interval);
    VTSessionSetProperty(enc, kVTCompressionPropertyKey_MaxKeyFrameInterval, n);
    CFRelease(n);
    for (int i = 0; i < kFrames; i++) {
        CVPixelBufferRef buf = nv12_buffer(source_frame(i, w, h), w, h);
        if (!buf) return false;
        VTCompressionSessionEncodeFrame(enc, buf, CMTimeMake(static_cast<int64_t>(i) * kFrameUs, 1000000),
                                        CMTimeMake(static_cast<int64_t>(kFrameUs), 1000000), nullptr, nullptr,
                                        nullptr);
        CVPixelBufferRelease(buf);
    }
    VTCompressionSessionCompleteFrames(enc, kCMTimeInvalid);
    VTCompressionSessionInvalidate(enc);
    CFRelease(enc);
    if (!s.format || s.samples.size() != kFrames) return false;
    size_t count = 0;
    for (size_t i = 0;; i++) {
        const uint8_t* p = nullptr;
        size_t sz = 0;
        const OSStatus st =
            codec == Codec::Hevc
                ? CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(s.format, i, &p, &sz, &count, nullptr)
                : CMVideoFormatDescriptionGetH264ParameterSetAtIndex(s.format, i, &p, &sz, &count, nullptr);
        if (st != noErr) break;
        s.sets.emplace_back(p, p + sz);
        if (i + 1 >= count) break;
    }
    return !s.sets.empty();
}

Bytes annex_b(const Bytes& avcc)
{
    Bytes out;
    size_t at = 0;
    while (at + 4 <= avcc.size()) {
        const size_t len = size_t{avcc[at]} << 24 | size_t{avcc[at + 1]} << 16 | size_t{avcc[at + 2]} << 8 | avcc[at + 3];
        at += 4;
        if (at + len > avcc.size()) break;
        out.insert(out.end(), {0, 0, 0, 1});
        out.insert(out.end(), avcc.begin() + static_cast<ptrdiff_t>(at), avcc.begin() + static_cast<ptrdiff_t>(at + len));
        at += len;
    }
    return out;
}

// The test's own NV12 to I420 (not the service's copy_to_i420(), which the
// reference would then share with what it checks): the top left w x h.
void nv12_to_i420(CVPixelBufferRef buf, uint32_t w, uint32_t h, Bytes& f)
{
    f.assign(i420_size(w, h), 0);
    const auto* y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 0));
    const auto* uv = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf, 1));
    const size_t ys = CVPixelBufferGetBytesPerRowOfPlane(buf, 0), uvs = CVPixelBufferGetBytesPerRowOfPlane(buf, 1);
    if (!y || !uv || CVPixelBufferGetWidthOfPlane(buf, 0) < w || CVPixelBufferGetHeightOfPlane(buf, 0) < h) return;
    for (uint32_t r = 0; r < h; r++) {
        for (uint32_t x = 0; x < w; x++) f[size_t{r} * w + x] = y[r * ys + x];
    }
    uint8_t* u = f.data() + size_t{w} * h;
    uint8_t* v = u + size_t{w / 2} * (h / 2);
    for (uint32_t r = 0; r < h / 2; r++) {
        for (uint32_t x = 0; x < w / 2; x++) {
            u[size_t{r} * (w / 2) + x] = uv[r * uvs + 2 * x];
            v[size_t{r} * (w / 2) + x] = uv[r * uvs + 2 * x + 1];
        }
    }
}

// Straight through VideoToolbox: pts -> I420 of w x h.
struct RefOut {
    std::map<uint64_t, Bytes>* frames;
    uint32_t w, h;
};

void ref_decoded(void* opaque, void*, OSStatus status, VTDecodeInfoFlags, CVImageBufferRef image, CMTime pts, CMTime)
{
    auto* r = static_cast<RefOut*>(opaque);
    if (status != noErr || !image) return;
    auto buf = static_cast<CVPixelBufferRef>(image);
    Bytes f;
    CVPixelBufferLockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
    nv12_to_i420(buf, r->w, r->h, f);
    CVPixelBufferUnlockBaseAddress(buf, kCVPixelBufferLock_ReadOnly);
    (*r->frames)[static_cast<uint64_t>(pts.value) * 1000000 / static_cast<uint64_t>(pts.timescale)] = std::move(f);
}

std::map<uint64_t, Bytes> reference(const Stream& s, uint32_t w, uint32_t h)
{
    std::map<uint64_t, Bytes> frames;
    RefOut out{&frames, w, h};
    const int32_t pixel = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFNumberRef pn = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pixel);
    const void* keys[] = {kCVPixelBufferPixelFormatTypeKey};
    const void* values[] = {pn};
    CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    CFRelease(pn);
    VTDecompressionOutputCallbackRecord cb{ref_decoded, &out};
    VTDecompressionSessionRef dec = nullptr;
    const OSStatus st = VTDecompressionSessionCreate(kCFAllocatorDefault, s.format, nullptr, attrs, &cb, &dec);
    CFRelease(attrs);
    if (st != noErr) return frames;
    for (const Sample& smp : s.samples) {
        CMBlockBufferRef block = nullptr;
        CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, smp.avcc.size(), kCFAllocatorDefault,
                                           nullptr, 0, smp.avcc.size(), kCMBlockBufferAssureMemoryNowFlag, &block);
        CMBlockBufferReplaceDataBytes(smp.avcc.data(), block, 0, smp.avcc.size());
        CMSampleBufferRef sample = nullptr;
        const size_t size = smp.avcc.size();
        const CMSampleTimingInfo t{kCMTimeInvalid, CMTimeMake(static_cast<int64_t>(smp.pts), 1000000), kCMTimeInvalid};
        CMSampleBufferCreateReady(kCFAllocatorDefault, block, s.format, 1, 1, &t, 1, &size, &sample);
        CFRelease(block);
        VTDecompressionSessionDecodeFrame(dec, sample, 0, nullptr, nullptr);
        CFRelease(sample);
    }
    VTDecompressionSessionWaitForAsynchronousFrames(dec);
    VTDecompressionSessionInvalidate(dec);
    CFRelease(dec);
    return frames;
}

double psnr(const uint8_t* a, const uint8_t* b, size_t n)
{
    double se = 0;
    for (size_t i = 0; i < n; i++) se += (double(a[i]) - b[i]) * (double(a[i]) - b[i]);
    return se == 0 ? 99 : 10 * std::log10(255.0 * 255.0 / (se / double(n)));
}

// The guest's side (as in test_media_codecs.cpp).
struct Guest {
    Guest(MediaCodecService& s, Codec c) : svc(s), codec(c), block(kMediaBlockSize, 0) {}
    MediaCodecService& svc;
    Codec codec;
    Bytes block;
    uint32_t slot = 0;

    uint8_t* at() { return block.data() + uint64_t{slot} * kSlotSize; }
    void param(unsigned n, uint64_t v) { std::memcpy(at() + 8 * n, &v, 8); }
    template <typename T>
    T ret(unsigned byte)
    {
        T v{};
        std::memcpy(&v, at() + kResultOffset + byte, sizeof(T));
        return v;
    }
    void send(Op op)
    {
        svc.ping(1, uint64_t{static_cast<uint8_t>(codec)} << 56 | uint64_t{slot} << 8 | static_cast<uint8_t>(op),
                 block.data(), block.size());
    }
    uint64_t init(uint32_t version, uint32_t w, uint32_t h)
    {
        param(0, version);
        param(1, w);
        param(2, h);
        param(3, w);
        param(4, h);
        param(5, 1);
        send(Op::InitContext);
        return ret<uint64_t>(0);
    }
    void decode(uint64_t id, const Bytes& au, uint64_t pts)
    {
        std::memcpy(at() + 4096, au.data(), au.size());
        param(0, id);
        param(1, 4096);
        param(2, au.size());
        param(3, pts);
        send(Op::DecodeImage);
    }
    int32_t get(uint64_t id, int64_t cb)
    {
        param(0, id);
        param(1, 4096);
        param(2, static_cast<uint64_t>(cb));
        send(Op::GetImage);
        return ret<int32_t>(0);
    }
    void op(Op o, uint64_t id)
    {
        param(0, id);
        send(o);
    }
};

struct Got {
    uint64_t pts;
    Bytes image;
};

// C2GoldfishAvcDec's order: the codec configuration (each parameter set an
// access unit, time stamp 0), then decode + one image per access unit,
// then the drain (flush + images until none). suspend_at: the service's
// suspend() before that sample.
std::vector<Got> play(MediaCodecService& svc, Codec codec, const Stream& s, uint32_t w, uint32_t h, uint32_t version,
                      std::vector<Got>* to_cb, std::vector<Got>* writes, int suspend_at = -1)
{
    Guest g(svc, codec);
    std::vector<Got> got;
    const uint64_t id = g.init(version, w, h);
    if (!id) return got;
    for (const Bytes& set : s.sets) {
        Bytes au = {0, 0, 0, 1};
        au.insert(au.end(), set.begin(), set.end());
        g.decode(id, au, 0);
    }
    const size_t bytes = i420_size(w, h);
    auto take = [&](int64_t cb) {
        while (true) {
            const size_t before = writes ? writes->size() : 0;
            const int32_t n = g.get(id, cb);
            if (n < 0) break;
            if (static_cast<size_t>(n) != bytes) {
                got.push_back(Got{~uint64_t{0}, {}});
                break;
            }
            const uint64_t pts = g.ret<uint64_t>(24);
            if (cb > 0 && to_cb && writes && writes->size() == before + 1) {
                to_cb->push_back(Got{pts, writes->back().image});
            }
            got.push_back(Got{pts, Bytes(g.at() + 4096, g.at() + 4096 + bytes)});
        }
    };
    for (size_t i = 0; i < s.samples.size(); i++) {
        if (static_cast<int>(i) == suspend_at) {
            // the decoder's session goes at the pause itself, its context stays
            CHECK_EQ(videotoolbox_live_sessions(), 1u);
            const uint64_t before = svc.stats().decoders.suspends;
            svc.suspend();
            CHECK_EQ(videotoolbox_live_sessions(), 0u);
            CHECK_EQ(svc.stats().decoders.suspends, before + 1);
            CHECK_EQ(svc.stats().contexts_live, 1u);
        }
        g.decode(id, annex_b(s.samples[i].avcc), s.samples[i].pts);
        take(version == 200 ? 5 : -1);
    }
    g.op(Op::Flush, id);
    take(version == 200 ? 5 : -1);
    g.op(Op::DestroyContext, id);
    return got;
}

uint64_t resident_bytes()
{
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return 0;
    return info.resident_size;
}

void check_stream(Codec codec, uint32_t w, uint32_t h)
{
    Stream s;
    REQUIRE(encode(codec, w, h, s));
    bool reordered = false;
    for (size_t i = 1; i < s.samples.size(); i++) reordered = reordered || s.samples[i].pts < s.samples[i - 1].pts;
    CHECK(reordered);  // B pictures: decode order is not display order
    const auto ref = reference(s, w, h);
    REQUIRE(ref.size() == static_cast<size_t>(kFrames));

    std::vector<Got> writes;
    std::vector<Got> to_cb;
    MediaCodecService svc(make_videotoolbox_factory(), [&](uint32_t handle, uint32_t ww, uint32_t hh,
                                                           std::shared_ptr<const van::services::media::Picture> pic) {
        if (handle != 5 || ww != w || hh != h) return false;
        Bytes image(i420_size(ww, hh));
        if (!pic->write_i420(image.data(), ww, hh)) return false;
        writes.push_back(Got{pic->pts, std::move(image)});
        return true;
    });
    const auto got = play(svc, codec, s, w, h, 100, nullptr, nullptr);
    REQUIRE(got.size() == static_cast<size_t>(kFrames));
    size_t k = 0;
    for (const auto& [pts, image] : ref) {
        CHECK_EQ(got[k].pts, pts);  // display order, the access unit's time stamp
        CHECK_EQ(fnv(got[k].image.data(), got[k].image.size()), fnv(image.data(), image.size()));
        // and close to the source: luma, and each chroma plane where it is
        const Bytes src = source_frame(static_cast<int>(pts / kFrameUs), w, h);
        const size_t ys = size_t{w} * h, cs = size_t{w / 2} * (h / 2);
        const double py = psnr(got[k].image.data(), src.data(), ys);
        const double pu = psnr(got[k].image.data() + ys, src.data() + ys, cs);
        const double pv = psnr(got[k].image.data() + ys + cs, src.data() + ys + cs, cs);
        if (k == 0) std::printf("%ux%u: PSNR Y %.1f, U %.1f, V %.1f dB\n", w, h, py, pu, pv);
        CHECK(py > 30.0);
        CHECK(pu > 30.0);
        CHECK(pv > 30.0);
        k++;
    }
    const ServiceStats st = svc.stats();
    CHECK_EQ(st.decoders.pictures, static_cast<uint64_t>(kFrames));
    CHECK_EQ(st.decoders.blanks, 0u);
    CHECK_EQ(st.decoders.errors, 0u);
    CHECK_EQ(st.images_to_guest, static_cast<uint64_t>(kFrames));

    // version 200: the same pictures into the colour buffer
    const auto got_cb = play(svc, codec, s, w, h, 200, &to_cb, &writes);
    REQUIRE(to_cb.size() == static_cast<size_t>(kFrames));
    k = 0;
    for (const auto& [pts, image] : ref) {
        CHECK_EQ(got_cb[k].pts, pts);
        CHECK_EQ(fnv(to_cb[k].image.data(), to_cb[k].image.size()), fnv(image.data(), image.size()));
        k++;
    }
    CHECK_EQ(svc.stats().images_to_color_buffer, static_cast<uint64_t>(kFrames));
    CHECK_EQ(videotoolbox_live_sessions(), 0u);
}

bool black(const Bytes& f, uint32_t w, uint32_t h)
{
    for (size_t i = 0; i < size_t{w} * h; i++) {
        if (f[i] != 16) return false;
    }
    return true;
}

}  // namespace

TEST(hardware_decode_reported)
{
    // Apple silicon decodes both in hardware; the service is offered on that
    CHECK(videotoolbox_hardware(Codec::H264));
    CHECK(videotoolbox_hardware(Codec::Hevc));
    CHECK(!videotoolbox_hardware(Codec::Vp8));
}

TEST(h264_matches_reference) { check_stream(Codec::H264, 320, 240); }

TEST(hevc_matches_reference) { check_stream(Codec::Hevc, 352, 288); }

TEST(h264_cropped_size)
{
    // 360 lines: coded as 368, cropped in the SPS
    check_stream(Codec::H264, 640, 360);
}

TEST(suspend_waits_for_a_key_frame)
{
    Stream s;
    REQUIRE(encode(Codec::H264, 320, 240, s));
    const auto ref = reference(s, 320, 240);
    REQUIRE(ref.size() == static_cast<size_t>(kFrames));
    // the second key frame in decode order
    int key2 = -1;
    for (size_t i = 1; i < s.samples.size(); i++) {
        if (s.samples[i].key) {
            key2 = static_cast<int>(i);
            break;
        }
    }
    REQUIRE(key2 > 2);
    MediaCodecService svc(make_videotoolbox_factory(), nullptr);
    const auto got = play(svc, Codec::H264, s, 320, 240, 100, nullptr, nullptr, 2);
    REQUIRE(got.size() == static_cast<size_t>(kFrames));  // every access unit still gets its picture
    std::vector<uint64_t> after;  // time stamps decoded from the second key frame on
    for (size_t i = static_cast<size_t>(key2); i < s.samples.size(); i++) after.push_back(s.samples[i].pts);
    size_t blanks = 0, k = 0;
    for (const auto& [pts, image] : ref) {
        CHECK_EQ(got[k].pts, pts);
        if (std::find(after.begin(), after.end(), pts) != after.end()) {
            CHECK_EQ(fnv(got[k].image.data(), got[k].image.size()), fnv(image.data(), image.size()));
        } else if (black(got[k].image, 320, 240)) {
            blanks++;
        }
        k++;
    }
    CHECK(blanks >= static_cast<size_t>(key2 - 2));
    CHECK(svc.stats().decoders.blanks >= static_cast<uint64_t>(key2 - 2));
    CHECK_EQ(svc.stats().suspends, 1u);
    CHECK_EQ(videotoolbox_live_sessions(), 0u);
}

TEST(create_destroy_100_times_no_leak)
{
    Stream s;
    REQUIRE(encode(Codec::H264, 320, 240, s));
    MediaCodecService svc(make_videotoolbox_factory(), nullptr);
    Stream few;
    few.sets = s.sets;
    few.samples.assign(s.samples.begin(), s.samples.begin() + 4);
    for (int i = 0; i < 10; i++) play(svc, Codec::H264, few, 320, 240, 100, nullptr, nullptr);  // warm up
    const uint64_t before = resident_bytes();
    for (int i = 0; i < 100; i++) {
        const auto got = play(svc, Codec::H264, few, 320, 240, 100, nullptr, nullptr);
        CHECK_EQ(got.size(), 4u);
        CHECK_EQ(videotoolbox_live_sessions(), 0u);
    }
    // a frame here is 115 KB: a leak of one per decoder would be 11 MB
    const uint64_t after = resident_bytes();
    CHECK(after < before + (8u << 20));
    const ServiceStats st = svc.stats();
    CHECK_EQ(st.contexts_created, 110u);
    CHECK_EQ(st.contexts_live, 0u);
    // the process's handle goes with live decoders: their sessions go too
    Guest g(svc, Codec::H264);
    const uint64_t id = g.init(100, 320, 240);
    for (const Bytes& set : s.sets) {
        Bytes au = {0, 0, 0, 1};
        au.insert(au.end(), set.begin(), set.end());
        g.decode(id, au, 0);
    }
    g.decode(id, annex_b(s.samples[0].avcc), s.samples[0].pts);
    CHECK_EQ(videotoolbox_live_sessions(), 1u);
    svc.close(1);
    CHECK_EQ(videotoolbox_live_sessions(), 0u);
}

namespace {

// An H.264 PPS NAL unit (Annex B) of `size` bytes: pps_id, sps_id 0, then
// 1 bits (no start code inside)
Bytes big_pps(uint32_t id, size_t size)
{
    std::vector<bool> bits;
    const auto ue = [&](uint32_t v) {
        const uint32_t code = v + 1;
        int n = 0;
        while ((code >> (n + 1)) != 0) n++;
        for (int i = 0; i < n; i++) bits.push_back(false);
        for (int i = n; i >= 0; i--) bits.push_back((code >> i) & 1);
    };
    ue(id);
    ue(0);
    while (bits.size() % 8) bits.push_back(true);
    Bytes au = {0, 0, 0, 1, 0x68};
    for (size_t i = 0; i < bits.size(); i += 8) {
        uint8_t b = 0;
        for (size_t j = 0; j < 8; j++) b = static_cast<uint8_t>(b << 1 | bits[i + j]);
        au.push_back(b);
    }
    au.resize(4 + size, 0xff);
    return au;
}

}  // namespace

// The parameter sets a decoder keeps are bounded: one over 64 KiB is
// refused, and so is each that would take them over 1 MiB (errors)
TEST(parameter_sets_bounded)
{
    Stream s;
    REQUIRE(encode(Codec::H264, 320, 240, s));
    MediaCodecService svc(make_videotoolbox_factory(), nullptr);
    Guest g(svc, Codec::H264);
    const uint64_t id = g.init(100, 320, 240);
    REQUIRE(id != 0);
    for (const Bytes& set : s.sets) {
        Bytes au = {0, 0, 0, 1};
        au.insert(au.end(), set.begin(), set.end());
        g.decode(id, au, 0);
    }
    g.decode(id, annex_b(s.samples[0].avcc), s.samples[0].pts);
    CHECK_EQ(svc.stats().decoders.errors, 0u);
    g.decode(id, big_pps(0, 100 << 10), 0);
    CHECK_EQ(svc.stats().decoders.errors, 1u);
    // 255 of 32 KiB: about 31 fit under 1 MiB with the stream's own
    for (uint32_t pps = 1; pps <= 255; pps++) g.decode(id, big_pps(pps, 32 << 10), 0);
    const uint64_t errors = svc.stats().decoders.errors;
    std::printf("parameter sets: %llu refused\n", static_cast<unsigned long long>(errors));
    CHECK(errors >= 1 + 255 - 32);
    CHECK(errors <= 1 + 255 - 30);
    g.op(Op::DestroyContext, id);
    CHECK_EQ(videotoolbox_live_sessions(), 0u);
}

// The pictures a factory's decoders keep are bounded by its budget: a
// guest that takes no pictures gets them all back (one per access unit,
// blank past the budget), at most 64 at a time
TEST(picture_memory_bounded)
{
    Stream s;
    REQUIRE(encode(Codec::H264, 320, 240, s));
    // 320x240 NV12 is 115200 bytes: two fit
    MediaCodecService svc(make_videotoolbox_factory(300000), nullptr);
    Guest g(svc, Codec::H264);
    const uint64_t id = g.init(100, 320, 240);
    REQUIRE(id != 0);
    for (const Bytes& set : s.sets) {
        Bytes au = {0, 0, 0, 1};
        au.insert(au.end(), set.begin(), set.end());
        g.decode(id, au, 0);
    }
    for (const Sample& smp : s.samples) g.decode(id, annex_b(smp.avcc), smp.pts);
    g.op(Op::Flush, id);
    size_t pictures = 0, with_pixels = 0;
    while (g.get(id, -1) > 0) {
        pictures++;
        with_pixels += !black(Bytes(g.at() + 4096, g.at() + 4096 + i420_size(320, 240)), 320, 240);
    }
    std::printf("budget: %zu pictures, %zu with pixels, %llu dropped\n", pictures, with_pixels,
                static_cast<unsigned long long>(svc.stats().decoders.dropped));
    CHECK_EQ(pictures, static_cast<size_t>(kFrames));
    CHECK(with_pixels >= 1 && with_pixels <= 2);
    CHECK(svc.stats().decoders.dropped >= static_cast<uint64_t>(kFrames - 2));
    // 4 x 24 access units, none taken: the newest 64 wait
    for (int round = 0; round < 4; round++) {
        for (const Sample& smp : s.samples) g.decode(id, annex_b(smp.avcc), smp.pts);
    }
    g.op(Op::Flush, id);
    pictures = 0;
    while (g.get(id, -1) > 0) pictures++;
    CHECK_EQ(pictures, 64u);
    g.op(Op::DestroyContext, id);
    CHECK_EQ(videotoolbox_live_sessions(), 0u);
}
