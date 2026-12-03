// SPDX-License-Identifier: GPL-2.0-or-later
//
// The native-code pipeline's profile (README.md, Native code): each vCPU's
// thread puts the frame and word of the guest pc of its IRQ and budget exits
// into its own ring (no lock, no allocation); the pipeline's thread drains
// the rings into per-frame counts and entry hints, and examines the frames
// (their bytes' index and digest: covered by a loaded unit, a candidate, or
// code the guest writes).
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace van::runtime::native {

// A ring event: the frame (a 4 KiB-aligned host address) | kind << 10 | word
enum class EventKind : uint32_t {
    Sample = 0,          // an exit's pc in a page the guest may not write
    SampleWritable = 1,  // ... in a page it may write (writable and executable)
    FrameChanged = 2,    // the kernel freed or wrote the frame
};

inline uint64_t make_event(const void* frame, EventKind kind, uint32_t word)
{
    return (reinterpret_cast<uint64_t>(frame) & ~uint64_t(0xfff)) | uint64_t(kind) << 10 | (word & 0x3ff);
}
inline uint64_t event_frame(uint64_t e) { return e & ~uint64_t(0xfff); }
inline EventKind event_kind(uint64_t e) { return static_cast<EventKind>((e >> 10) & 3); }
inline uint32_t event_word(uint64_t e) { return uint32_t(e & 0x3ff); }

// One producer (a vCPU's thread), one consumer (the pipeline's thread)
class EventRing {
public:
    static constexpr uint64_t kSize = uint64_t(1) << 13;

    bool push(uint64_t e)
    {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        if (h - tail_.load(std::memory_order_acquire) >= kSize) {
            dropped_.store(dropped_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            return false;
        }
        slots_[h & (kSize - 1)] = e;
        head_.store(h + 1, std::memory_order_release);
        return true;
    }

    template <class F>
    uint64_t drain(F&& f)
    {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        const uint64_t h = head_.load(std::memory_order_acquire);
        for (uint64_t i = t; i < h; i++) f(slots_[i & (kSize - 1)]);
        tail_.store(h, std::memory_order_release);
        return h - t;
    }

    uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::atomic<uint64_t> head_{0};
    std::atomic<uint64_t> tail_{0};
    std::atomic<uint64_t> dropped_{0};
    uint64_t slots_[kSize];
};

// What the pipeline knows of a frame
enum class FrameState : uint8_t {
    New,         // sampled, not examined since its last change
    Candidate,   // examined: no loaded unit has its bytes
    Covered,     // a loaded unit has its bytes (entries)
    Skipped,     // examined: the generator made nothing of it, or it is not readable
    Written,     // the guest writes code there (JIT), or may (writable): never generated
};

struct FrameStat {
    uint32_t samples = 0;          // decayed (halved every decay())
    uint32_t total = 0;            // since the frame's last change
    FrameState state = FrameState::New;
    bool writable = false;         // sampled in a page the guest may write
    uint64_t index = 0;            // examined: van_code_hash of its words
    std::array<uint8_t, 16> digest{};
    const int32_t* entries = nullptr;    // Covered: the unit's entry table
    std::array<uint64_t, 16> hints{};    // words sampled (exit pcs: block starts)

    void hint(uint32_t word) { hints[word >> 6] |= uint64_t(1) << (word & 63); }
    bool hinted(uint32_t word) const { return (hints[word >> 6] >> (word & 63)) & 1; }
    std::vector<uint16_t> hint_words() const;
};

struct ProfileTotals {
    uint64_t samples = 0;           // every sample drained
    uint64_t covered = 0;           // at a word a loaded unit covers
    uint64_t writable = 0;          // in writable pages
    uint64_t written = 0;           // in frames of code the guest writes
    uint64_t changes = 0;           // frame changes
    uint64_t evicted = 0;           // frames dropped to stay under the limit
};

class Profile {
public:
    explicit Profile(size_t max_frames = 32768) : max_frames_(max_frames) {}

    // one ring event
    void add(uint64_t event);
    // every count halved (old heat fades)
    void decay();
    // at most max_frames frames: the coldest go
    void trim();
    // forget every frame's examination (a pack was forgotten or replaced)
    void reexamine();
    void clear();

    // frames to examine: New ones with a sample, hottest first
    std::vector<uint64_t> unexamined(size_t max) const;
    // candidates with at least min_samples, hottest first
    std::vector<uint64_t> candidates(uint32_t min_samples, size_t max) const;
    // candidates with at least min_samples: count and their samples
    void backlog(uint32_t min_samples, uint32_t* frames, uint64_t* samples) const;

    FrameStat* find(uint64_t frame);
    size_t size() const { return frames_.size(); }
    const ProfileTotals& totals() const { return totals_; }

private:
    size_t max_frames_;
    std::unordered_map<uint64_t, FrameStat> frames_;
    ProfileTotals totals_;
};

}  // namespace van::runtime::native
