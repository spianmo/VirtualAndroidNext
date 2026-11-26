// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host media codecs' VideoToolbox decoders (media_codecs.h, Apple
// hosts): one VTDecompressionSession per guest decoder, made from the
// stream's in-band parameter sets (Annex B in, length-prefixed NAL units to
// VideoToolbox), decoding each access unit synchronously (the output comes
// before VTDecompressionSessionDecodeFrame returns) into NV12, and a
// reorder queue of the stream's depth for display order.
#include "van/services/media_codecs.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>

#include "media_bitstream.h"

namespace van::services::media {

namespace {

std::atomic<size_t> g_live_sessions{0};

constexpr size_t kMaxReady = 16;  // pictures with pixels waiting for GetImage before older ones go blank
constexpr size_t kMaxQueued = 64;  // pictures waiting for GetImage at all (blanks too): older ones go
// A parameter set's bytes at most (real ones are under 1 KiB), and those a
// decoder keeps in all
constexpr size_t kMaxParameterSet = 64 << 10;
constexpr size_t kMaxParameterSets = 1 << 20;
constexpr size_t kKeptFrameCopy = 4 << 20;  // the access unit's copy kept for the next one at most

// The pixels of the pictures a factory's decoders keep (held for display
// order, ready, with a colour buffer's writer), against its budget
struct PictureBudget {
    explicit PictureBudget(size_t l) : limit(l) {}
    const size_t limit;
    std::atomic<size_t> used{0};
};

size_t pixel_bytes(CVPixelBufferRef buf)
{
    size_t n = 0;
    if (CVPixelBufferIsPlanar(buf)) {
        for (size_t p = 0; p < CVPixelBufferGetPlaneCount(buf); p++)
            n += CVPixelBufferGetBytesPerRowOfPlane(buf, p) * CVPixelBufferGetHeightOfPlane(buf, p);
    } else {
        n = CVPixelBufferGetBytesPerRow(buf) * CVPixelBufferGetHeight(buf);
    }
    return std::max<size_t>(n, 1);
}

class VtPicture final : public Picture {
public:
    // Takes the buffer's reference and the bytes already counted in budget
    VtPicture(CVPixelBufferRef buf, std::shared_ptr<PictureBudget> budget, size_t bytes)
        : buf_(buf), budget_(std::move(budget)), bytes_(bytes)
    {
    }
    ~VtPicture() override
    {
        CVPixelBufferRelease(buf_);
        budget_->used.fetch_sub(bytes_);
    }
    VtPicture(const VtPicture&) = delete;
    VtPicture& operator=(const VtPicture&) = delete;

    bool write_i420(uint8_t* dst, uint32_t w, uint32_t h) const override
    {
        if (CVPixelBufferLockBaseAddress(buf_, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return false;
        bool ok = false;
        if (CVPixelBufferIsPlanar(buf_) && CVPixelBufferGetPlaneCount(buf_) == 2) {
            const auto* y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf_, 0));
            const auto* uv = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buf_, 1));
            if (y && uv) {
                copy_to_i420(dst, w, h, y, CVPixelBufferGetBytesPerRowOfPlane(buf_, 0), uv, nullptr,
                             CVPixelBufferGetBytesPerRowOfPlane(buf_, 1),
                             static_cast<uint32_t>(CVPixelBufferGetWidthOfPlane(buf_, 0)),
                             static_cast<uint32_t>(CVPixelBufferGetHeightOfPlane(buf_, 0)));
                ok = true;
            }
        }
        CVPixelBufferUnlockBaseAddress(buf_, kCVPixelBufferLock_ReadOnly);
        return ok;
    }

private:
    CVPixelBufferRef buf_;
    std::shared_ptr<PictureBudget> budget_;
    size_t bytes_;
};

// One frame's output, filled by the callback (before DecodeFrame returns).
struct Pending {
    CVPixelBufferRef image = nullptr;
    OSStatus status = noErr;
    bool called = false;
};

void output_callback(void*, void* frame_ref, OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image,
                     CMTime, CMTime)
{
    auto* p = static_cast<Pending*>(frame_ref);
    if (!p) return;
    p->called = true;
    p->status = status;
    if (status == noErr && image && !(flags & kVTDecodeInfo_FrameDropped) &&
        CFGetTypeID(image) == CVPixelBufferGetTypeID()) {
        p->image = static_cast<CVPixelBufferRef>(CVPixelBufferRetain(static_cast<CVPixelBufferRef>(image)));
    }
}

using Bytes = std::vector<uint8_t>;

class VtDecoder final : public Decoder {
public:
    VtDecoder(Codec codec, uint32_t width, uint32_t height, std::shared_ptr<PictureBudget> budget)
        : codec_(codec), width_(width), height_(height), budget_(std::move(budget))
    {
    }
    ~VtDecoder() override { drop_session(); }
    VtDecoder(const VtDecoder&) = delete;
    VtDecoder& operator=(const VtDecoder&) = delete;

