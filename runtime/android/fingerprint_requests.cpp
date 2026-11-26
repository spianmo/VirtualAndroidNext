// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's fingerprint requests from its HAL's log lines
// (fingerprint_requests.h).
#include "fingerprint_requests.h"

#include <algorithm>

namespace van::runtime::android {

namespace {

bool has(std::string_view s, std::string_view what) { return s.find(what) != std::string_view::npos; }

// "left=<n>)" of an enrolment step; -1 without one
int steps_left(std::string_view message)
{
    const size_t at = message.find("left=");
    if (at == std::string_view::npos) return -1;
    int n = 0;
    size_t i = at + 5;
    if (i >= message.size() || message[i] < '0' || message[i] > '9') return -1;
    for (; i < message.size() && message[i] >= '0' && message[i] <= '9' && n < 1000000; i++) n = n * 10 + (message[i] - '0');
    return n;
}

// What a message does to its session's request: the new request, or none
// for a line that does not change it
std::optional<int32_t> effect(std::string_view message)
{
    if (has(message, "onError(")) {
        // a call refused before it started leaves the session as it was
        if (has(message, "incorrect state") || has(message, "is invalid")) return std::nullopt;
        return VAN_VM_FINGERPRINT_NONE;
    }
    if (has(message, "AUTHENTICATING operationId=")) return VAN_VM_FINGERPRINT_AUTHENTICATE;
    if (has(message, "ENROLLING_START hat.userId=")) return VAN_VM_FINGERPRINT_ENROLL;
    if (has(message, "onEnrollmentProgress(")) {
        return steps_left(message) == 0 ? std::optional<int32_t>(VAN_VM_FINGERPRINT_NONE) : std::nullopt;
    }
    if (has(message, "onAuthenticationSucceeded(") || has(message, "onLockoutTimed(") ||
        has(message, "onLockoutPermanent") || has(message, "DETECTING_INTERACTION") ||
        has(message, "New session:") || has(message, "Terminating session")) {
        return VAN_VM_FINGERPRINT_NONE;
    }
    return std::nullopt;
}

// BiometricStateCallback's line at a client's start, "State updated from
// <a> to <b>, client {[<n>] <class>, proto=<p>, owner=<package>, ...}",
// of Settings' fingerprint list: an authenticate (STATE_AUTH_OTHER, 4)
// of com.android.settings
bool list_identify(std::string_view message)
{
    constexpr std::string_view kUpdated = "State updated from ";
    if (!message.starts_with(kUpdated)) return false;
    const size_t to = message.find(" to ", kUpdated.size());
    if (to == std::string_view::npos) return false;
    const std::string_view rest = message.substr(to + 4);
    return rest.starts_with("4, client {") && has(rest, ".FingerprintAuthenticationClient, ") &&
           has(rest, ", owner=com.android.settings, ");
}

}  // namespace

FingerprintRequests::Session* FingerprintRequests::session(std::string_view id)
{
    for (auto& s : sessions_) {
        if (s.id == id) return &s;
    }
    if (sessions_.size() >= kMaxSessions) {
        // the one changed longest ago makes room (a HAL that restarted
        // leaves its sessions' pointers behind)
        auto oldest = std::min_element(sessions_.begin(), sessions_.end(),
                                       [](const Session& a, const Session& b) { return a.changed < b.changed; });
        sessions_.erase(oldest);
    }
    sessions_.push_back(Session{std::string(id), VAN_VM_FINGERPRINT_NONE, 0});
    return &sessions_.back();
}

void FingerprintRequests::hal_line(std::string_view message)
{
    const std::optional<int32_t> to = effect(message);
    if (!to) return;
    // "<session>:<function>:<line>: ..."
    const size_t end = message.find(':');
    const std::string_view id = end == std::string_view::npos ? std::string_view() : message.substr(0, end);
    Session* s = session(id);
    s->request = *to;
    s->identify = *to == VAN_VM_FINGERPRINT_AUTHENTICATE && list_started_;
    s->changed = ++changes_;
    if (*to == VAN_VM_FINGERPRINT_AUTHENTICATE) {
        // the client started for this call
        if (list_started_) identifies_++;
        list_started_ = false;
    }
    if (has(message, "Terminating session")) {
        std::erase_if(sessions_, [id](const Session& x) { return x.id == id; });
    }
}

void FingerprintRequests::framework_line(std::string_view message)
{
    if (message.starts_with("State updated from ")) {
        list_started_ = list_identify(message);
    } else if (message.starts_with("Client finished")) {
        list_started_ = false;
    }
}

bool FingerprintRequests::line(std::string_view text)
{
    // "<priority>/<tag>: <message>"
    const size_t slash = text.find('/');
    if (slash != 1) return false;
    const std::string_view rest = text.substr(slash + 1);
    const size_t colon = rest.find(": ");
    if (colon == std::string_view::npos) return false;
    const std::string_view tag = rest.substr(0, colon);
    const std::string_view message = rest.substr(colon + 2);
    const int32_t before = request();
    if (tag == kHalTag) {
        hal_line(message);
    } else if (tag == kFrameworkTag) {
        framework_line(message);
    } else if (tag == kPowerTag) {
        if (message.starts_with("Waking up from ")) {
            awake_ = true;
        } else if (message.starts_with("Going to sleep due to ") || message.starts_with("Sleeping (uid")) {
            awake_ = false;
        }
    }
    return request() != before;
}

int32_t FingerprintRequests::request() const
{
    if (!awake_) return VAN_VM_FINGERPRINT_NONE;
    const Session* last = nullptr;
    for (const auto& s : sessions_) {
        if (s.request != VAN_VM_FINGERPRINT_NONE && !s.identify && (!last || s.changed > last->changed)) last = &s;
    }
    return last ? last->request : VAN_VM_FINGERPRINT_NONE;
}

void FingerprintRequestStream::connected(uint64_t now_ms)
{
    line_.clear();
    history_ = true;
    connected_ms_ = now_ms;
    last_data_ms_ = now_ms;
}

void FingerprintRequestStream::feed(std::string_view piece, uint64_t now_ms)
{
    if (!piece.empty()) last_data_ms_ = now_ms;
    for (char c : piece) {
        if (c == '\n') {
            if (!line_.empty() && line_.back() == '\r') line_.pop_back();
            requests_.line(line_);
            line_.clear();
        } else if (line_.size() < kMaxLine) {
            line_.push_back(c);
        }
    }
}

std::optional<int32_t> FingerprintRequestStream::report(uint64_t now_ms)
{
    if (history_ && now_ms - last_data_ms_ < kHistoryQuietMs && now_ms - connected_ms_ < kHistoryMaxMs) {
        return std::nullopt;
    }
    history_ = false;
    const int32_t now = requests_.request();
    if (now == reported_) return std::nullopt;
    reported_ = now;
    return now;
}

}  // namespace van::runtime::android
