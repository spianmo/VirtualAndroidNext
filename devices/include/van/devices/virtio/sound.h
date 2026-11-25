// SPDX-License-Identifier: GPL-2.0-or-later
//
// virtio-snd (virtio 1.2, section 5.14), device ID 25, as the stock
// emulator's board has it from API 33 on: one PCM output stream (id 0)
// and one input stream (id 1) of one function group, which the guest's
// driver (Linux sound/virtio) makes card 0, device 0 (pcmC0D0p and
// pcmC0D0c), the device the image's audio HAL opens; S16 interleaved at
// 8000, 11025, 16000, 22050, 32000, 44100 or 48000 Hz, 1 or 2 channels.
// No jacks, channel maps or control elements (VIRTIO_SND_F_CTLS is not
// offered): the driver and the HAL do without them, as on the stock board.
//
//  - Control queue: PCM_INFO, PCM_SET_PARAMS, PREPARE, START, STOP and
//    RELEASE are answered at once (the driver waits 1 s for each); a
//    malformed request, a stream or item that does not exist (every jack
//    and channel map), a SET_PARAMS buffer over snd::kBufferBytesMax or a
//    command in the wrong state get BAD_MSG, an
//    unsupported format, rate, channel count or feature NOT_SUPP, the
//    control elements' and unknown commands NOT_SUPP.
//  - Event queue: its buffers stay with the driver (no event ever: no
//    jacks, no xrun or period events, no shared memory).
//  - TX and RX: an I/O message ({le32 stream_id}, the frames, then a
//    device-writable {le32 status, le32 latency_bytes} at the end) of a
//    stream with parameters waits in that stream's queue; one of an unknown
//    stream, of the other direction's, of a stream without parameters or
//    with more frames' bytes than the stream's buffer (SET_PARAMS) is
//    answered BAD_MSG at once. A running stream completes its messages at
//    real time (pacing, below); STOP keeps them; PREPARE, SET_PARAMS and
//    RELEASE complete every one still queued (output: not played; input:
//    silence) before they answer, as the specification requires of
//    RELEASE. Every RX message gets its whole buffer (data, the rest
//    silence) and the status at its end.
//
// Pacing (ported from the previous VirtualAndroid project's
// hw/android/va_audio.c, and fitted to the image's tinyalsa audio HAL,
// whose threads keep to the guest's monotonic clock): the guest's ALSA
// position follows the completions, so they keep to the Clock. A running
// stream's cursor is its start time plus the frames it completed; an
// output message completes when its end is reached (Options::out_lead_ms
// ahead of that: 0, a DAC at real time), an input message
// Options::in_lead_ms before its end (20 ms: the HAL reads on its own clock
// from before the stream's start and tolerates 3 ms of lateness), and an
// input stream of the host's begins with Options::in_preroll_ms of silence
// (30 ms: the lead and the host's audio quantum), so the host's frames it
// reads have been captured by then. The guest's last queued message is
// held (Options::hold_ms at most past its time) until it queues another:
// given back, it would make the guest's ALSA see an xrun (playback
// drained, capture full) and restart the stream, where a slow guest only
// falls behind. A stream whose next message came due more than
// Options::gap_ms before now (the guest supplied no buffers: an underrun
// of the output, an overrun of the input; a message longer than the gap,
// up to the driver's 80 ms periods, is due only at its end, so it never
// counts as one) starts again from now instead of catching up in a
// burst, and an input stream then drops what the backend holds (stale
// capture) and begins with the pre-roll again. Completions are the
// Scheduler's timer callbacks; without a Scheduler they happen only at the
// guest's next notification (tests).
//
// The host (SoundBackend): a stream's START starts the backend's direction
// at its rate and channels; when the backend takes it, each completed
// output message's frames go to write() (what it does not take is dropped:
// the guest never waits for the host) and each input message's frames come
// from read() (the rest silence); when it does not (no backend, or it
// refuses), the device plays to and records paced silence. STOP and
// RELEASE stop the backend's direction Options::release_grace_ms later, so
// a stream that starts again in the same format (ALSA's recovery after an
// xrun: STOP, RELEASE, PREPARE, START; a pause) keeps the host's stream; a
// device reset or the transport's unbind stops it at once.
//
// Threads: queue notifications run under the transport lock (on its
// executor or the vCPU), the pacing timer on the Scheduler's thread, which
// takes the transport lock through bind()'s link. The backend is called
// with the transport lock held: it must not block and must not call into
// the device. The backend, the Clock and the Scheduler must outlive the
// device.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "van/devices/clock.h"
#include "van/devices/virtio/split_queue.h"
#include "van/devices/virtio/virtio.h"

