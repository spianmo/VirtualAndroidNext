// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host media codecs behind goldfish_address_space's media sub-device
// (services/README.md, Host media codecs): the stock image's
// c2.goldfish.{h264,hevc}.decoder (android.hardware.media.c2-service-goldfish,
// switched on by ro.boot.qemu.hwcodec.<family>=2) send every operation as a
// ping of their process's handle; MediaCodecService decodes those requests
// (the emulator's protocol: goldfish_media_utils.cpp, MediaH264Decoder.cpp
// of device/generic/goldfish) and runs them on a Decoder from a
// DecoderFactory: VideoToolbox on Apple hosts, a synthetic one for tests.
//
// Per client (the device's id of one codec process's media block), up to
// kMaxContexts decoders, each in a
// 1 MiB slot of the process's media block: parameters are u64 words at
// slot + 8n, results at slot + 256, the bitstream and a guest-memory image
// at slot + offset (a parameter; the guest gives 4096). Every offset and
// size is checked against the block: a bad request answers an error and
// touches nothing outside its slot's results and the block.
//
// Output: one picture per access unit that carries a picture (a decoded
// one, else a blank one with that access unit's time stamp: the guest's
// component finishes a work only with an image), in display order (each
// decoder holds back as many as the stream's reorder depth). A decoder of
// version 200 whose GetImage names a colour buffer has the picture written
// to that host colour buffer (I420, through the ColorBufferWriter); else
// it goes into guest memory as I420 (Y, then U, then V, width / 2 by
// height / 2 each).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "van/devices/goldfish/address_space.h"

namespace van::services::media {

// The guest's MediaCodecType.
enum class Codec : uint8_t { Vp8 = 0, Vp9 = 1, H264 = 2, Hevc = 3 };
// The guest's MediaOperation.
enum class Op : uint8_t {
    InitContext = 0,
    DestroyContext = 1,
    DecodeImage = 2,
    GetImage = 3,
    Flush = 4,
    Reset = 5,
    SendMetadata = 6,
};

inline constexpr uint32_t kMaxContexts = 32;      // 1 MiB slots of the block
inline constexpr uint64_t kSlotSize = uint64_t{1} << 20;
inline constexpr uint64_t kResultOffset = 256;    // results inside a slot
inline constexpr uint32_t kMaxDimension = 8192;   // largest width or height decoded
inline constexpr uint32_t kMaxReorder = 8;        // the guest components' output delay
// GetImage's results: an image's size in bytes, or these.
inline constexpr int32_t kNoDecodedFrame = -1;
inline constexpr int32_t kInitContextFailed = -2;

// Colour as ISO/IEC 23091-2 codes (2: unspecified); range 1 limited, 2 full.
struct ColorAspects {
    uint32_t primaries = 2;
    uint32_t transfer = 2;
    uint32_t matrix = 2;
    uint32_t range = 1;
};

// A picture in display order; the decoder keeps its pixels until it goes.
class Picture {
public:
    virtual ~Picture() = default;
    // Writes the picture as tight I420 of width x height (i420_size()
    // bytes at dst: Y, then U, then V, each width / 2 by height / 2): its
    // top left part, black where it is smaller. False if it cannot be read.
    virtual bool write_i420(uint8_t* dst, uint32_t width, uint32_t height) const = 0;

    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t pts = 0;
    ColorAspects color;
    bool blank = false;  // a stand-in for an access unit that gave no picture
};

inline size_t i420_size(uint32_t width, uint32_t height)
{
    return size_t{width} * height + 2 * (size_t{width / 2} * (height / 2));
}

// Fills width x height of tight I420 with black (limited range).
void fill_black_i420(uint8_t* dst, uint32_t width, uint32_t height);
// Tight I420 from planes: Y (y_stride) and either NV12's interleaved CbCr
// (uv_stride, v == nullptr) or separate U and V (uv_stride each), of a
// picture of pic_width x pic_height, into width x height (cropped or
// padded with black).
void copy_to_i420(uint8_t* dst, uint32_t width, uint32_t height, const uint8_t* y, size_t y_stride,
                  const uint8_t* u, const uint8_t* v, size_t uv_stride, uint32_t pic_width, uint32_t pic_height);

// A blank (black, limited range) picture of that size.
std::unique_ptr<Picture> blank_picture(uint32_t width, uint32_t height, uint64_t pts);

struct DecoderStats {
    uint64_t access_units = 0;  // with a picture
    uint64_t pictures = 0;      // decoded
    uint64_t blanks = 0;        // stand-ins (errors, no session yet, waiting for a key frame)
    uint64_t errors = 0;
    uint64_t session_resets = 0;  // sessions made again (format change, invalidated)
    uint64_t dropped = 0;         // pictures that lost their pixels or their place past the bounds
    uint64_t suspends = 0;        // suspend() calls the decoder served
};

// One guest decoder. Called with its context's lock held (one call at a time).
class Decoder {
public:
    virtual ~Decoder() = default;
    // One access unit (Annex B); false on a broken input. A parameter-set
    // only unit yields no picture.
    virtual bool decode(const uint8_t* data, size_t size, uint64_t pts) = 0;
    // End of the input (drain): every held picture becomes ready.
    virtual void flush() = 0;
    // The next picture in display order, or nullptr.
    virtual std::unique_ptr<Picture> take() = 0;
    // The guest pauses (van_vm_pause()): what holds host resources goes
    // (a hardware session; held pictures become blanks), made again at the
    // next decode, which shows pictures from the next key frame on.
    virtual void suspend() {}
    virtual DecoderStats stats() const = 0;
};

class DecoderFactory {
public:
    virtual ~DecoderFactory() = default;
    virtual bool supports(Codec codec) const = 0;
    // A decoder of a stream announced as width x height (the guest's
    // configuration; the bitstream's own size wins); nullptr if refused.
    virtual std::unique_ptr<Decoder> create(Codec codec, uint32_t width, uint32_t height) = 0;
    virtual const char* name() const = 0;
};

// The synthetic decoder (the protocol's tests and boots on hosts without
// a decoder): no decoding; one picture per access unit that has a slice
// (an H.264 or HEVC VCL NAL unit), of the announced size, in display order
// as a decoder holds it (the reorder depth of the stream's SPS; decode order
// before one), whose I420 byte i is synthetic_byte(pts, i); its suspend()
// only counts (DecoderStats::suspends).
std::unique_ptr<DecoderFactory> make_synthetic_factory();
inline uint8_t synthetic_byte(uint64_t pts, size_t i) { return static_cast<uint8_t>(pts * 7 + i * 13 + (i >> 9)); }

#ifdef __APPLE__
// The pixels a VideoToolbox factory's decoders keep at most, together
// (pictures held for display order, waiting for GetImage, with a colour
// buffer's writer)
inline constexpr size_t kVideoToolboxPictureBytes = size_t{256} << 20;
// VideoToolbox (hardware where VTIsHardwareDecodeSupported says so): H.264
// and HEVC. A decoder keeps parameter sets of at most 64 KiB, 1 MiB in all
// (more is refused, an error), at most 16 pictures with pixels and 64 in
// all waiting for GetImage (the oldest lose their pixels, then their
// place: dropped), and a picture that would take its factory's decoders
// over picture_bytes takes the pixels of the ready ones (the oldest first),
// else comes out blank (dropped).
std::unique_ptr<DecoderFactory> make_videotoolbox_factory(size_t picture_bytes = kVideoToolboxPictureBytes);
// Whether this host decodes the codec in hardware.
bool videotoolbox_hardware(Codec codec);
// Live VideoToolbox sessions in the process (tests).
size_t videotoolbox_live_sessions();
#endif

struct ServiceStats {
    uint64_t contexts_created = 0;
    uint64_t contexts_live = 0;
    uint64_t contexts_refused = 0;  // bad parameters or over the limits
    uint64_t requests = 0;
    uint64_t bad_requests = 0;      // malformed, out of the block, unknown decoder
    uint64_t images_to_guest = 0;
    uint64_t images_to_color_buffer = 0;
    uint64_t color_buffer_failures = 0;
    uint64_t suspends = 0;
    DecoderStats decoders;  // summed over the decoders that are gone and live
};

struct ServiceLimits {
    uint32_t live_contexts = 16;  // decoders at once, all clients (the guest's: 4 per codec)
};

class MediaCodecService final : public devices::goldfish::AddressSpaceMediaHost {
public:
    // Writes the picture as width x height I420 (Picture::write_i420())
    // into the host colour buffer `handle` (the guest's gralloc buffer of
    // that size) and returns once it is there; false if it could not. On
    // the pinging thread; the writer may keep the picture past its return
    // (a renderer's thread that is late).
    using ColorBufferWriter = std::function<bool(uint32_t handle, uint32_t width, uint32_t height,
                                                 std::shared_ptr<const Picture> picture)>;
    // One line; from any thread that pings, several at once.
    using LogFn = std::function<void(const std::string& line)>;

