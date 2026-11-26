// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host's side of the guest's sound (van/vm.h, van_vm_audio_read() and
// van_vm_audio_write(); runtime/README.md, Host bridges): one ring of
// about 100 ms per direction between the guest's sound device and the
// host, real-time safe on the host's side (no lock, allocation or system
// call). The process has one (host_audio()): one guest per process.
//
// The sides of a direction:
//   OUT (the guest plays): the sound device writes (device_write()), the
//       host reads (host_read(), van_vm_audio_read()).
//   IN (the guest records): the host writes (host_write(),
//       van_vm_audio_write()), the sound device reads (device_read()).
// Each side of a direction is one thread at a time. The sound device
// starts and stops a direction's stream (start(), stop()): the embedder
// (the Android extension, for the run's van_vm_host) attaches at a run's
// start with the directions the host takes and a listener the stream
// changes go to, and detaches at its end, which stops every stream still
// on first (the balanced off). A direction the host does not take, or a
// stream that is off, moves nothing: the device plays to, or records,
// paced silence itself. Each start is a new stream: what a ring holds of
// the last one is never read as the new one's (the ring's generations).
// The board's virtio-snd reaches the rings through HostAudioBackend (its
// devices::virtio::SoundBackend), so the sound device's thread is the
// thread of its transport's queue work or of its pacing timer.
//
// The OUT ring's host side keeps the ring's fill (before each of the
// host's calls) near a target, so the sound the host plays is that much
// behind the device, not whatever the ring held when the host's engine
// started or drifted to (the device writes on the host's clock, the host's
// audio hardware reads on its own). The target is kOutTargetMs, or the
// host's largest call of the last 1 to 2 s plus kOutHeadroomMs when that is
// more (a host that asks for 21 ms a call needs more than 20 ms there),
// kOutMaxTargetMs at most: above the target by more than kOutBandMs, digital silence at the ring's
// head is skipped; a fill whose mean (over about a second) stays outside
// the band is corrected by one frame in 1000 at most (0.1 %: one frame
// more or less read, spread over the call by linear interpolation); a
// fill more than kOutResyncMs above the target (the host stalled or its
// engine started again) is cut to the target at once. Counted (out_stats()).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>

#include "van/devices/virtio/sound.h"

namespace van::runtime::audio {

enum Direction : int { kOut = 0, kIn = 1 };

// Streams the rings carry: S16 at 8000..48000 Hz, 1 or 2 channels
inline constexpr uint32_t kMinRate = 8000;
inline constexpr uint32_t kMaxRate = 48000;
inline constexpr uint32_t kMaxChannels = 2;
// A ring holds at most this much of its stream (rate * channels / 10 samples)
inline constexpr uint32_t kRingMs = 100;
// The OUT ring's fill the host side keeps to (see above)
inline constexpr uint32_t kOutTargetMs = 20;
inline constexpr uint32_t kOutHeadroomMs = 15;  // above the host's largest call
inline constexpr uint32_t kOutMaxTargetMs = 60;  // kRingMs - kOutResyncMs
inline constexpr uint32_t kOutBandMs = 5;
inline constexpr uint32_t kOutResyncMs = 40;
inline constexpr uint32_t kOutCorrectionPerFrames = 1000;  // at most one frame in this many

// A single-producer, single-consumer ring of int16 samples, of a fixed
// capacity (a power of two), filled up to a limit, for one stream at a
// time: every write and read names its stream's generation. The first
// write of a generation leaves what the ring holds of the last one to be
// skipped; a read of a generation the ring does not hold yet (or any
// more) reads nothing. Lock-free; no allocation after construction.
class Ring {
public:
    explicit Ring(size_t capacity_samples);
    Ring(const Ring&) = delete;
    Ring& operator=(const Ring&) = delete;

    size_t capacity() const { return mask_ + 1; }
    // The producer fills up to limit samples (at most the capacity); any
    // thread, takes effect at the next write
    void set_limit(size_t samples);
    // Producer: up to n samples of stream gen, as many as fit under the
    // limit, a whole multiple of unit; the number written
    size_t write(const int16_t* samples, size_t n, size_t unit, uint16_t gen);
    // Consumer: up to n samples of stream gen, a whole multiple of unit;
    // the number read
    size_t read(int16_t* samples, size_t n, size_t unit, uint16_t gen);
    // Samples of stream gen the consumer may read now
    size_t available(uint16_t gen) const;
    // Consumer: as read(), without taking them (peek) or without copying
    // them (skip)
    size_t peek(int16_t* samples, size_t n, size_t unit, uint16_t gen) const;
    size_t skip(size_t n, size_t unit, uint16_t gen);

private:
    static constexpr unsigned kGenShift = 48;
    static constexpr uint64_t kCountMask = (uint64_t{1} << kGenShift) - 1;

