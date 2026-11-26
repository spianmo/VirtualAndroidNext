// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-fingerprint-requests: the guest's fingerprint requests from its
// HAL's and its power service's log lines (android/fingerprint_requests.h),
// on the lines a boot of the API 37 image logged (logcat -v tag): Settings'
// enrolment (two enroll sessions: its find-sensor step cancels after the
// first touch), the lock screen's authenticate that starts while the
// display sleeps and counts once the guest woke, a wrong finger that keeps
// it, a lockout and its detectInteraction, a success; Settings' fingerprint
// list after an enrolment, which listens again after each identified
// touch, no request (the framework's client lines), and the clients that
// are requests (a BiometricPrompt, another package's, a face client, a
// list client that finished first); a detectInteraction
// and a sleep without "Going to sleep" ("Sleeping (uid") on their own; the
// refusals of a call that never started, an enrolment that fails, two
// sessions, lines of other tags; and the stream: lines across pieces, each
// connection's history applied without a report, its end by quiet or by the
// limit, a line cut at kMaxLine.
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "fingerprint_requests.h"

using namespace van::runtime::android;

namespace {

constexpr int32_t kNone = VAN_VM_FINGERPRINT_NONE;
constexpr int32_t kAuth = VAN_VM_FINGERPRINT_AUTHENTICATE;
constexpr int32_t kEnroll = VAN_VM_FINGERPRINT_ENROLL;

std::string hal(const char* priority, const char* where, const std::string& message,
                const char* session = "0xb40000304a2a2010")
{
    return std::string(priority) + "/fingerprint-service.ranchu: " + session + ":" + where + ": " + message;
}

const std::string kEnrollStart = hal("D", "enroll:195", "ENROLLING_START hat.userId=842879689760001914");
const std::string kLeft1 = hal("D", "onSensorEventOn:374", "onEnrollmentProgress(fpHash=1, left=1)");
const std::string kLeft0 = hal("D", "onSensorEventOn:378", "onEnrollmentProgress(fpHash=1, left=0)");
const std::string kAcquired = hal("D", "onSensorEventOn:369", "onAcquired(GOOD, 0)");
const std::string kCancelEnroll = hal("D", "cancellEnroll:467", "onError(CANCELED, 0)");
const std::string kAuthStart = hal("D", "authenticate:229", "AUTHENTICATING operationId=0");
const std::string kFailed = hal("E", "onSensorEventOn:418", "onAuthenticationFailed: fpHash=2");
const std::string kLockout = hal("E", "onSensorEventOn:424", "onLockoutTimed(durationMillis=237): fpHash=2");
const std::string kDetect = hal("D", "detectInteraction:258", "DETECTING_INTERACTION");
const std::string kCancelDetect = hal("D", "cancellDetectInteraction:491", "onError(CANCELED, 0)");
const std::string kCleared = hal("D", "sensorListenerFuncImpl:521", "onLockoutCleared");
const std::string kSucceeded = hal("D", "onSensorEventOn:404",
                                   "onAuthenticationSucceeded(fpHash=1, hat={ .challenge=0, "
                                   ".userId=842879689760001914, .authenticatorId=8600955816366502110 })");
const std::string kSleepButton =
    "I/PowerManagerService: Going to sleep due to power_button (uid 1000, screenOffTimeout=2147483647, "
    "activityTimeoutWM=-1, maxDimRatio=0.20000005, maxDimDur=7000)...";
const std::string kSleeping = "I/PowerManagerService: Sleeping (uid 1000)...";
const std::string kSleepTimeout =
    "I/PowerManagerService: Going to sleep due to timeout (uid 1000, screenOffTimeout=2147483647, "
    "activityTimeoutWM=10000, maxDimRatio=0.20000005, maxDimDur=7000)...";
const std::string kWakeButton =
    "I/PowerManagerService: Waking up from Asleep (uid=1000, reason=WAKE_REASON_POWER_BUTTON, "
    "details=android.policy:POWER)...";
const std::string kWakeBiometric =
    "I/PowerManagerService: Waking up from Asleep (uid=10121, reason=WAKE_REASON_BIOMETRIC, "
    "details=android.policy:BIOMETRIC)...";

// The framework's client of the HAL's next call ("State updated from
// <a> to <state>, client {...}"), and its end
std::string client(int from, int state, const char* kind, const char* owner, int id)
{
    return "D/BiometricStateCallback: State updated from " + std::to_string(from) + " to " + std::to_string(state) +
           ", client {[" + std::to_string(id + 8) + "] com.android.server.biometrics.sensors.fingerprint.aidl." + kind +
           ", proto=3, owner=" + owner + ", cookie=0, requestId=" + std::to_string(id) + ", userId=0}";
}
std::string finished(const char* kind, const char* owner, int id)
{
    return "D/BiometricStateCallback: Client finished, state updated to 0, client {[" + std::to_string(id + 8) +
           "] com.android.server.biometrics.sensors.fingerprint.aidl." + kind + ", proto=3, owner=" + owner +
           ", cookie=0, requestId=" + std::to_string(id) + ", userId=0}";
}
constexpr const char* kAuthClient = "FingerprintAuthenticationClient";
constexpr const char* kSettings = "com.android.settings";

// The request after each line
std::vector<int32_t> run(FingerprintRequests& r, const std::vector<std::string>& lines)
{
    std::vector<int32_t> out;
    for (const auto& l : lines) {
        r.line(l);
        out.push_back(r.request());
    }
    return out;
}

}  // namespace