    using Limits = ServiceLimits;

    MediaCodecService(std::shared_ptr<DecoderFactory> factory, ColorBufferWriter writer, LogFn log = {},
                      Limits limits = {});
    ~MediaCodecService() override;
    MediaCodecService(const MediaCodecService&) = delete;
    MediaCodecService& operator=(const MediaCodecService&) = delete;

    void ping(uint64_t client, uint64_t metadata, uint8_t* block, uint64_t size) override;
    void close(uint64_t client) override;

    // The guest pauses: every decoder's suspend(). Any thread.
    void suspend();
    // Every context of every client goes (the run's end). Any thread.
    void close_all();

    ServiceStats stats() const;
    const DecoderFactory& factory() const { return *factory_; }

private:
    struct Context;
    using ContextPtr = std::shared_ptr<Context>;

    ContextPtr find(uint64_t client, uint64_t id);
    void init_context(uint64_t client, Codec codec, uint8_t* slot);
    void reset_context(Context& c, uint8_t* slot);
    void destroy_context(uint64_t client, uint64_t id);
    void decode(Context& c, uint8_t* slot, uint64_t slot_offset, uint64_t size);
    void get_image(Context& c, uint8_t* slot, uint64_t slot_offset, uint64_t size);
    std::unique_ptr<Decoder> make_decoder(Codec codec, uint32_t width, uint32_t height);
    void retire(std::vector<ContextPtr> gone);
    void bad(const char* what);

    std::shared_ptr<DecoderFactory> factory_;
    ColorBufferWriter writer_;
    LogFn log_;
    Limits limits_;

    mutable std::mutex mu_;
    std::unordered_map<uint64_t, std::unordered_map<uint64_t, ContextPtr>> clients_;  // the device's clients
    uint64_t next_id_ = 1;
    ServiceStats stats_;
    DecoderStats retired_;
    uint32_t bad_logged_ = 0;
};

}  // namespace van::services::media
