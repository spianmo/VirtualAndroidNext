// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host media codecs' service (media_codecs.h): the requests of the
// guest's c2.goldfish.{h264,hevc}.decoder as goldfish_media_utils.cpp,
// MediaH264Decoder.cpp and MediaHevcDecoder.cpp of device/generic/goldfish
// send them (the layout only; no code of them), the pictures, the
// synthetic decoder.
#include "van/services/media_codecs.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <deque>

#include "media_bitstream.h"

namespace van::services::media {

namespace {

constexpr uint64_t kParamsEnd = kResultOffset + 64;  // the results' 8 words
constexpr uint64_t kParamPage = 4096;                // a slot's parameters and results

const char* codec_name(Codec c)
{
    switch (c) {
    case Codec::Vp8: return "VP8";
    case Codec::Vp9: return "VP9";
    case Codec::H264: return "H.264";
    case Codec::Hevc: return "HEVC";
    }
    return "?";
}

uint64_t param(const uint8_t* slot, unsigned n)
{
    uint64_t v = 0;
    std::memcpy(&v, slot + 8 * n, sizeof(v));
    return v;
}

template <typename T>
void result(uint8_t* slot, unsigned byte, T v)
{
    std::memcpy(slot + kResultOffset + byte, &v, sizeof(v));
}

void add(DecoderStats& to, const DecoderStats& s)
{
    to.access_units += s.access_units;
    to.pictures += s.pictures;
    to.blanks += s.blanks;
    to.errors += s.errors;
    to.session_resets += s.session_resets;
    to.dropped += s.dropped;
    to.suspends += s.suspends;
}

class BlankPicture final : public Picture {
public:
    bool write_i420(uint8_t* dst, uint32_t w, uint32_t h) const override
    {
        fill_black_i420(dst, w, h);
        return true;
    }
};

// ---- the synthetic decoder ----

class SyntheticPicture final : public Picture {
public:
    bool write_i420(uint8_t* dst, uint32_t w, uint32_t h) const override
    {
        if (w == width && h == height) {
            const size_t n = i420_size(w, h);
            for (size_t i = 0; i < n; i++) dst[i] = synthetic_byte(pts, i);
            return true;
        }
        std::vector<uint8_t> own(i420_size(width, height));
        for (size_t i = 0; i < own.size(); i++) own[i] = synthetic_byte(pts, i);
        const uint8_t* u = own.data() + size_t{width} * height;
        const uint8_t* v = u + size_t{width / 2} * (height / 2);
        copy_to_i420(dst, w, h, own.data(), width, u, v, width / 2, width, height);
        return true;
    }
};

class SyntheticDecoder final : public Decoder {
public:
    SyntheticDecoder(Codec codec, uint32_t width, uint32_t height) : codec_(codec), width_(width), height_(height) {}

    bool decode(const uint8_t* data, size_t size, uint64_t pts) override
    {
        const auto nals = split_annex_b(data, size);
        if (nals.empty()) {
            stats_.errors++;
            return false;
        }
        bool slice = false;
        for (const Nal& n : nals) {
            const int t = codec_ == Codec::Hevc ? hevc::type(n) : h264::type(n);
            SpsInfo sps;
            if (codec_ == Codec::Hevc ? (t == hevc::kSps && parse_hevc_sps(n, sps))
                                      : (t == h264::kSps && parse_h264_sps(n, sps))) {
                reorder_ = sps.reorder;  // the stream's depth, as a real decoder holds it
            }
            slice = slice || (codec_ == Codec::Hevc ? hevc::vcl(t) : h264::vcl(t));
        }
        if (!slice) return true;
        auto p = std::make_unique<SyntheticPicture>();
        p->width = width_;
        p->height = height_;
        p->pts = pts;
        held_.push_back(std::move(p));
        while (held_.size() > reorder_) release();
        stats_.access_units++;
        stats_.pictures++;
        return true;
    }
    void flush() override
    {
        while (!held_.empty()) release();
    }
    std::unique_ptr<Picture> take() override
    {
        if (ready_.empty()) return nullptr;
        auto p = std::move(ready_.front());
        ready_.pop_front();
        return p;
    }
    // no host resources: counted (the pause's tests)
    void suspend() override { stats_.suspends++; }
    DecoderStats stats() const override { return stats_; }

private:
    // the held picture of the smallest time stamp
    void release()
    {
        auto it = std::min_element(held_.begin(), held_.end(),
                                   [](const auto& a, const auto& b) { return a->pts < b->pts; });
        ready_.push_back(std::move(*it));
        held_.erase(it);
    }