TEST(settings_enrolment_is_two_enroll_sessions)
{
    FingerprintRequests r;
    CHECK(r.request() == kNone && r.awake());
    CHECK(r.line(kEnrollStart));
    CHECK(r.request() == kEnroll);
    CHECK(!r.line(kAcquired));
    CHECK(!r.line(kLeft1));  // a step: still enrolling
    CHECK(r.line(kCancelEnroll));  // the find-sensor step's end
    CHECK(r.request() == kNone);
    CHECK(run(r, {kEnrollStart, kAcquired, kLeft1, kAcquired}) == (std::vector<int32_t>{kEnroll, kEnroll, kEnroll, kEnroll}));
    CHECK(r.line(kLeft0));  // stored
    CHECK(r.request() == kNone);
    // an enrolment the HAL could not store ends it as well
    CHECK(run(r, {kEnrollStart, hal("E", "onSensorEventOn:383",
                                    "onError(UNABLE_TO_PROCESS, 4): fpHash=1, secureIserId=842879689760001914")}) ==
          (std::vector<int32_t>{kEnroll, kNone}));
}

TEST(lock_screen_counts_while_awake)
{
    FingerprintRequests r;
    // the power button: the keyguard listens while the display sleeps
    CHECK(run(r, {kSleepButton, kAuthStart, kSleeping}) == (std::vector<int32_t>{kNone, kNone, kNone}));
    CHECK(!r.awake());
    CHECK(r.line(kWakeButton));  // awake with the authenticate open
    CHECK(r.awake() && r.request() == kAuth);
    // a wrong finger keeps it
    CHECK(run(r, {kAcquired, kFailed}) == (std::vector<int32_t>{kAuth, kAuth}));
    // the keyguard's sleep after 10 s and the wake again
    CHECK(r.line(kSleepTimeout));
    CHECK(r.request() == kNone);
    CHECK(r.line(kWakeButton));
    CHECK(r.request() == kAuth);
    // a lockout ends it; its detectInteraction is no request; the next
    // authenticate is a new one
    CHECK(run(r, {kFailed, kLockout, kDetect, kCancelDetect, kCleared, kAuthStart}) ==
          (std::vector<int32_t>{kAuth, kNone, kNone, kNone, kNone, kAuth}));
    CHECK(run(r, {kAcquired, kSucceeded, kWakeBiometric}) == (std::vector<int32_t>{kAuth, kNone, kNone}));
    CHECK(run(r, {kAuthStart, hal("E", "onSensorEventOn:427", "onLockoutPermanent: fpHash=2")}) ==
          (std::vector<int32_t>{kAuth, kNone}));
}