    std::unique_ptr<int16_t[]> buf_;
    size_t mask_;
    std::atomic<size_t> limit_;
    // samples written (low 48 bits) and the generation they are of (high
    // 16): published by the producer
    std::atomic<uint64_t> head_{0};
    std::atomic<uint64_t> tail_{0};     // samples read (consumer)
    std::atomic<uint64_t> discard_{0};  // where the head's generation begins
};

// The OUT ring's host side, since the last attach()
struct OutStats {
    uint64_t frames = 0;           // read by the host
    uint64_t short_frames = 0;     // asked for while on and not there (the host plays silence)
    uint64_t silence_skipped = 0;  // frames of digital silence skipped above the band
    uint64_t resync_frames = 0;    // frames cut above kOutResyncMs
    uint64_t dropped = 0;          // corrections: one frame more read
    uint64_t repeated = 0;         // corrections: one frame less read
    uint32_t fill_us = 0;          // the mean fill now (the last stream's)
    uint32_t max_fill_us = 0;      // the highest fill a read found
    uint32_t target_us = 0;        // the target now (the last stream's)
    uint32_t max_call_frames = 0;  // the host's largest call
};

class HostAudio {
public:
    // A stream started (on) or stopped: rate and channels of the started
    // one, 0 when it stops
    using Listener = void (*)(void* opaque, Direction dir, bool on, uint32_t rate, uint32_t channels);

    HostAudio();
    HostAudio(const HostAudio&) = delete;
    HostAudio& operator=(const HostAudio&) = delete;

    // The embedder, at a run's start: the directions the host takes (bit
    // 1 << Direction) and where the stream changes go (null: nowhere)
    void attach(unsigned directions, Listener listener, void* opaque);
    // ... at its end: every stream still on is stopped (the listener hears
    // it), then nothing reaches the host until the next attach()
    void detach();

    // The sound device (its thread): a stream of the direction starts;
    // true when the host takes it (the ring carries it), false when the
    // device paces silence itself (another format, a direction the host
    // does not take, no attach). A stream that is on is stopped first.
    bool start(Direction dir, uint32_t rate, uint32_t channels);
    void stop(Direction dir);
    // OUT: frames the guest played, as many as the ring takes; IN: frames
    // for the guest, as many as the host wrote (the device fills the rest
    // with silence). Whole frames of the stream's channels.
    size_t device_write(const int16_t* pcm, size_t frames);
    size_t device_read(int16_t* pcm, size_t frames);

    // The host (van/vm.h): real-time safe, one thread per direction. Frames
    // of channels samples (the stream's, as the listener told it); 0
    // without a stream of the direction or with other channels.
    size_t host_read(int16_t* pcm, size_t frames, uint32_t channels);
    size_t host_write(const int16_t* pcm, size_t frames, uint32_t channels);

    // Whether a stream of the direction is on (for tests and logs)
    bool streaming(Direction dir) const;
    // The OUT ring's host side (any thread; relaxed counts)
    OutStats out_stats() const;

private:
    struct Stream {
        Stream();
        Ring ring;
        // generation << 8 | on (0x80) | channels: what the host's side and
        // the device's copies go by
        std::atomic<uint64_t> state{0};
        std::atomic<uint32_t> rate{0};  // the stream's, stored before its state
        uint64_t generation = 0;  // under mu_
    };
    // The OUT ring's host side (its one thread): the stream it paces, the
    // mean fill (frames), the correction's credit, the host's largest calls
    // (this window's, the last one's; a window is a second of frames), a
    // scratch of one ring
    struct OutPacer {
        OutPacer();
        uint16_t gen = 0;
        bool known = false;
        bool fresh = false;  // the mean starts at the target
        double mean = 0;
        double credit = 0;
        size_t call_max = 0, call_max_last = 0;
        uint64_t window = 0;
        std::unique_ptr<int16_t[]> scratch;
        size_t scratch_samples = 0;
    };
    struct OutCounts {
        std::atomic<uint64_t> frames{0}, short_frames{0}, silence_skipped{0}, resync_frames{0}, dropped{0},
            repeated{0};
        std::atomic<uint32_t> fill_us{0}, max_fill_us{0}, target_us{0}, max_call_frames{0};
    };
    // A host's call of the stream: a new stream's pacer starts over; its
    // largest calls
    void note_call(size_t frames, uint16_t gen, uint32_t rate);
    size_t paced_read(int16_t* pcm, size_t frames, size_t channels, uint16_t gen, uint32_t rate);
    static constexpr uint64_t kOn = 0x80;

    void stop_locked(Direction dir);

    std::mutex mu_;  // start, stop, attach, detach (never on the host's side)
    unsigned directions_ = 0;
    Listener listener_ = nullptr;
    void* opaque_ = nullptr;
    Stream streams_[2];
    OutPacer pacer_;
    OutCounts out_;
};

// The process's
HostAudio& host_audio();

// The board's virtio-snd on a HostAudio: its output stream is kOut, its
// input kIn; every call is the device's side (real-time safe but start()
// and stop(), which take the HostAudio's lock and call its listener)
class HostAudioBackend final : public devices::virtio::SoundBackend {
public:
    explicit HostAudioBackend(HostAudio& audio) : audio_(audio) {}
    bool start(uint8_t direction, uint32_t rate, uint32_t channels) override
    {
        return audio_.start(dir(direction), rate, channels);
    }
    void stop(uint8_t direction) override { audio_.stop(dir(direction)); }
    size_t write(const int16_t* pcm, size_t frames) override { return audio_.device_write(pcm, frames); }
    size_t read(int16_t* pcm, size_t frames) override { return audio_.device_read(pcm, frames); }

private:
    static Direction dir(uint8_t direction)
    {
        return direction == devices::virtio::snd::kDirectionOutput ? kOut : kIn;
    }
    HostAudio& audio_;
};

}  // namespace van::runtime::audio