    Codec codec_;
    uint32_t width_, height_;
    uint32_t reorder_ = 0;  // no SPS read: decode order
    std::vector<std::unique_ptr<Picture>> held_;
    std::deque<std::unique_ptr<Picture>> ready_;
    DecoderStats stats_;
};

class SyntheticFactory final : public DecoderFactory {
public:
    bool supports(Codec codec) const override { return codec == Codec::H264 || codec == Codec::Hevc; }
    std::unique_ptr<Decoder> create(Codec codec, uint32_t width, uint32_t height) override
    {
        if (!supports(codec)) return nullptr;
        return std::make_unique<SyntheticDecoder>(codec, width, height);
    }
    const char* name() const override { return "synthetic"; }
};

}  // namespace

void fill_black_i420(uint8_t* dst, uint32_t width, uint32_t height)
{
    const size_t y = size_t{width} * height;
    std::memset(dst, 16, y);
    std::memset(dst + y, 128, 2 * (size_t{width / 2} * (height / 2)));
}

void copy_to_i420(uint8_t* dst, uint32_t width, uint32_t height, const uint8_t* y, size_t y_stride,
                  const uint8_t* u, const uint8_t* v, size_t uv_stride, uint32_t pic_width, uint32_t pic_height)
{
    const uint32_t cw = std::min(width, pic_width), ch = std::min(height, pic_height);
    for (uint32_t r = 0; r < height; r++) {
        uint8_t* d = dst + size_t{r} * width;
        if (r < ch) {
            std::memcpy(d, y + r * y_stride, cw);
            std::memset(d + cw, 16, width - cw);
        } else {
            std::memset(d, 16, width);
        }
    }
    const uint32_t dw = width / 2, dh = height / 2;
    const uint32_t sw = std::min(dw, (pic_width + 1) / 2), sh = std::min(dh, (pic_height + 1) / 2);
    uint8_t* du = dst + size_t{width} * height;
    uint8_t* dv = du + size_t{dw} * dh;
    for (uint32_t r = 0; r < dh; r++) {
        uint8_t* ru = du + size_t{r} * dw;
        uint8_t* rv = dv + size_t{r} * dw;
        if (r < sh) {
            if (v) {
                std::memcpy(ru, u + r * uv_stride, sw);
                std::memcpy(rv, v + r * uv_stride, sw);
            } else {
                const uint8_t* s = u + r * uv_stride;
                for (uint32_t x = 0; x < sw; x++) {
                    ru[x] = s[2 * x];
                    rv[x] = s[2 * x + 1];
                }
            }
            std::memset(ru + sw, 128, dw - sw);
            std::memset(rv + sw, 128, dw - sw);
        } else {
            std::memset(ru, 128, dw);
            std::memset(rv, 128, dw);
        }
    }
}

std::unique_ptr<Picture> blank_picture(uint32_t width, uint32_t height, uint64_t pts)
{
    auto p = std::make_unique<BlankPicture>();
    p->width = width;
    p->height = height;
    p->pts = pts;
    p->blank = true;
    return p;
}

std::unique_ptr<DecoderFactory> make_synthetic_factory() { return std::make_unique<SyntheticFactory>(); }

// ---- the service ----

struct MediaCodecService::Context {
    std::mutex mu;
    uint64_t client = 0;
    uint64_t id = 0;
    Codec codec = Codec::H264;
    uint32_t version = 100;  // 100: images to guest memory; 200: to host colour buffers
    uint32_t width = 0, height = 0;
    std::unique_ptr<Decoder> decoder;  // null: every access unit gets a blank
    std::deque<std::unique_ptr<Picture>> blanks;  // without a decoder
    DecoderStats own;                             // without a decoder
    ColorAspects metadata;                        // SendMetadata's, for unspecified fields
    uint64_t to_guest = 0, to_color_buffer = 0, cb_failures = 0;

