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

size_t Ring::peek(int16_t* samples, size_t n, size_t unit, uint16_t gen) const
{
    if (!unit) return 0;
    const uint64_t head = head_.load(std::memory_order_acquire);
    if (head >> kGenShift != gen) return 0;
    const uint64_t h = head & kCountMask;
    const uint64_t t = std::max(tail_.load(std::memory_order_relaxed), discard_.load(std::memory_order_acquire));
    if (t >= h) return 0;
    size_t m = std::min(n, static_cast<size_t>(h - t));
    m -= m % unit;
    const size_t at = static_cast<size_t>(t) & mask_;
    const size_t first = std::min(m, capacity() - at);
    std::memcpy(samples, &buf_[at], first * sizeof(int16_t));
    if (m > first) std::memcpy(samples + first, &buf_[0], (m - first) * sizeof(int16_t));
    return m;
}

size_t Ring::skip(size_t n, size_t unit, uint16_t gen)
{
    if (!unit) return 0;
    const uint64_t head = head_.load(std::memory_order_acquire);
    if (head >> kGenShift != gen) return 0;
    const uint64_t h = head & kCountMask;
    const uint64_t t = std::max(tail_.load(std::memory_order_relaxed), discard_.load(std::memory_order_acquire));
    if (t >= h) {
        tail_.store(t, std::memory_order_release);
        return 0;
    }
    size_t m = std::min(n, static_cast<size_t>(h - t));
    m -= m % unit;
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

HostAudio::OutPacer::OutPacer() : scratch(new int16_t[kRingSamples + 2 * kMaxChannels]()), scratch_samples(kRingSamples) {}

HostAudio::HostAudio() = default;

void HostAudio::attach(unsigned directions, Listener listener, void* opaque)
{
    std::lock_guard lock(mu_);
    for (auto* c : {&out_.frames, &out_.short_frames, &out_.silence_skipped, &out_.resync_frames, &out_.dropped,
                    &out_.repeated}) {
        c->store(0, std::memory_order_relaxed);
    }
    for (auto* c : {&out_.fill_us, &out_.max_fill_us, &out_.target_us, &out_.max_call_frames})
        c->store(0, std::memory_order_relaxed);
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
    s.rate.store(rate, std::memory_order_relaxed);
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
    if (!s.on || !pcm || s.channels != channels || !s.channels) return 0;
    const uint32_t rate = streams_[kOut].rate.load(std::memory_order_relaxed);
    note_call(frames, s.gen, rate);
    // in pieces the scratch holds (a host's call is a few ms)
    const size_t piece = pacer_.scratch_samples / s.channels / 2;
    size_t done = 0;
    while (done < frames) {
        const size_t want = std::min(piece, frames - done);
        const size_t got = paced_read(pcm + done * s.channels, want, s.channels, s.gen, rate);
        done += got;
        if (got < want) {
            out_.short_frames.fetch_add(frames - done, std::memory_order_relaxed);
            break;
        }
    }
    out_.frames.fetch_add(done, std::memory_order_relaxed);
    return done;
}

void HostAudio::note_call(size_t frames, uint16_t gen, uint32_t rate)
{
    OutPacer& p = pacer_;
    if (!p.known || p.gen != gen) {
        p.known = true;
        p.gen = gen;
        p.fresh = true;
        p.credit = 0;
        p.call_max = p.call_max_last = 0;
        p.window = 0;
    }
    p.call_max = std::max(p.call_max, frames);
    p.window += frames;
    if (p.window >= rate) {
        p.call_max_last = p.call_max;
        p.call_max = 0;
        p.window = 0;
    }
    if (frames > out_.max_call_frames.load(std::memory_order_relaxed))
        out_.max_call_frames.store(static_cast<uint32_t>(std::min<size_t>(frames, UINT32_MAX)),
                                   std::memory_order_relaxed);
}

// One piece of the OUT ring's host side (host_audio.h): the fill kept near
// the target, then frames read with at most one frame's correction
size_t HostAudio::paced_read(int16_t* pcm, size_t frames, size_t channels, uint16_t gen, uint32_t rate)
{
    Ring& ring = streams_[kOut].ring;
    OutPacer& p = pacer_;
    const double calls = double(std::max(p.call_max, p.call_max_last));
    const double target = std::min(std::max(double(rate) * kOutTargetMs / 1000.0, calls + double(rate) * kOutHeadroomMs / 1000.0),
                                   double(rate) * kOutMaxTargetMs / 1000.0);
    const double band = double(rate) * kOutBandMs / 1000.0;
    if (p.fresh) {
        // a new stream: its mean starts at the target
        p.fresh = false;
        p.mean = target;
    }
    size_t fill = ring.available(gen) / channels;
    const auto us = [rate](double f) { return rate ? static_cast<uint32_t>(f * 1e6 / rate) : 0u; };
    if (us(double(fill)) > out_.max_fill_us.load(std::memory_order_relaxed))
        out_.max_fill_us.store(us(double(fill)), std::memory_order_relaxed);
    // far above the target (a stall of the host, its engine started
    // late): cut to the target
    const size_t resync = static_cast<size_t>(target) + size_t{rate} * kOutResyncMs / 1000;
    if (fill > resync) {
        const size_t cut = (fill - static_cast<size_t>(target)) * channels;
        const size_t gone = ring.skip(cut, channels, gen) / channels;
        out_.resync_frames.fetch_add(gone, std::memory_order_relaxed);
        fill -= gone;
        p.mean = double(fill);
    }
    // above the band: the head's digital silence goes first
    if (double(fill) > target + band) {
        const size_t excess = fill - static_cast<size_t>(target);
        const size_t n = std::min(excess, p.scratch_samples / channels);
        const size_t looked = ring.peek(p.scratch.get(), n * channels, channels, gen) / channels;
        size_t quiet = 0;
        for (; quiet < looked; quiet++) {
            bool zero = true;
            for (size_t c = 0; c < channels && zero; c++) zero = p.scratch[quiet * channels + c] == 0;
            if (!zero) break;
        }
        if (quiet) {
            const size_t gone = ring.skip(quiet * channels, channels, gen) / channels;
            out_.silence_skipped.fetch_add(gone, std::memory_order_relaxed);
            fill -= gone;
            p.mean -= double(gone);
        }
    }
    // the mean fill over about a second
    const double a = rate ? std::min(1.0, double(frames) / rate) : 1.0;
    p.mean += (double(fill) - p.mean) * a;
    out_.fill_us.store(us(p.mean), std::memory_order_relaxed);
    out_.target_us.store(us(target), std::memory_order_relaxed);
    int correction = 0;  // +1: a frame more read (the fill falls), -1: one less
    if (fill < frames + 1) {
        // a short ring earns no correction (at most one is banked)
    } else if (p.mean > target + band || p.mean < target - band) {
        p.credit = std::min(1.0, p.credit + double(frames) / kOutCorrectionPerFrames);
        if (p.credit >= 1.0) {
            p.credit -= 1.0;
            correction = p.mean > target ? 1 : -1;
        }
    } else {
        p.credit = 0;
    }
    const size_t in = frames + static_cast<size_t>(correction > 0) - static_cast<size_t>(correction < 0);
    if (!correction || frames < 2 || fill < in) {
        return ring.read(pcm, frames * channels, channels, gen) / channels;
    }
    const size_t got = ring.read(p.scratch.get(), in * channels, channels, gen) / channels;
    if (got != in) {
        std::memcpy(pcm, p.scratch.get(), got * channels * sizeof(int16_t));
        return got;
    }
    // in frames onto frames: linear interpolation (rounded), the first and
    // the last kept
    for (size_t i = 0; i < frames; i++) {
        const uint64_t pos = (uint64_t{i} * (in - 1) << 16) / (frames - 1);
        const size_t j = std::min<size_t>(static_cast<size_t>(pos >> 16), in - 1);
        const int64_t f = static_cast<int64_t>(pos & 0xffff);
        const size_t k = std::min(j + 1, in - 1);
        for (size_t c = 0; c < channels; c++) {
            const int64_t x0 = p.scratch[j * channels + c], x1 = p.scratch[k * channels + c];
            pcm[i * channels + c] = static_cast<int16_t>(x0 + (((x1 - x0) * f + 32768) >> 16));
        }
    }
    (correction > 0 ? out_.dropped : out_.repeated).fetch_add(1, std::memory_order_relaxed);
    return frames;
}

OutStats HostAudio::out_stats() const
{
    OutStats s;
    s.frames = out_.frames.load(std::memory_order_relaxed);
    s.short_frames = out_.short_frames.load(std::memory_order_relaxed);
    s.silence_skipped = out_.silence_skipped.load(std::memory_order_relaxed);
    s.resync_frames = out_.resync_frames.load(std::memory_order_relaxed);
    s.dropped = out_.dropped.load(std::memory_order_relaxed);
    s.repeated = out_.repeated.load(std::memory_order_relaxed);
    s.fill_us = out_.fill_us.load(std::memory_order_relaxed);
    s.max_fill_us = out_.max_fill_us.load(std::memory_order_relaxed);
    s.target_us = out_.target_us.load(std::memory_order_relaxed);
    s.max_call_frames = out_.max_call_frames.load(std::memory_order_relaxed);
    return s;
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
