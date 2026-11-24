// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host's side of the guest's sound (host_audio.h).
#include "host_audio.h"

#include <algorithm>
#include <cstring>

namespace van::runtime::audio {

namespace {

size_t round_up_pow2(size_t n)
{
    size_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

// The largest stream's ring: kRingMs of 48 kHz stereo
constexpr size_t kRingSamples = size_t{kMaxRate} * kMaxChannels * kRingMs / 1000;

}  // namespace

// ---- Ring ----

Ring::Ring(size_t capacity_samples)
    : buf_(new int16_t[round_up_pow2(std::max<size_t>(capacity_samples, 2))]()),
      mask_(round_up_pow2(std::max<size_t>(capacity_samples, 2)) - 1),
      limit_(mask_ + 1)
{
}

void Ring::set_limit(size_t samples) { limit_.store(std::min(samples, capacity()), std::memory_order_relaxed); }

size_t Ring::write(const int16_t* samples, size_t n, size_t unit, uint16_t gen)
{
    if (!unit) return 0;
    const uint64_t head = head_.load(std::memory_order_relaxed);
    const uint64_t h = head & kCountMask;
    if (head >> kGenShift != gen) {
        // the first write of this stream: what the ring holds of the last
        // one is skipped (the mark before the head that names this stream)
        discard_.store(h, std::memory_order_release);
        head_.store(uint64_t{gen} << kGenShift | h, std::memory_order_release);
    }
    const uint64_t t = tail_.load(std::memory_order_acquire);
    const uint64_t d = discard_.load(std::memory_order_relaxed);
    // what the consumer may still read (from its tail) keeps its room;
    // what it skips (before the mark) does not count towards the limit
    const size_t free_space = capacity() - static_cast<size_t>(h - t);
    const size_t filled = static_cast<size_t>(h - std::max(t, d));
    const size_t limit = limit_.load(std::memory_order_relaxed);
    size_t m = std::min({n, free_space, limit > filled ? limit - filled : size_t{0}});
    m -= m % unit;
    if (!m) return 0;
    const size_t at = static_cast<size_t>(h) & mask_;
    const size_t first = std::min(m, capacity() - at);
    std::memcpy(&buf_[at], samples, first * sizeof(int16_t));
    if (m > first) std::memcpy(&buf_[0], samples + first, (m - first) * sizeof(int16_t));
    head_.store(uint64_t{gen} << kGenShift | (h + m), std::memory_order_release);
    return m;
}

size_t Ring::read(int16_t* samples, size_t n, size_t unit, uint16_t gen)
{
    if (!unit) return 0;
    const uint64_t head = head_.load(std::memory_order_acquire);
    // another stream's samples, or none of this one yet
    if (head >> kGenShift != gen) return 0;
    const uint64_t h = head & kCountMask;
    // the stream's mark, published before its head: what precedes it is
    // the last stream's
    const uint64_t t = std::max(tail_.load(std::memory_order_relaxed), discard_.load(std::memory_order_acquire));
    if (t >= h) {
        tail_.store(t, std::memory_order_release);
        return 0;
    }
    size_t m = std::min(n, static_cast<size_t>(h - t));
    m -= m % unit;
    if (m) {
        const size_t at = static_cast<size_t>(t) & mask_;
        const size_t first = std::min(m, capacity() - at);
        std::memcpy(samples, &buf_[at], first * sizeof(int16_t));
        if (m > first) std::memcpy(samples + first, &buf_[0], (m - first) * sizeof(int16_t));
    }
    tail_.store(t + m, std::memory_order_release);
    return m;
}

size_t Ring::available(uint16_t gen) const
{
    const uint64_t head = head_.load(std::memory_order_acquire);
    if (head >> kGenShift != gen) return 0;
    const uint64_t h = head & kCountMask;
    const uint64_t t = std::max(tail_.load(std::memory_order_acquire), discard_.load(std::memory_order_acquire));
    return t >= h ? 0 : static_cast<size_t>(h - t);
}

// ---- HostAudio ----

HostAudio::Stream::Stream() : ring(kRingSamples) {}

HostAudio::HostAudio() = default;

void HostAudio::attach(unsigned directions, Listener listener, void* opaque)
{
    std::lock_guard lock(mu_);
    directions_ = directions & 3u;
    listener_ = listener;
    opaque_ = opaque;
}

void HostAudio::detach()
{
    std::lock_guard lock(mu_);
    stop_locked(kOut);
    stop_locked(kIn);
    directions_ = 0;
    listener_ = nullptr;
    opaque_ = nullptr;
}

bool HostAudio::start(Direction dir, uint32_t rate, uint32_t channels)
{
    std::lock_guard lock(mu_);
    stop_locked(dir);
    if (!(directions_ & (1u << dir)) || rate < kMinRate || rate > kMaxRate || channels < 1 ||
        channels > kMaxChannels) {
        return false;
    }
    Stream& s = streams_[dir];
    // a new generation: the ring's producer begins it at its next write
    s.generation = (s.generation + 1) & 0xffff;
    s.ring.set_limit(size_t{rate} * kRingMs / 1000 * channels);
    s.state.store(s.generation << 8 | kOn | channels, std::memory_order_release);
    if (listener_) listener_(opaque_, dir, true, rate, channels);
    return true;
}

void HostAudio::stop(Direction dir)
{
    std::lock_guard lock(mu_);
    stop_locked(dir);
}

void HostAudio::stop_locked(Direction dir)
{
    Stream& s = streams_[dir];
    if (!(s.state.load(std::memory_order_relaxed) & kOn)) return;
    s.state.store(s.generation << 8, std::memory_order_release);
    if (listener_) listener_(opaque_, dir, false, 0, 0);
}

namespace {

// A direction's stream as one side's copy sees it: on, its channels and
// generation
struct Seen {
    bool on;
    size_t channels;
    uint16_t gen;
};

Seen seen(uint64_t state)
{
    return {(state & 0x80) != 0, static_cast<size_t>(state & 0x7f), static_cast<uint16_t>(state >> 8)};
}

}  // namespace

size_t HostAudio::device_write(const int16_t* pcm, size_t frames)
{
    const Seen s = seen(streams_[kOut].state.load(std::memory_order_acquire));
    if (!s.on || !pcm) return 0;
    return streams_[kOut].ring.write(pcm, frames * s.channels, s.channels, s.gen) / s.channels;
}

size_t HostAudio::device_read(int16_t* pcm, size_t frames)
{
    const Seen s = seen(streams_[kIn].state.load(std::memory_order_acquire));
    if (!s.on || !pcm) return 0;
    return streams_[kIn].ring.read(pcm, frames * s.channels, s.channels, s.gen) / s.channels;
}

size_t HostAudio::host_read(int16_t* pcm, size_t frames, uint32_t channels)
{
    const Seen s = seen(streams_[kOut].state.load(std::memory_order_acquire));
    if (!s.on || !pcm || s.channels != channels) return 0;
    return streams_[kOut].ring.read(pcm, frames * s.channels, s.channels, s.gen) / s.channels;
}

size_t HostAudio::host_write(const int16_t* pcm, size_t frames, uint32_t channels)
{
    const Seen s = seen(streams_[kIn].state.load(std::memory_order_acquire));
    if (!s.on || !pcm || s.channels != channels) return 0;
    return streams_[kIn].ring.write(pcm, frames * s.channels, s.channels, s.gen) / s.channels;
}

bool HostAudio::streaming(Direction dir) const
{
    return (streams_[dir].state.load(std::memory_order_acquire) & kOn) != 0;
}

HostAudio& host_audio()
{
    static auto* audio = new HostAudio;
    return *audio;
}

}  // namespace van::runtime::audio
