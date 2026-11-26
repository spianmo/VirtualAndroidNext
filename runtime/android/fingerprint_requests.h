// SPDX-License-Identifier: GPL-2.0-or-later
//
// When the guest asks for a finger (runtime/README.md, Host bridges: the
// fingerprint). The guest's fingerprint HAL (the stock image's
// android.hardware.biometrics.fingerprint-service.ranchu, AIDL
// IFingerprint/default) tells the host nothing when a session starts or
// ends an authenticate or an enroll: its qemud "fingerprintlisten" channel
// carries one "listen" per session (at boot) and then only the host's
// touches. It logs each step at debug level under its tag instead,
// "<session>:<function>:<line>: <message>". The lock screen authenticates
// while the display sleeps as well (a rear sensor wakes and unlocks it;
// the stock keyguard sleeps after 10 s), so a request counts only while
// the guest is awake: PowerManagerService's "Waking up from ..." and
// "Going to sleep due to ..." / "Sleeping (uid ...)" lines. The HAL's
// lines name no client; the framework's BiometricStateCallback names the
// one it starts just before its call to the HAL, and Settings'
// fingerprint list authenticates only to show which print a touch
// matched (again after each identified touch): no request. One long-lived
// logcat of those three tags (kRequestsCommand, through the guest's adbd:
// guest_adb.h) carries them; FingerprintRequests reads the lines,
// FingerprintRequestStream the command's output, and says when the request
// the host should hear changed. Pure: no I/O, no clock.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "van/vm.h"

namespace van::runtime::android {

// The guest command: the three tags' lines of the main and system logs
// ("<priority>/<tag>: <message>"), what the buffers hold first (their
// history), then each as it is written
inline constexpr const char* kRequestsCommand =
    "logcat -b main,system -v tag -s fingerprint-service.ranchu:V PowerManagerService:I BiometricStateCallback:D";
inline constexpr std::string_view kHalTag = "fingerprint-service.ranchu";
inline constexpr std::string_view kPowerTag = "PowerManagerService";
inline constexpr std::string_view kFrameworkTag = "BiometricStateCallback";

// The HAL's sessions (one per Android user) and the guest's wakefulness
// from their lines. A session's state is IDLE until "AUTHENTICATING
// operationId=" (authenticate) or "ENROLLING_START hat.userId=" (enroll),
// and IDLE again at the end of either: a success, the enrolment's last
// step ("onEnrollmentProgress(..., left=0)"), a lockout, a cancel or
// another error that ends it ("onError(...)" but the refusals of a call
// that never started: "incorrect state", "`hat` is invalid"),
// detectInteraction (the lock screen's "use your PIN" detection, nothing
// for the host), a new or a terminated session. A failed attempt
// ("onAuthenticationFailed") keeps the authenticate: the guest still
// listens. An authenticate is Settings' fingerprint list's identify, no
// request, when the framework's last client start before it is the
// list's and has not finished ("Client finished, ..."): "State updated
// from <a> to 4, client {[<n>] <...>.FingerprintAuthenticationClient,
// proto=3, owner=com.android.settings, ...}" (4 is STATE_AUTH_OTHER,
// neither the lock screen's 2 nor a BiometricPrompt's 3); the
// authenticate takes it. The guest is awake from the start (its boot) and
// from "Waking up from" until "Going to sleep due to" or "Sleeping (uid".
class FingerprintRequests {
public:
    static constexpr size_t kMaxSessions = 8;

    // One line of kRequestsCommand's output (other lines are ignored);
    // true when request() changed
    bool line(std::string_view text);
    // While the guest is awake, the request of the session whose state
    // changed last among those with one (an identify has none);
    // VAN_VM_FINGERPRINT_NONE without any, or while the guest sleeps
    int32_t request() const;
    bool awake() const { return awake_; }
    // The authenticates taken as Settings' fingerprint list's identify
    uint64_t identifies() const { return identifies_; }

private:
    struct Session {
        std::string id;  // the HAL's session pointer
        int32_t request = VAN_VM_FINGERPRINT_NONE;
        bool identify = false;  // its authenticate is the list's identify
        uint64_t changed = 0;   // the order of its last change
    };
    void hal_line(std::string_view message);
    void framework_line(std::string_view message);
    Session* session(std::string_view id);
    std::vector<Session> sessions_;
    uint64_t changes_ = 0;
    uint64_t identifies_ = 0;
    bool list_started_ = false;  // the framework started the list's identify
    bool awake_ = true;
};

// kRequestsCommand's output: lines put together across its pieces, the
// history of each connection applied without a report (each connection
// starts with what the guest's logs still hold: the request in progress,
// if any, after the ended ones), then each change reported once. A
// connection's history is what it gives until it is quiet for
// kHistoryQuietMs, or for kHistoryMaxMs at most.
class FingerprintRequestStream {
public:
    static constexpr uint64_t kHistoryQuietMs = 500;
    static constexpr uint64_t kHistoryMaxMs = 5000;
    static constexpr size_t kMaxLine = 4096;  // longer: cut there

    // A new connection of the command at now_ms (milliseconds of any
    // monotonic clock)
    void connected(uint64_t now_ms);
    // A piece of its output at now_ms
    void feed(std::string_view piece, uint64_t now_ms);
    // The request to report at now_ms: once the history is over, a request
    // other than the one reported last; none otherwise
    std::optional<int32_t> report(uint64_t now_ms);
    int32_t reported() const { return reported_; }
    // The connection's history is still coming (report() says nothing)
    bool in_history() const { return history_; }
    const FingerprintRequests& requests() const { return requests_; }

private:
    FingerprintRequests requests_;
    std::string line_;
    bool history_ = false;
    uint64_t connected_ms_ = 0;
    uint64_t last_data_ms_ = 0;
    int32_t reported_ = VAN_VM_FINGERPRINT_NONE;
};

}  // namespace van::runtime::android