// Settings' fingerprint list after an enrolment (a boot of the API 37
// image, the host touching finger 1 for each authenticate): it listens to
// show which print a touch matched and listens again 2-60 ms after each
// identified touch; none of it is a request, the lock screen's is
TEST(settings_fingerprint_list_is_no_request)
{
    FingerprintRequests r;
    // the enrolment (its clients are enroll clients, state 1)
    CHECK(!r.line("D/BiometricStateCallback: State updated from 0 to 1, client {[7] com.android.server.biometrics."
                  "sensors.fingerprint.aidl.FingerprintEnrollClient, proto=2, owner=com.android.settings, cookie=0, "
                  "requestId=1, userId=0}"));
    CHECK(r.line(kEnrollStart));
    CHECK(r.request() == kEnroll);
    CHECK(run(r, {kCancelEnroll, kEnrollStart, kLeft1, kLeft0}) == (std::vector<int32_t>{kNone, kEnroll, kEnroll, kNone}));
    // the list: its client, then the HAL's authenticate: no request
    CHECK(!r.line(client(0, 4, kAuthClient, kSettings, 3)));
    CHECK(!r.line(kAuthStart));
    CHECK(r.request() == kNone && r.identifies() == 1);
    // a touch identified, the client's end, the next one at once
    for (int id = 4; id < 10; id++) {
        CHECK(run(r, {kAcquired, kSucceeded, finished(kAuthClient, kSettings, id - 1), client(0, 4, kAuthClient, kSettings, id),
                      kAuthStart}) == (std::vector<int32_t>{kNone, kNone, kNone, kNone, kNone}));
    }
    CHECK(r.identifies() == 7);
    // a wrong finger keeps it, still none
    CHECK(!r.line(kFailed));
    // the display off: the list's cancelled, the lock screen's (state 2)
    // starts while it sleeps and counts once awake
    CHECK(run(r, {hal("D", "cancellAuthenticate:479", "onError(CANCELED, 0)"), finished(kAuthClient, kSettings, 9),
                  kSleepButton, client(0, 2, kAuthClient, "com.android.systemui", 10), kAuthStart, kSleeping}) ==
          (std::vector<int32_t>{kNone, kNone, kNone, kNone, kNone, kNone}));
    CHECK(r.line(kWakeButton));
    CHECK(r.request() == kAuth && r.identifies() == 7);
    CHECK(r.line(kSucceeded));
    CHECK(r.request() == kNone);
}

// Only the list's client makes an identify: a BiometricPrompt (state 3)
// of Settings, another package's own authenticate (state 4), a face
// client, a list client that finished before the HAL's call, an
// authenticate without a client line, are requests
TEST(other_clients_are_requests)
{
    FingerprintRequests r;
    CHECK(!r.line(client(0, 3, kAuthClient, kSettings, 1)));
    CHECK(r.line(kAuthStart));
    CHECK(r.request() == kAuth);
    CHECK(r.line(kSucceeded));
    CHECK(!r.line(client(0, 4, kAuthClient, "com.example.notes", 2)));
    CHECK(r.line(kAuthStart));
    CHECK(r.line(kSucceeded));
    CHECK(!r.line(client(0, 4, kAuthClient, "com.android.settings.extra", 3)));
    CHECK(r.line(kAuthStart));
    CHECK(r.line(kSucceeded));
    CHECK(!r.line("D/BiometricStateCallback: State updated from 0 to 4, client {[12] com.android.server.biometrics."
                  "sensors.face.aidl.FaceAuthenticationClient, proto=3, owner=com.android.settings, cookie=0, "
                  "requestId=4, userId=0}"));
    CHECK(r.line(kAuthStart));
    CHECK(r.line(kSucceeded));
    // the list's client ended before any call of the HAL's
    CHECK(!r.line(client(0, 4, kAuthClient, kSettings, 5)));
    CHECK(!r.line(finished(kAuthClient, kSettings, 5)));
    CHECK(r.line(kAuthStart));
    CHECK(r.line(kSucceeded));
    // another start after the list's: the last one counts
    CHECK(!r.line(client(0, 4, kAuthClient, kSettings, 6)));
    CHECK(!r.line(client(4, 2, kAuthClient, "com.android.systemui", 7)));
    CHECK(r.line(kAuthStart));
    CHECK(r.request() == kAuth);
    // an identify is taken by one authenticate only
    CHECK(r.line(kSucceeded));
    CHECK(!r.line(client(0, 4, kAuthClient, kSettings, 8)));
    CHECK(!r.line(kAuthStart));
    CHECK(run(r, {kSucceeded, kAuthStart}) == (std::vector<int32_t>{kNone, kAuth}));
    CHECK(r.identifies() == 1);
    // the framework's other lines change nothing
    for (const char* m : {"W/BiometricStateCallback: Other authentication client: x",
                          "D/BiometricStateCallback: Enrollment state changed: true",
                          "D/BiometricStateCallback: State updated from 0 to 4"}) {
        CHECK(!r.line(m));
    }
    CHECK(r.request() == kAuth);
}