namespace van::devices::virtio {

// The specification's values (virtio 1.2, section 5.14)
namespace snd {
inline constexpr unsigned kQueueControl = 0;
inline constexpr unsigned kQueueEvent = 1;
inline constexpr unsigned kQueueTx = 2;
inline constexpr unsigned kQueueRx = 3;
inline constexpr unsigned kFeatureCtls = 0;
// struct virtio_snd_config: jacks, streams, chmaps, controls
inline constexpr uint32_t kConfigSize = 16;

inline constexpr uint32_t kJackInfo = 0x0001;
inline constexpr uint32_t kJackRemap = 0x0002;
inline constexpr uint32_t kPcmInfo = 0x0100;
inline constexpr uint32_t kPcmSetParams = 0x0101;
inline constexpr uint32_t kPcmPrepare = 0x0102;
inline constexpr uint32_t kPcmRelease = 0x0103;
inline constexpr uint32_t kPcmStart = 0x0104;
inline constexpr uint32_t kPcmStop = 0x0105;
inline constexpr uint32_t kChmapInfo = 0x0200;
inline constexpr uint32_t kCtlInfo = 0x0300;
inline constexpr uint32_t kCtlTlvCommand = 0x0306;  // the last control element command

inline constexpr uint32_t kStatusOk = 0x8000;
inline constexpr uint32_t kStatusBadMsg = 0x8001;
inline constexpr uint32_t kStatusNotSupp = 0x8002;
inline constexpr uint32_t kStatusIoErr = 0x8003;

inline constexpr uint8_t kDirectionOutput = 0;
inline constexpr uint8_t kDirectionInput = 1;
inline constexpr uint8_t kFormatS16 = 5;  // VIRTIO_SND_PCM_FMT_S16
// VIRTIO_SND_PCM_RATE_*: index -> Hz (5512 .. 384000)
inline constexpr uint32_t kRates[] = {5512, 8000, 11025, 16000, 22050, 32000, 44100,
                                      48000, 64000, 88200, 96000, 176400, 192000, 384000};

// Sizes of the messages
inline constexpr uint32_t kHdrSize = 4;          // struct virtio_snd_hdr
inline constexpr uint32_t kQueryInfoSize = 16;   // struct virtio_snd_query_info
inline constexpr uint32_t kPcmInfoSize = 32;     // struct virtio_snd_pcm_info
inline constexpr uint32_t kPcmHdrSize = 8;       // struct virtio_snd_pcm_hdr
inline constexpr uint32_t kSetParamsSize = 24;   // struct virtio_snd_pcm_set_params
inline constexpr uint32_t kJackHdrSize = 8;      // struct virtio_snd_jack_hdr
inline constexpr uint32_t kXferSize = 4;         // struct virtio_snd_pcm_xfer
inline constexpr uint32_t kIoStatusSize = 8;     // struct virtio_snd_pcm_status

// This device's streams
inline constexpr uint32_t kStreamOutput = 0;
inline constexpr uint32_t kStreamInput = 1;
inline constexpr uint32_t kStreams = 2;
inline constexpr uint8_t kChannelsMin = 1;
inline constexpr uint8_t kChannelsMax = 2;
// The rates offered (bit i: kRates[i]): 8000, 11025, 16000, 22050, 32000,
// 44100, 48000, the range the host's audio takes
inline constexpr uint64_t kRatesOffered = 0xfe;
inline constexpr uint64_t kFormatsOffered = uint64_t{1} << kFormatS16;
// A stream's buffer (SET_PARAMS' buffer_bytes) at most: a second of the
// highest rate offered at the most channels, S16, in whole 64 KiB pages
// (the driver's is 160 ms of that, page-aligned)
static_assert(kRates[7] == 48000 && (kRatesOffered >> 8) == 0, "48000 Hz: the highest rate offered");
inline constexpr uint32_t kBufferBytesMax = (48000u * kChannelsMax * 2 + 0xffffu) & ~0xffffu;
}  // namespace snd

// The host's side of the guest's sound. Every call comes with the device's
// transport lock held: none may block or call into the device.
class SoundBackend {
public:
    virtual ~SoundBackend() = default;
    // A stream of the direction (snd::kDirectionOutput or Input) starts:
    // S16 frames of `channels` interleaved samples at `rate`; true when the
    // backend takes it (false: the device paces silence)
    virtual bool start(uint8_t direction, uint32_t rate, uint32_t channels) = 0;
    virtual void stop(uint8_t direction) = 0;
    // Output: up to `frames` frames the guest played; the frames taken
    virtual size_t write(const int16_t* pcm, size_t frames) = 0;
    // Input: up to `frames` frames for the guest; the frames given
    virtual size_t read(int16_t* pcm, size_t frames) = 0;
};

class VirtioSound final : public VirtioDevice {
public:
    struct Options {
        const Clock* clock = nullptr;      // required: the pacing's time
        Scheduler* scheduler = nullptr;    // the pacing's timer (null: tests)
        SoundBackend* backend = nullptr;   // null: paced silence
        int32_t out_lead_ms = 0;           // output completions ahead of real time (< 0: behind)
        int32_t in_lead_ms = 20;           // input completions ahead of real time (< 0: behind)
        uint32_t in_preroll_ms = 30;       // silence an input stream of the host's starts with
        uint32_t hold_ms = 200;            // the guest's last message held at most this long past its time (0: never)
        uint32_t gap_ms = 60;              // a cursor further behind starts again from now
        uint32_t release_grace_ms = 500;   // the backend's direction stopped this long after STOP/RELEASE
        uint16_t queue_size = 64;
    };
    // What a direction's streams moved (since the device was made)
    struct Counts {
        uint64_t starts = 0;
        uint64_t messages = 0;        // I/O messages completed (flushed ones included)
        uint64_t frames = 0;          // frames of the messages completed while running
        uint64_t host_frames = 0;     // of them, written to or read from the backend
        uint64_t dropped_frames = 0;  // output frames the backend did not take
        uint64_t silent_frames = 0;   // input frames the backend did not give (silence)
        uint64_t gaps = 0;            // restarts from now after an underrun or overrun
        uint64_t bad_messages = 0;    // I/O messages answered BAD_MSG
        uint64_t host_starts = 0;     // backend start() calls that took the stream
        uint64_t holds = 0;           // the guest's last message held past its time
        uint64_t late = 0;            // messages completed more than 10 ms after they were due
        uint64_t max_late_ns = 0;     // the latest of them
    };

