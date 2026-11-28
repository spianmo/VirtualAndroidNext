// SPDX-License-Identifier: GPL-2.0-or-later
#include "ring_vibration.h"

namespace van::runtime::android {

namespace {

constexpr std::string_view kTag = "Telecom";
constexpr std::string_view kEntry = "RecordEntry ";
constexpr std::string_view kStart = "START_VIBRATOR";
constexpr std::string_view kStop = "STOP_VIBRATOR";

// The tag of a "-v tag" line ("<priority>/<tag padded>: <message>"): the
// message after it, or none
std::optional<std::string_view> message_of(std::string_view text, std::string_view tag)
{
    if (text.size() < 2 || text[1] != '/') return std::nullopt;
    text.remove_prefix(2);
    if (text.substr(0, tag.size()) != tag) return std::nullopt;
    text.remove_prefix(tag.size());
    const size_t pad = text.find_first_not_of(' ');
    if (pad == std::string_view::npos || text.substr(pad, 2) != ": ") return std::nullopt;
    return text.substr(pad + 2);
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
    return api_level >= 35 ? cmd : "su 0 " + cmd;
}

}  // namespace van::runtime::android
