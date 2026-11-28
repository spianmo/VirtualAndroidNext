// SPDX-License-Identifier: GPL-2.0-or-later
#include "ring_vibration.h"

#include <algorithm>

namespace van::runtime::android {

namespace {

constexpr std::string_view kTag = "Telecom";
constexpr std::string_view kEntry = "RecordEntry ";
constexpr std::string_view kStart = "START_VIBRATOR";
constexpr std::string_view kStop = "STOP_VIBRATOR";

// The message of a "-v brief -v uid" line of the tag written by uid
// 1000 ("<priority>/<tag padded>(<uid>:<pid>): <message>", the uid and
// the pid right-aligned), or none
std::optional<std::string_view> message_of(std::string_view text, std::string_view tag)
{
    if (text.size() < 2 || text[1] != '/') return std::nullopt;
    text.remove_prefix(2);
    if (text.substr(0, tag.size()) != tag) return std::nullopt;
    text.remove_prefix(tag.size());
    const size_t open = text.find_first_not_of(' ');
    if (open == std::string_view::npos || text[open] != '(') return std::nullopt;
    text.remove_prefix(open + 1);
    const size_t close = text.find("): ");
    if (close == std::string_view::npos) return std::nullopt;
    const std::string_view inside = text.substr(0, close);
    const size_t colon = inside.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    std::string_view uid = inside.substr(0, colon);
    uid.remove_prefix(std::min(uid.size(), uid.find_first_not_of(' ')));
    if (uid != "1000" && uid != "system") return std::nullopt;
    return text.substr(close + 3);
}

}  // namespace

std::optional<RingLine> ring_line(std::string_view text)
{
    const std::optional<std::string_view> message = message_of(text, kTag);
    if (!message) return std::nullopt;
    std::string_view m = *message;
    const size_t at = m.find(kEntry);
    if (at == std::string_view::npos) return std::nullopt;
    m.remove_prefix(at + kEntry.size());
    const size_t colon = m.find(": ");
    if (colon == 0 || colon == std::string_view::npos) return std::nullopt;
    RingLine out;
    out.call = std::string(m.substr(0, colon));
    if (out.call.find(' ') != std::string::npos) return std::nullopt;
    m.remove_prefix(colon + 2);
    const auto is = [&m](std::string_view name) {
        return m.substr(0, name.size()) == name && (m.size() == name.size() || m[name.size()] == ',');
    };
    if (is(kStart)) {
        out.event = RingEvent::Start;
    } else if (is(kStop)) {
        out.event = RingEvent::Stop;
    } else {
        return std::nullopt;
    }
    return out;
}

std::vector<RingLine> RingStream::feed(std::string_view piece)
{
    std::vector<RingLine> out;
    for (const char c : piece) {
        if (c == '\n') {
            if (!line_.empty() && line_.back() == '\r') line_.pop_back();
            if (line_ == kRingReady) ready_ = true;
            if (std::optional<RingLine> l = ring_line(line_)) out.push_back(std::move(*l));
            line_.clear();
        } else if (line_.size() < kMaxLine) {
            line_.push_back(c);
        }
    }
    return out;
}

bool ring_silence_applies(int api_level) { return api_level >= 31; }

std::string ring_silence_command(int api_level)
{
    const std::string cmd =
        std::string("cmd vibrator_manager synced -f -d ") + kSilenceTag + " waveform -a 1 0";
    return ring_silence_needs_root(api_level) ? "su 0 " + cmd : cmd;
}

bool ring_silence_needs_root(int api_level) { return api_level < 35; }

bool ring_root_answer(std::string_view output)
{
    while (!output.empty() && (output.back() == '\n' || output.back() == '\r' || output.back() == ' '))
        output.remove_suffix(1);
    return output == "0";
}

uint64_t RingHolds::stop(std::string_view call)
{
    if (stopping_ || held_) return 0;
    held_ = true;
    due_ = true;
    call_ = std::string(call);
    return ++hold_;
}

bool RingHolds::end(const char* why)
{
    if (!held_) return false;
    held_ = false;
    due_ = false;
    ended_ = why;
    return true;
}

bool RingHolds::start() { return end("a call rings"); }

bool RingHolds::replaced(uint64_t n) { return hold_ == n && end("a vibration of another shape replaced the ring's"); }

void RingHolds::pause(bool paused)
{
    if (paused && !paused_) pauses_++;
    paused_ = paused;
}

bool RingHolds::stopping()
{
    stopping_ = true;
    return end("the run stops");
}

std::optional<RingHolds::Due> RingHolds::take_due()
{
    if (!due_ || stopping_) return std::nullopt;
    due_ = false;
    return Due{hold_, call_};
}

bool RingHolds::finish(uint64_t n)
{
    if (!wanted(n)) return false;
    held_ = false;
    return true;
}

}  // namespace van::runtime::android