    explicit VirtioSound(Options options);
    ~VirtioSound() override;
    VirtioSound(const VirtioSound&) = delete;
    VirtioSound& operator=(const VirtioSound&) = delete;

    uint32_t device_id() const override { return kDeviceIdSound; }
    uint64_t device_features() const override { return 0; }
    unsigned num_queues() const override { return 4; }
    uint16_t queue_max_size(unsigned index) const override;
    uint32_t config_size() const override { return snd::kConfigSize; }
    void read_config(uint32_t offset, uint8_t* dst, uint32_t len) const override;
    void queue_notify(VirtioTransport& transport, unsigned index) override;
    void reset() override;
    void bind(VirtioHost* host) override;

    // A stream's (snd::kStreamOutput or Input) counts, its state and the
    // messages it holds; from any thread
    Counts counts(uint32_t stream) const;
    bool running(uint32_t stream) const;
    bool host_on(uint32_t stream) const;
    size_t queued(uint32_t stream) const;
    // The pacing now (the Scheduler's timer does this; tests without one)
    void service();

private:
    enum class State { Idle, Prepared, Running, Stopped };
    struct Message {
        DescriptorChain chain;
        uint32_t frames = 0;
    };
    struct Stream {
        uint8_t direction = 0;
        bool has_params = false;
        uint32_t buffer_bytes = 0;
        uint32_t period_bytes = 0;
        uint8_t channels = 0;
        uint32_t rate = 0;
        State state = State::Idle;
        std::deque<Message> queue;
        // the pacing cursor: origin_ns plus frames at rate
        uint64_t origin_ns = 0;
        uint64_t frames = 0;
        // the backend's direction: on, its format, when it stops (0: not pending)
        bool host = false;
        uint32_t host_rate = 0;
        uint8_t host_channels = 0;
        uint64_t host_stop_ns = 0;
        uint64_t preroll = 0;  // input: frames of silence before the host's
        uint64_t hold_since = 0;  // the last message held since (0: not held)
        Counts counts;
        uint32_t frame_bytes() const { return 2u * channels; }
    };

    bool locked(const std::function<void(VirtioTransport&)>& fn) const { return link_.run(fn); }
    void control(VirtioTransport& t);
    void io(VirtioTransport& t, unsigned queue);
    uint32_t command(VirtioTransport& t, const DescriptorChain& c, uint32_t code, std::vector<uint8_t>& payload);
    uint32_t pcm_info(const DescriptorChain& c, const GuestMemory& m, std::vector<uint8_t>& payload) const;
    uint32_t set_params(VirtioTransport& t, Stream& s, const uint8_t* req);
    void start_stream(Stream& s, uint64_t now);
    void stop_host(Stream& s);
    void schedule_host_stop(Stream& s, uint64_t now);
    void flush(VirtioTransport& t, Stream& s);
    void complete(VirtioTransport& t, Stream& s, const Message& m, bool played, uint32_t latency_bytes);
    void drain_input(Stream& s);
    void pace(VirtioTransport& t);
    void clear_streams();
    uint64_t frames_ns(const Stream& s, uint64_t frames) const;

    Options options_;
    VirtioHostLink link_;
    // Under the transport lock (or, unbound, the caller's only)
    Stream streams_[snd::kStreams];
    std::vector<int16_t> scratch_;
    std::vector<uint8_t> bytes_;
    Timer timer_;  // last: destroyed first
};

}  // namespace van::devices::virtio