TEST(detect_interaction_and_a_lone_sleep_end_it)
{
    FingerprintRequests r;
    // the session moved to detectInteraction (its own line, no end of the
    // authenticate logged): nothing for the host
    CHECK(run(r, {kAuthStart, kDetect}) == (std::vector<int32_t>{kAuth, kNone}));
    // a sleep without doze logs only "Sleeping (uid": asleep all the same
    CHECK(r.line(kAuthStart));
    CHECK(r.line(kSleeping));
    CHECK(!r.awake() && r.request() == kNone);
    CHECK(r.line(kWakeButton));
    CHECK(r.request() == kAuth);
}

TEST(refused_calls_change_nothing)
{
    FingerprintRequests r;
    CHECK(r.line(kAuthStart));
    // an enroll refused while it authenticates: its message names a state
    CHECK(!r.line(hal("E", "enroll:200", "onError(UNABLE_TO_PROCESS, 3): incorrect state, AUTHENTICATING")));
    CHECK(!r.line(hal("E", "enroll:200", "onError(UNABLE_TO_PROCESS, 3): incorrect state, ENROLLING_START")));
    CHECK(r.request() == kAuth);
    CHECK(r.line(hal("D", "cancellAuthenticate:479", "onError(CANCELED, 0)")));
    // an enroll that never started
    CHECK(!r.line(hal("E", "enroll:205", "onError(UNABLE_TO_PROCESS, 2): `hat` is invalid: E_HAT_WRONG_CHALLENGE")));
    CHECK(r.request() == kNone);
    // the HAL's other lines
    for (const char* m : {"onChallengeGenerated(challenge=2754110841014756845)", "onLockoutCleared",
                          "onAuthenticatorIdRetrieved(authId=8600955816366502110)", "onEnrollmentsEnumerated(enrollmentIds=[1])"}) {
        CHECK(!r.line(hal("D", "x:1", m)));
    }
}

TEST(sessions)
{
    FingerprintRequests r;
    const char* a = "0xb4000030aaaa0001";
    const char* b = "0xb4000030bbbb0002";
    CHECK(r.line(hal("D", "authenticate:229", "AUTHENTICATING operationId=0", a)));
    CHECK(r.line(hal("D", "enroll:195", "ENROLLING_START hat.userId=1", b)));
    CHECK(r.request() == kEnroll);  // the last change
    CHECK(r.line(hal("D", "onSensorEventOn:378", "onEnrollmentProgress(fpHash=1, left=0)", b)));
    CHECK(r.request() == kAuth);  // a's is still open
    // a terminated session ends its request; a new one starts idle
    CHECK(r.line(hal("D", "~Session:150", "Terminating session", a)));
    CHECK(r.request() == kNone);
    CHECK(r.line(hal("D", "authenticate:229", "AUTHENTICATING operationId=0", b)));
    CHECK(r.line(hal("D", "Session:135", "New session: sensorId=0 userId=0", b)));
    CHECK(r.request() == kNone);
    // more sessions than kept: the oldest goes
    for (int i = 0; i < 20; i++) {
        const std::string id = "0x" + std::to_string(1000 + i);
        r.line(hal("D", "authenticate:229", "AUTHENTICATING operationId=0", id.c_str()));
    }
    CHECK(r.request() == kAuth);
}