    bool decode(const uint8_t* data, size_t size, uint64_t pts) override
    {
        const auto nals = split_annex_b(data, size);
        if (nals.empty()) {
            stats_.errors++;
            return false;
        }
        std::vector<Nal> vcl;
        bool key = false, sets_changed = false;
        for (const Nal& n : nals) {
            if (codec_ == Codec::Hevc) {
                const int t = hevc::type(n);
                if (t == hevc::kVps || t == hevc::kSps || t == hevc::kPps) {
                    sets_changed = store_set(t, n) || sets_changed;
                } else if (hevc::vcl(t)) {
                    vcl.push_back(n);
                    key = key || hevc::irap(t);
                }
            } else {
                const int t = h264::type(n);
                if (t == h264::kSps || t == h264::kPps) {
                    sets_changed = store_set(t, n) || sets_changed;
                } else if (h264::vcl(t)) {
                    vcl.push_back(n);
                    key = key || t == h264::kSliceIdr;
                }
            }
        }
        if (vcl.empty()) return true;  // parameter sets only: no picture
        stats_.access_units++;
        if (sets_changed || !session_) {
            if (!make_session()) {
                stats_.errors++;
                push(blank(pts));
                return false;
            }
        }
        if (need_key_) {
            if (!key) {
                push(blank(pts));
                return true;
            }
            need_key_ = false;
        }
        Pending out;
        OSStatus st = decode_frame(vcl, pts, out);
        if (st == kVTInvalidSessionErr) {
            // iOS takes the hardware away in the background: a new session,
            // pictures again from a key frame
            if (out.image) CVPixelBufferRelease(out.image);
            out = Pending{};
            drop_session();
            stats_.session_resets++;
            if (!make_session() || !key) {
                need_key_ = session_ != nullptr;
                push(blank(pts));
                return true;
            }
            st = decode_frame(vcl, pts, out);
        }
        if (frame_.capacity() > kKeptFrameCopy) Bytes().swap(frame_);  // a large access unit's copy goes
        if (st != noErr || !out.image) {
            if (out.image) CVPixelBufferRelease(out.image);
            stats_.errors++;
            push(blank(pts));
            return false;
        }
        stats_.pictures++;
        const size_t bytes = pixel_bytes(out.image);
        if (!reserve(bytes)) {
            // over the budget even without the ready pictures' pixels: this
            // one keeps its place without its own
            CVPixelBufferRelease(out.image);
            stats_.dropped++;
            push(blank(pts));
            return true;
        }
        auto pic = std::make_unique<VtPicture>(out.image, budget_, bytes);
        pic->width = static_cast<uint32_t>(CVPixelBufferGetWidth(out.image));
        pic->height = static_cast<uint32_t>(CVPixelBufferGetHeight(out.image));
        pic->pts = pts;
        pic->color = info_.color;
        push(std::move(pic));
        return true;
    }

    void flush() override
    {
        if (session_) VTDecompressionSessionWaitForAsynchronousFrames(session_);
        drain_held();
    }

    std::unique_ptr<Picture> take() override
    {
        if (ready_.empty()) return nullptr;
        auto p = std::move(ready_.front());
        ready_.pop_front();
        return p;
    }

    void suspend() override
    {
        stats_.suspends++;
        drop_session();
        // held pictures keep their place in the display order, without pixels
        for (auto& p : held_) p = blank(p->pts);
        for (auto& p : ready_) p = blank(p->pts);
        need_key_ = true;
    }

    DecoderStats stats() const override { return stats_; }

private:
    std::unique_ptr<Picture> blank(uint64_t pts)
    {
        stats_.blanks++;
        return blank_picture(width_, height_, pts);
    }

    // Keeps the newest set of each id; true if it differs from the one kept.
    // A set over kMaxParameterSet, or one that would take the kept sets over
    // kMaxParameterSets, is refused (an error).
    bool store_set(int type, const Nal& n)
    {
        if (n.size > kMaxParameterSet) {
            stats_.errors++;
            return false;
        }
        int id = 0;
        if (codec_ == Codec::Hevc) {
            if (type == hevc::kVps) {
                id = n.size > 2 ? n.data[2] >> 4 : 0;
            } else if (type == hevc::kSps) {
                SpsInfo s;
                if (!parse_hevc_sps(n, s)) return false;
                id = static_cast<int>(s.id);
            } else {
                id = hevc_pps_id(n);
            }
        } else if (type == h264::kSps) {
            SpsInfo s;
            if (!parse_h264_sps(n, s)) return false;
            id = static_cast<int>(s.id);
        } else {
            id = h264_pps_id(n);
        }
        if (id < 0) return false;
        auto& m = sets_[type];
        auto it = m.find(id);
        const size_t old = it != m.end() ? it->second.size() : 0;
        if (it != m.end() && old == n.size && std::equal(n.data, n.data + n.size, it->second.begin())) return false;
        if (sets_bytes_ - old + n.size > kMaxParameterSets) {
            stats_.errors++;
            return false;
        }
        if (type == (codec_ == Codec::Hevc ? hevc::kSps : h264::kSps)) last_sps_ = id;
        m[id] = Bytes(n.data, n.data + n.size);
        sets_bytes_ = sets_bytes_ - old + n.size;
        return true;
    }

