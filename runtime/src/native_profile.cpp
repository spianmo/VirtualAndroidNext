// SPDX-License-Identifier: GPL-2.0-or-later
//
// The native-code pipeline's profile (native_profile.h).
#include "native_profile.h"

#include <algorithm>

namespace van::runtime::native {

std::vector<uint16_t> FrameStat::hint_words() const
{
    std::vector<uint16_t> out;
    for (uint32_t w = 0; w < 1024; w++)
        if (hinted(w)) out.push_back(static_cast<uint16_t>(w));
    return out;
}

void Profile::add(uint64_t e)
{
    const uint64_t frame = event_frame(e);
    const EventKind kind = event_kind(e);
    if (kind == EventKind::FrameChanged) {
        totals_.changes++;
        frames_.erase(frame);
        return;
    }
    totals_.samples++;
    FrameStat& f = frames_[frame];
    if (f.samples < UINT32_MAX) f.samples++;
    if (f.total < UINT32_MAX) f.total++;
    const uint32_t word = event_word(e);
    f.hint(word);
    if (kind == EventKind::SampleWritable) {
        f.writable = true;
        totals_.writable++;
        // a page the guest may write is never generated (a unit that
        // covers its bytes from elsewhere still matches it)
        if (f.state != FrameState::Covered) f.state = FrameState::Written;
    }
    if (f.state == FrameState::Covered && f.entries && f.entries[word]) totals_.covered++;
    if (f.state == FrameState::Written) totals_.written++;
}

void Profile::decay()
{
    for (auto& [frame, f] : frames_) f.samples /= 2;
}

void Profile::trim()
{
    if (frames_.size() <= max_frames_) return;
    // keep the hottest three quarters of the limit
    std::vector<std::pair<uint32_t, uint64_t>> v;
    v.reserve(frames_.size());
    for (const auto& [frame, f] : frames_) v.emplace_back(f.samples, frame);
    const size_t keep = max_frames_ * 3 / 4;
    std::nth_element(v.begin(), v.begin() + long(keep), v.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = keep; i < v.size(); i++) {
        frames_.erase(v[i].second);
        totals_.evicted++;
    }
}

void Profile::reexamine()
{
    for (auto& [frame, f] : frames_) {
        if (f.state == FrameState::Written) continue;
        f.state = FrameState::New;
        f.entries = nullptr;
    }
}

void Profile::clear()
{
    frames_.clear();
    totals_ = ProfileTotals{};
}

FrameStat* Profile::find(uint64_t frame)
{
    const auto it = frames_.find(frame);
    return it == frames_.end() ? nullptr : &it->second;
}

namespace {

template <class Pred>
std::vector<uint64_t> hottest(const std::unordered_map<uint64_t, FrameStat>& frames, Pred pred, size_t max)
{
    std::vector<std::pair<uint32_t, uint64_t>> v;
    for (const auto& [frame, f] : frames)
        if (pred(f)) v.emplace_back(f.samples, frame);
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    std::vector<uint64_t> out;
    for (size_t i = 0; i < v.size() && i < max; i++) out.push_back(v[i].second);
    return out;
}

}  // namespace

std::vector<uint64_t> Profile::unexamined(size_t max) const
{
    return hottest(frames_, [](const FrameStat& f) { return f.state == FrameState::New && f.samples > 0; }, max);
}

std::vector<uint64_t> Profile::candidates(uint32_t min_samples, size_t max) const
{
    return hottest(
        frames_, [min_samples](const FrameStat& f) { return f.state == FrameState::Candidate && f.samples >= min_samples; },
        max);
}

void Profile::backlog(uint32_t min_samples, uint32_t* count, uint64_t* samples) const
{
    uint32_t n = 0;
    uint64_t s = 0;
    for (const auto& [frame, f] : frames_)
        if (f.state == FrameState::Candidate && f.samples >= min_samples) {
            n++;
            s += f.samples;
        }
    if (count) *count = n;
    if (samples) *samples = s;
}

}  // namespace van::runtime::native