TEST(other_lines)
{
    FingerprintRequests r;
    for (const std::string& l : std::vector<std::string>{
             "--------- beginning of main",
             "",
             "I/PowerManagerService.WLLog: Going to sleep due to power_button",
             "D/fingerprint-service.ranchuX: 0x1:authenticate:229: AUTHENTICATING operationId=0",
             "D/xfingerprint-service.ranchu: 0x1:authenticate:229: AUTHENTICATING operationId=0",
             "D/fingerprint-service.ranchu:AUTHENTICATING operationId=0",
             "DD/fingerprint-service.ranchu: 0x1:authenticate:229: AUTHENTICATING operationId=0",
             "I/PowerManagerService: onFlip(): Face up.",
             "I/ActivityManager: AUTHENTICATING operationId=0",
             "D/BiometricStateCallbackX: State updated from 0 to 4, client {[1] x.FingerprintAuthenticationClient, "
             "proto=3, owner=com.android.settings, cookie=0, requestId=1, userId=0}",
         }) {
        CHECK(!r.line(l));
    }
    CHECK(r.request() == kNone && r.awake());
}

TEST(stream_reports_changes_after_the_history)
{
    FingerprintRequestStream s;
    s.connected(1000);
    // the history: an enrolment that ended, then an authenticate still open
    s.feed(kEnrollStart + "\n" + kLeft1 + "\n" + kLeft0 + "\n" + kAuthStart.substr(0, 40), 1010);
    CHECK(!s.report(1100));
    CHECK(s.in_history());
    s.feed(kAuthStart.substr(40) + "\r\n", 1200);  // the rest of the line, as a pty ends it
    CHECK(!s.report(1600));  // 400 ms quiet: still the history
    const auto first = s.report(1700);
    CHECK(first && *first == kAuth && !s.in_history() && s.reported() == kAuth);
    CHECK(!s.report(1800));  // once
    // live: a line in two pieces
    const std::string done = kSucceeded + "\n";
    s.feed(done.substr(0, 10), 2000);
    CHECK(!s.report(2000));
    s.feed(done.substr(10), 2001);
    const auto end = s.report(2001);
    CHECK(end && *end == kNone);
    // a new connection whose history ends where the last report was: nothing
    s.connected(5000);
    s.feed(kAuthStart + "\n" + kSucceeded + "\n", 5001);
    CHECK(!s.report(5600));
    CHECK(!s.in_history());
    // one whose history ends in another request: reported once it is over
    s.connected(9000);
    s.feed(kEnrollStart + "\n", 9001);
    CHECK(!s.report(9400));
    const auto again = s.report(9501);
    CHECK(again && *again == kEnroll);
}

TEST(stream_history_ends_at_its_limit)
{
    FingerprintRequestStream s;
    s.connected(0);
    uint64_t t = 0;
    bool reported = false;
    // a line every 100 ms: never quiet, the history ends at 5 s
    for (; t < 7000 && !reported; t += 100) {
        s.feed(kAuthStart + "\n", t);
        reported = s.report(t).has_value();
    }
    CHECK(reported && t > FingerprintRequestStream::kHistoryMaxMs && t <= FingerprintRequestStream::kHistoryMaxMs + 100);
    // a line longer than kept is cut, the next one read
    s.feed(std::string(3 * FingerprintRequestStream::kMaxLine, 'x') + "\n" + kSucceeded + "\n", t);
    const auto r = s.report(t);
    CHECK(r && *r == kNone);
    // cut at kMaxLine: what comes after is not read
    const std::string head = "D/fingerprint-service.ranchu: 0x1:authenticate:229: ";
    s.feed(head + std::string(FingerprintRequestStream::kMaxLine - head.size(), ' ') + "AUTHENTICATING operationId=0\n",
           t + 1);
    CHECK(!s.report(t + 1) && s.requests().request() == kNone);
    s.feed(kAuthStart + "\n", t + 2);
    const auto open = s.report(t + 2);
    CHECK(open && *open == kAuth);
}