    // Counts a new picture's pixels in the budget, after turning ready
    // pictures (the oldest first) blank while they do not fit; false if
    // they still do not
    bool reserve(size_t bytes)
    {
        for (auto it = ready_.begin();; ++it) {
            size_t used = budget_->used.load();
            while (used + bytes <= budget_->limit) {
                if (budget_->used.compare_exchange_weak(used, used + bytes)) return true;
            }
            while (it != ready_.end() && (*it)->blank) ++it;
            if (it == ready_.end()) return false;
            *it = blank_picture(width_, height_, (*it)->pts);
            stats_.dropped++;
        }
    }

    bool make_session()
    {
        const int sps_type = codec_ == Codec::Hevc ? hevc::kSps : h264::kSps;
        const int pps_type = codec_ == Codec::Hevc ? hevc::kPps : h264::kPps;
        auto sps = sets_[sps_type].find(last_sps_);
        if (sps == sets_[sps_type].end() || sets_[pps_type].empty()) return false;
        if (codec_ == Codec::Hevc && sets_[hevc::kVps].empty()) return false;
        SpsInfo info;
        const Nal sps_nal{sps->second.data(), sps->second.size()};
        if (!(codec_ == Codec::Hevc ? parse_hevc_sps(sps_nal, info) : parse_h264_sps(sps_nal, info))) return false;
        std::vector<const uint8_t*> ptrs;
        std::vector<size_t> sizes;
        if (codec_ == Codec::Hevc) {
            for (auto& [id, b] : sets_[hevc::kVps]) {
                ptrs.push_back(b.data());
                sizes.push_back(b.size());
            }
        }
        ptrs.push_back(sps->second.data());
        sizes.push_back(sps->second.size());
        for (auto& [id, b] : sets_[pps_type]) {
            ptrs.push_back(b.data());
            sizes.push_back(b.size());
        }
        CMVideoFormatDescriptionRef fmt = nullptr;
        OSStatus st = codec_ == Codec::Hevc
                          ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(kCFAllocatorDefault, ptrs.size(),
                                                                                ptrs.data(), sizes.data(), 4,
                                                                                nullptr, &fmt)
                          : CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault, ptrs.size(),
                                                                                ptrs.data(), sizes.data(), 4, &fmt);
        if (st != noErr || !fmt) return false;
        if (session_ && VTDecompressionSessionCanAcceptFormatDescription(session_, fmt)) {
            CFRelease(format_);
            format_ = fmt;
            info_ = info;
            reorder_ = info.reorder;
            return true;
        }
        if (session_) {
            // a new stream: what the old one holds goes out first
            drain_held();
            drop_session();
            stats_.session_resets++;
        }
        const int32_t pixel = info.color.range == 2 ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                                                    : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        CFNumberRef pixel_number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &pixel);
        const void* keys[] = {kCVPixelBufferPixelFormatTypeKey};
        const void* values[] = {pixel_number};
        CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1,
                                                   &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFRelease(pixel_number);
        VTDecompressionOutputCallbackRecord cb{output_callback, this};
        VTDecompressionSessionRef session = nullptr;
        st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, nullptr, attrs, &cb, &session);
        CFRelease(attrs);
        if (st != noErr || !session) {
            CFRelease(fmt);
            return false;
        }
        session_ = session;
        format_ = fmt;
        info_ = info;
        reorder_ = info.reorder;
        g_live_sessions++;
        return true;
    }

    void drop_session()
    {
        if (session_) {
            VTDecompressionSessionWaitForAsynchronousFrames(session_);
            VTDecompressionSessionInvalidate(session_);
            CFRelease(session_);
            session_ = nullptr;
            g_live_sessions--;
        }
        if (format_) {
            CFRelease(format_);
            format_ = nullptr;
        }
    }

    OSStatus decode_frame(const std::vector<Nal>& vcl, uint64_t pts, Pending& out)
    {
        size_t total = 0;
        for (const Nal& n : vcl) total += 4 + n.size;
        frame_.resize(total);
        size_t at = 0;
        for (const Nal& n : vcl) {
            const auto len = static_cast<uint32_t>(n.size);
            frame_[at] = static_cast<uint8_t>(len >> 24);
            frame_[at + 1] = static_cast<uint8_t>(len >> 16);
            frame_[at + 2] = static_cast<uint8_t>(len >> 8);
            frame_[at + 3] = static_cast<uint8_t>(len);
            std::copy(n.data, n.data + n.size, frame_.begin() + static_cast<ptrdiff_t>(at + 4));
            at += 4 + n.size;
        }
        CMBlockBufferRef block = nullptr;
        OSStatus st = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, total, kCFAllocatorDefault,
                                                         nullptr, 0, total, kCMBlockBufferAssureMemoryNowFlag, &block);
        if (st != noErr) return st;
        st = CMBlockBufferReplaceDataBytes(frame_.data(), block, 0, total);
        CMSampleBufferRef sample = nullptr;
        const CMSampleTimingInfo timing{kCMTimeInvalid, CMTimeMake(static_cast<int64_t>(pts & INT64_MAX), 1000000),
                                        kCMTimeInvalid};
        if (st == noErr) {
            st = CMSampleBufferCreateReady(kCFAllocatorDefault, block, format_, 1, 1, &timing, 1, &total, &sample);
        }
        CFRelease(block);
        if (st != noErr) return st;
        VTDecodeInfoFlags info = 0;
        st = VTDecompressionSessionDecodeFrame(session_, sample, 0, &out, &info);
        CFRelease(sample);
        if (st == noErr && !out.called) {
            // the output is due before the call returns without the
            // asynchronous flag; a decoder that is late is waited for
            VTDecompressionSessionWaitForAsynchronousFrames(session_);
        }
        if (st == noErr && out.status != noErr) st = out.status;
        return st;
    }

    // Into display order: the smallest time stamp leaves once more than
    // the stream's reorder depth are held.
    void push(std::unique_ptr<Picture> p)
    {
        held_.push_back(std::move(p));
        while (held_.size() > reorder_) pop_held();
    }

    void pop_held()
    {
        auto it = std::min_element(held_.begin(), held_.end(),
                                   [](const auto& a, const auto& b) { return a->pts < b->pts; });
        ready_.push_back(std::move(*it));
        held_.erase(it);
        // the guest takes no pictures: the oldest with pixels keeps its
        // place without them, and past kMaxQueued the oldest goes
        size_t with_pixels = 0;
        for (const auto& r : ready_) with_pixels += !r->blank;
        if (with_pixels > kMaxReady) {
            for (auto& r : ready_) {
                if (!r->blank) {
                    r = blank_picture(width_, height_, r->pts);
                    stats_.dropped++;
                    break;
                }
            }
        }
        while (ready_.size() > kMaxQueued) {
            ready_.pop_front();
            stats_.dropped++;
        }
    }

    void drain_held()
    {
        while (!held_.empty()) pop_held();
    }

    Codec codec_;
    uint32_t width_, height_;
    std::shared_ptr<PictureBudget> budget_;
    std::map<int, std::map<int, Bytes>> sets_;  // NAL type -> id -> unit
    size_t sets_bytes_ = 0;                     // their bytes
    int last_sps_ = 0;
    CMVideoFormatDescriptionRef format_ = nullptr;
    VTDecompressionSessionRef session_ = nullptr;
    SpsInfo info_;
    uint32_t reorder_ = 0;
    bool need_key_ = false;
    std::vector<std::unique_ptr<Picture>> held_;
    std::deque<std::unique_ptr<Picture>> ready_;
    Bytes frame_;
    DecoderStats stats_;
};

class VtFactory final : public DecoderFactory {
public:
    explicit VtFactory(size_t picture_bytes) : budget_(std::make_shared<PictureBudget>(picture_bytes)) {}
    bool supports(Codec codec) const override { return codec == Codec::H264 || codec == Codec::Hevc; }
    std::unique_ptr<Decoder> create(Codec codec, uint32_t width, uint32_t height) override
    {
        if (!supports(codec)) return nullptr;
        return std::make_unique<VtDecoder>(codec, width, height, budget_);
    }
    const char* name() const override { return "VideoToolbox"; }

private:
    std::shared_ptr<PictureBudget> budget_;
};

}  // namespace

std::unique_ptr<DecoderFactory> make_videotoolbox_factory(size_t picture_bytes)
{
    return std::make_unique<VtFactory>(picture_bytes);
}

bool videotoolbox_hardware(Codec codec)
{
    switch (codec) {
    case Codec::H264: return VTIsHardwareDecodeSupported(kCMVideoCodecType_H264);
    case Codec::Hevc: return VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC);
    default: return false;
    }
}

size_t videotoolbox_live_sessions() { return g_live_sessions.load(); }

}  // namespace van::services::media