    DecoderStats stats() const
    {
        DecoderStats s = own;
        if (decoder) add(s, decoder->stats());
        return s;
    }
};

MediaCodecService::MediaCodecService(std::shared_ptr<DecoderFactory> factory, ColorBufferWriter writer, LogFn log,
                                     Limits limits)
    : factory_(std::move(factory)), writer_(std::move(writer)), log_(std::move(log)), limits_(limits)
{
}

MediaCodecService::~MediaCodecService() { close_all(); }

void MediaCodecService::bad(const char* what)
{
    std::lock_guard lock(mu_);
    stats_.bad_requests++;
    if (log_ && bad_logged_ < 16) {
        bad_logged_++;
        log_(std::string("media: bad request: ") + what);
    }
}

MediaCodecService::ContextPtr MediaCodecService::find(uint64_t client, uint64_t id)
{
    std::lock_guard lock(mu_);
    auto h = clients_.find(client);
    if (h == clients_.end()) return nullptr;
    auto c = h->second.find(id);
    return c == h->second.end() ? nullptr : c->second;
}

std::unique_ptr<Decoder> MediaCodecService::make_decoder(Codec codec, uint32_t width, uint32_t height)
{
    if (!factory_->supports(codec)) return nullptr;
    return factory_->create(codec, width, height);
}

void MediaCodecService::ping(uint64_t client, uint64_t metadata, uint8_t* block, uint64_t size)
{
    const auto type = static_cast<uint8_t>(metadata >> 56);
    const uint64_t slot_index = (metadata >> 8) & 0xff;
    const auto op = static_cast<uint8_t>(metadata & 0xff);
    {
        std::lock_guard lock(mu_);
        stats_.requests++;
    }
    const uint64_t slot_offset = slot_index * kSlotSize;
    if (!block || slot_index >= kMaxContexts || slot_offset + kParamPage > size) {
        bad("slot outside the block");
        return;
    }
    if ((metadata >> 40) & 0xffff) {
        bad("unknown metadata bits");
        return;
    }
    uint8_t* slot = block + slot_offset;
    if (type != static_cast<uint8_t>(Codec::H264) && type != static_cast<uint8_t>(Codec::Hevc)) {
        // VP8/VP9 (another parameter layout) are not served
        bad("codec type not served");
        return;
    }
    const auto codec = static_cast<Codec>(type);
    if (op == static_cast<uint8_t>(Op::InitContext)) {
        init_context(client, codec, slot);
        return;
    }
    if (op > static_cast<uint8_t>(Op::SendMetadata)) {
        bad("unknown operation");
        return;
    }
    const uint64_t id = param(slot, 0);
    if (op == static_cast<uint8_t>(Op::DestroyContext)) {
        destroy_context(client, id);
        return;
    }
    ContextPtr c = find(client, id);
    if (!c || c->codec != codec) {
        bad("no such decoder");
        // what the guest reads back: its input consumed (it would send the
        // rest again), no picture
        if (op == static_cast<uint8_t>(Op::DecodeImage)) {
            result<uint64_t>(slot, 0, param(slot, 2));
            result<int32_t>(slot, 8, kInitContextFailed);
        } else if (op == static_cast<uint8_t>(Op::GetImage)) {
            result<int32_t>(slot, 0, kInitContextFailed);
        }
        return;
    }
    std::lock_guard lock(c->mu);
    switch (static_cast<Op>(op)) {
    case Op::DecodeImage:
        decode(*c, slot, slot_offset, size);
        break;
    case Op::GetImage:
        get_image(*c, slot, slot_offset, size);
        break;
    case Op::Flush:
        if (c->decoder) c->decoder->flush();
        break;
    case Op::Reset:
        reset_context(*c, slot);
        break;
    case Op::SendMetadata:
        // type, primaries, range, transfer (the container's defaults)
        c->metadata.primaries = static_cast<uint32_t>(param(slot, 2));
        c->metadata.range = static_cast<uint32_t>(param(slot, 3));
        c->metadata.transfer = static_cast<uint32_t>(param(slot, 4));
        break;
    default:
        break;
    }
}

void MediaCodecService::init_context(uint64_t client, Codec codec, uint8_t* slot)
{
    const auto version = static_cast<uint32_t>(param(slot, 0));
    const auto width = static_cast<uint32_t>(param(slot, 1));
    const auto height = static_cast<uint32_t>(param(slot, 2));
    result<uint64_t>(slot, 0, 0);  // no decoder, unless made below
    if ((version != 100 && version != 200) || !width || !height || width > kMaxDimension ||
        height > kMaxDimension) {
        std::lock_guard lock(mu_);
        stats_.contexts_refused++;
        if (log_ && bad_logged_ < 16) {
            bad_logged_++;
            log_("media: " + std::string(codec_name(codec)) + " decoder refused: version " +
                 std::to_string(version) + ", " + std::to_string(width) + "x" + std::to_string(height));
        }
        return;
    }
    auto c = std::make_shared<Context>();
    c->client = client;
    c->codec = codec;
    c->version = version;
    c->width = width;
    c->height = height;
    {
        std::lock_guard lock(mu_);
        auto& contexts = clients_[client];
        if (stats_.contexts_live >= limits_.live_contexts || contexts.size() >= kMaxContexts) {
            stats_.contexts_refused++;
            if (log_) log_("media: " + std::string(codec_name(codec)) + " decoder refused: " +
                           std::to_string(stats_.contexts_live) + " decoders live");
            if (contexts.empty()) clients_.erase(client);
            return;
        }
        c->id = next_id_++;
        contexts[c->id] = c;
        stats_.contexts_created++;
        stats_.contexts_live++;
    }
    // made outside the service's lock (a hardware session takes a while)
    {
        std::lock_guard lock(c->mu);
        c->decoder = make_decoder(codec, width, height);
    }
    result<uint64_t>(slot, 0, c->id);
    if (log_) {
        char line[192];
        std::snprintf(line, sizeof line, "media: %s decoder %" PRIu64 " %ux%u, %s, to %s%s", codec_name(codec), c->id,
                      width, height, factory_->name(), version == 200 ? "colour buffers" : "guest memory",
                      c->decoder ? "" : " (no decoder: blank pictures)");
        log_(line);
    }
}

void MediaCodecService::reset_context(Context& c, uint8_t* slot)
{
    const auto width = static_cast<uint32_t>(param(slot, 1));
    const auto height = static_cast<uint32_t>(param(slot, 2));
    if (!width || !height || width > kMaxDimension || height > kMaxDimension) {
        bad("reset to a bad size");
        return;
    }
    if (c.decoder) add(c.own, c.decoder->stats());
    c.decoder.reset();  // the old one goes first (a hardware session)
    c.blanks.clear();
    c.width = width;
    c.height = height;
    c.decoder = make_decoder(c.codec, width, height);
}

void MediaCodecService::decode(Context& c, uint8_t* slot, uint64_t slot_offset, uint64_t size)
{
    const uint64_t offset = param(slot, 1);
    const uint64_t bytes = param(slot, 2);
    const uint64_t pts = param(slot, 3);
    // the guest's input: past the slot's results, inside the block
    if (offset < kParamsEnd || offset > size - slot_offset || bytes > size - slot_offset - offset) {
        result<uint64_t>(slot, 0, bytes);
        result<int32_t>(slot, 8, -1);
        bad("input outside the block");
        return;
    }
    const uint8_t* data = slot + offset;
    bool ok = true;
    if (bytes) {
        if (c.decoder) {
            ok = c.decoder->decode(data, static_cast<size_t>(bytes), pts);
        } else {
            // no decoder: a blank for each access unit with a slice
            bool slice = false;
            for (const Nal& n : split_annex_b(data, static_cast<size_t>(bytes))) {
                slice = slice || (c.codec == Codec::Hevc ? hevc::vcl(hevc::type(n)) : h264::vcl(h264::type(n)));
            }
            if (slice) {
                c.blanks.push_back(blank_picture(c.width, c.height, pts));
                c.own.access_units++;
                c.own.blanks++;
                if (c.blanks.size() > 16) {
                    c.blanks.pop_front();
                    c.own.dropped++;
                }
            }
        }
    }
    result<uint64_t>(slot, 0, bytes);  // always all of it: the guest sends the rest again otherwise
    result<int32_t>(slot, 8, ok ? 0 : -1);
}

void MediaCodecService::get_image(Context& c, uint8_t* slot, uint64_t slot_offset, uint64_t size)
{
    const uint64_t offset = param(slot, 1);
    int32_t cb = -1;
    std::memcpy(&cb, slot + 16, sizeof(cb));  // the guest's colour buffer id (version 200), else -1
    const uint32_t w = c.width, h = c.height;
    const size_t bytes = i420_size(w, h);
    const bool to_cb = c.version == 200 && cb > 0 && writer_;
    if (!to_cb && (offset < kParamsEnd || offset > size - slot_offset || bytes > size - slot_offset - offset)) {
        // checked before a picture is taken: it stays for a later GetImage
        result<int32_t>(slot, 0, kNoDecodedFrame);
        bad("image outside the block");
        return;
    }
    std::unique_ptr<Picture> pic;
    if (c.decoder) {
        pic = c.decoder->take();
    } else if (!c.blanks.empty()) {
        pic = std::move(c.blanks.front());
        c.blanks.pop_front();
    }
    if (!pic) {
        result<int32_t>(slot, 0, kNoDecodedFrame);
        return;
    }
    const uint64_t pts = pic->pts;
    ColorAspects col = pic->color;
    bool written = false;
    if (to_cb) {
        written = writer_(static_cast<uint32_t>(cb), w, h, std::shared_ptr<const Picture>(std::move(pic)));
        if (written) {
            c.to_color_buffer++;
        } else {
            c.cb_failures++;
        }
    } else {
        written = pic->write_i420(slot + offset, w, h);
        if (written) c.to_guest++;
    }
    // the picture's work finishes in the guest also when it was not written
    // (a colour buffer that went away): its time stamp, the stream's colour
    if (col.primaries == 2) col.primaries = c.metadata.primaries ? c.metadata.primaries : 2;
    if (col.transfer == 2) col.transfer = c.metadata.transfer ? c.metadata.transfer : 2;
    result<int32_t>(slot, 0, static_cast<int32_t>(bytes));
    result<uint32_t>(slot, 8, w);
    result<uint32_t>(slot, 16, h);
    result<uint64_t>(slot, 24, pts);
    result<uint32_t>(slot, 32, col.primaries);
    result<uint32_t>(slot, 40, col.range);
    result<uint32_t>(slot, 48, col.transfer);
    result<uint32_t>(slot, 56, col.matrix);
}

void MediaCodecService::retire(std::vector<ContextPtr> gone)
{
    for (auto& c : gone) {
        DecoderStats s;
        uint64_t to_guest = 0, to_cb = 0, failures = 0;
        {
            // after a request of it that still runs
            std::lock_guard lock(c->mu);
            s = c->stats();
            to_guest = c->to_guest;
            to_cb = c->to_color_buffer;
            failures = c->cb_failures;
            c->decoder.reset();
            c->blanks.clear();
        }
        {
            std::lock_guard lock(mu_);
            add(retired_, s);
            stats_.images_to_guest += to_guest;
            stats_.images_to_color_buffer += to_cb;
            stats_.color_buffer_failures += failures;
            stats_.contexts_live--;
        }
        if (log_) {
            char line[256];
            std::snprintf(line, sizeof line,
                          "media: %s decoder %" PRIu64 " gone: %" PRIu64 " pictures, %" PRIu64 " blanks, %" PRIu64
                          " errors, %" PRIu64 " session resets, %" PRIu64 " dropped; %" PRIu64
                          " to colour buffers (%" PRIu64 " failed), %" PRIu64 " to guest memory",
                          codec_name(c->codec), c->id, s.pictures, s.blanks, s.errors, s.session_resets, s.dropped,
                          to_cb, failures, to_guest);
            log_(line);
        }
    }
}

void MediaCodecService::destroy_context(uint64_t client, uint64_t id)
{
    std::vector<ContextPtr> gone;
    {
        std::lock_guard lock(mu_);
        auto h = clients_.find(client);
        if (h != clients_.end()) {
            auto c = h->second.find(id);
            if (c != h->second.end()) {
                gone.push_back(c->second);
                h->second.erase(c);
            }
            if (h->second.empty()) clients_.erase(h);
        }
    }
    if (gone.empty()) {
        bad("destroy of no such decoder");
        return;
    }
    retire(std::move(gone));
}

void MediaCodecService::close(uint64_t client)
{
    std::vector<ContextPtr> gone;
    {
        std::lock_guard lock(mu_);
        auto h = clients_.find(client);
        if (h == clients_.end()) return;
        for (auto& [id, c] : h->second) gone.push_back(c);
        clients_.erase(h);
    }
    retire(std::move(gone));
}

void MediaCodecService::close_all()
{
    std::vector<ContextPtr> gone;
    {
        std::lock_guard lock(mu_);
        for (auto& [client, contexts] : clients_) {
            for (auto& [id, c] : contexts) gone.push_back(c);
        }
        clients_.clear();
    }
    retire(std::move(gone));
}

void MediaCodecService::suspend()
{
    std::vector<ContextPtr> live;
    {
        std::lock_guard lock(mu_);
        stats_.suspends++;
        for (auto& [client, contexts] : clients_) {
            for (auto& [id, c] : contexts) live.push_back(c);
        }
    }
    for (auto& c : live) {
        std::lock_guard lock(c->mu);
        if (c->decoder) c->decoder->suspend();
    }
}

ServiceStats MediaCodecService::stats() const
{
    std::vector<ContextPtr> live;
    ServiceStats s;
    {
        std::lock_guard lock(mu_);
        s = stats_;
        s.decoders = retired_;
        for (const auto& [client, contexts] : clients_) {
            for (const auto& [id, c] : contexts) live.push_back(c);
        }
    }
    for (auto& c : live) {
        std::lock_guard lock(c->mu);
        add(s.decoders, c->stats());
        s.images_to_guest += c->to_guest;
        s.images_to_color_buffer += c->to_color_buffer;
        s.color_buffer_failures += c->cb_failures;
    }
    return s;
}

}  // namespace van::services::media
