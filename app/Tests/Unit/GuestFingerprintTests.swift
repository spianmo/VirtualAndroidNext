// SPDX-License-Identifier: GPL-2.0-or-later
//
// Face ID automatically (VirtualAndroidNext/Bridges/GuestFingerprintRequests.swift;
// README.md, Host bridges): the state machine of the guest's fingerprint
// requests without a guest or a prompt. A request asks once, only while the
// guest screen is up and the app active (a request in the background waits,
// then asks once); passed touches finger 1, a face that does not match
// finger 2, anything else none; a lock screen that keeps listening does not
// ask again; the guest's end of its request withdraws the prompt; leaving
// the screen withdraws it and asks again on the return, Face ID's own sheet
// (inactive) does not; a prompt the system ended (interrupted) asked again
// once the app was away and is back, in either order of the outcome and
// the background, and not without leaving; an enrolment is one prompt and
// touches until it ends, Settings' second enroll session without a prompt;
// one prompt per intent: an authenticate right after an answered request
// (or such a re-request) asks nothing until the guest was quiet for
// longer, a recorded API 37 enrolment followed by Settings' fingerprint
// list listening again after each touch among them (one prompt per
// intent: 3), while another client's request a moment later asks and the
// app or the screen away ends that (a re-request, or a request that came
// while away, asked on the return);
// off, nothing, also on the screen's return. LocalAuthentication's answers
// as outcomes and as the device's biometrics. And the switch (settings.json
// without it, the plan, the van_vm_host a plan makes, the card's state line).
import Foundation
import LocalAuthentication
import VanVMTypes
import XCTest

final class GuestFingerprintTests: XCTestCase {
    typealias Machine = GuestFingerprintRequests

    /// A machine whose start answers requests, the screen up and active
    private func ready() -> Machine {
        var m = Machine()
        XCTAssertEqual(m.begin(enabled: true), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        return m
    }

    func testAuthenticateAsksOnceAndAnswers() {
        var m = ready()
        XCTAssertEqual(m.guestRequested(.authenticate, now: 0), [.prompt(.authenticate, token: 1)])
        XCTAssertEqual(m.prompting, 1)
        // Face ID's sheet makes the app inactive: the prompt goes on
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        XCTAssertEqual(m.promptEnded(token: 1, .passed), [.touch(1)])
        XCTAssertNil(m.prompting)
        // the request goes on (the guest checks the finger): nothing more
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 1), [], "no change")
        XCTAssertEqual(m.guestRequested(.none, now: 2), [])

        // a face that does not match: another finger, once; the lock
        // screen keeps listening and is not asked again
        XCTAssertEqual(m.guestRequested(.authenticate, now: 10), [.prompt(.authenticate, token: 2)])
        XCTAssertEqual(m.promptEnded(token: 2, .failed), [.touch(2)])
        XCTAssertEqual(m.presence(screen: false, phase: .active), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [], "the request had its prompt")
        // cancelled: no touch, no second prompt
        XCTAssertEqual(m.guestRequested(.none, now: 11), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 12), [.prompt(.authenticate, token: 3)])
        XCTAssertEqual(m.promptEnded(token: 3, .none), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        // a stale prompt's outcome is dropped
        XCTAssertEqual(m.promptEnded(token: 1, .passed), [])
    }

    func testOnlyInTheForeground() {
        var m = Machine()
        _ = m.begin(enabled: true)
        // the guest screen closed: the request waits
        XCTAssertEqual(m.guestRequested(.authenticate, now: 0), [])
        // the app in the background, the screen up: still waiting
        XCTAssertEqual(m.presence(screen: true, phase: .background), [])
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        // back: asked once
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 1)])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        // a sheet over the screen withdraws it; the return asks again
        XCTAssertEqual(m.presence(screen: false, phase: .active), [.cancelPrompt])
        XCTAssertEqual(m.promptEnded(token: 1, .none), [], "the withdrawn prompt's outcome")
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 2)])
        // the background withdraws it as well
        XCTAssertEqual(m.presence(screen: true, phase: .background), [.cancelPrompt])
        // the request ended meanwhile: nothing on the return
        XCTAssertEqual(m.guestRequested(.none, now: 1), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
    }

    /// iOS ends the prompt when the app leaves (systemCancel); that outcome
    /// may reach the main queue before or after the background
    func testInterruptedPromptAskedOnTheReturn() {
        var m = ready()
        // the outcome first, while Face ID's sheet keeps the app inactive
        XCTAssertEqual(m.guestRequested(.authenticate, now: 0), [.prompt(.authenticate, token: 1)])
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.promptEnded(token: 1, .interrupted), [])
        XCTAssertEqual(m.presence(screen: true, phase: .background), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 2)])
        // the background first: withdrawn there, the late outcome dropped
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.presence(screen: true, phase: .background), [.cancelPrompt])
        XCTAssertEqual(m.promptEnded(token: 2, .interrupted), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 3)])
        // interrupted without leaving (the sheet gone, the app active again):
        // no answer, no loop
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.promptEnded(token: 3, .interrupted), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        // ... until the guest asks again, which asks at once
        XCTAssertEqual(m.guestRequested(.none, now: 1), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 2), [.prompt(.authenticate, token: 4)])
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.promptEnded(token: 4, .interrupted), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        // ... or the screen goes and comes back
        XCTAssertEqual(m.presence(screen: false, phase: .active), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 5)])
        // interrupted, then the guest's end before the return: nothing on
        // it; its next request asks at once
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.promptEnded(token: 5, .interrupted), [])
        XCTAssertEqual(m.presence(screen: true, phase: .background), [])
        XCTAssertEqual(m.guestRequested(.none, now: 3), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 4), [.prompt(.enroll, token: 6)])
        // an enrolment's interrupted prompt as well
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.promptEnded(token: 6, .interrupted), [])
        XCTAssertEqual(m.presence(screen: true, phase: .background), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.enroll, token: 7)])
        XCTAssertEqual(m.promptEnded(token: 7, .passed), [.enrollTouches(true)])
    }

    /// LocalAuthentication's answers: the prompt's outcome, the device's
    /// biometrics before a start
    func testLocalAuthenticationAnswers() {
        typealias A = GuestFingerprintAuto
        XCTAssertEqual(A.outcome(passed: true, nil), .passed)
        XCTAssertEqual(A.outcome(passed: false, .authenticationFailed), .failed)
        for code: LAError.Code in [.systemCancel, .appCancel, .notInteractive] {
            XCTAssertEqual(A.outcome(passed: false, code), .interrupted, "\(code)")
        }
        for code: LAError.Code in [.userCancel, .userFallback, .biometryLockout, .biometryNotAvailable,
                                   .biometryNotEnrolled, .invalidContext] {
            XCTAssertEqual(A.outcome(passed: false, code), GuestBiometricOutcome.none, "\(code)")
        }
        XCTAssertEqual(A.outcome(passed: false, nil), GuestBiometricOutcome.none)
        XCTAssertEqual(A.state(true, nil, .faceID), .available)
        XCTAssertEqual(A.state(false, .biometryLockout, .faceID), .lockedOut)
        XCTAssertEqual(A.state(false, .biometryNotEnrolled, .touchID), .notEnrolled)
        XCTAssertEqual(A.state(false, .passcodeNotSet, .faceID), .notEnrolled)
        XCTAssertEqual(A.state(false, .biometryNotAvailable, .faceID), .denied, "the app's use refused")
        XCTAssertEqual(A.state(false, .biometryNotAvailable, .none), GuestBiometrics.none, "no biometry")
        XCTAssertEqual(A.state(false, nil, .none), GuestBiometrics.none)
    }

    func testTheGuestsEndWithdrawsThePrompt() {
        var m = ready()
        XCTAssertEqual(m.guestRequested(.authenticate, now: 0), [.prompt(.authenticate, token: 1)])
        XCTAssertEqual(m.guestRequested(.none, now: 1), [.cancelPrompt])
        XCTAssertEqual(m.promptEnded(token: 1, .none), [])
        // another request while one is asked: the first withdrawn
        XCTAssertEqual(m.guestRequested(.authenticate, now: 2), [.prompt(.authenticate, token: 2)])
        XCTAssertEqual(m.guestRequested(.enroll, now: 3), [.cancelPrompt, .prompt(.enroll, token: 3)])
        XCTAssertEqual(m.promptEnded(token: 2, .passed), [])
        XCTAssertEqual(m.promptEnded(token: 3, .none), [])
        // the runs end: nothing left
        XCTAssertEqual(m.guestRequested(.authenticate, now: 4), [.prompt(.authenticate, token: 4)])
        XCTAssertEqual(m.end(), [.cancelPrompt])
        XCTAssertEqual(m.request, .none)
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
    }

    func testEnrolmentIsOnePromptAndTouches() {
        var m = ready()
        // Settings' find-sensor step: one prompt, then touches
        XCTAssertEqual(m.guestRequested(.enroll, now: 10), [.prompt(.enroll, token: 1)])
        XCTAssertEqual(m.promptEnded(token: 1, .passed), [.enrollTouches(true)])
        XCTAssertTrue(m.touching)
        // its end (cancelled after the first touch), then the enrolling
        // step's enroll 0.2 s later: on without a prompt
        XCTAssertEqual(m.guestRequested(.none, now: 10.5), [.enrollTouches(false)])
        XCTAssertEqual(m.guestRequested(.enroll, now: 10.7), [.enrollTouches(true)])
        XCTAssertEqual(m.guestRequested(.none, now: 20), [.enrollTouches(false)])
        // a later enrolment asks again
        XCTAssertEqual(m.guestRequested(.enroll, now: 20 + Machine.enrollmentGap + 1), [.prompt(.enroll, token: 2)])
        // a failed or cancelled prompt enrols nothing
        XCTAssertEqual(m.promptEnded(token: 2, .failed), [])
        XCTAssertFalse(m.touching)
        XCTAssertEqual(m.guestRequested(.none, now: 40), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 40.2), [.prompt(.enroll, token: 3)], "no grant after a failure")
        XCTAssertEqual(m.promptEnded(token: 3, .none), [])
        // an authenticate between two enrolls ends the grant (one at the
        // enrolment's end is a re-request: no prompt)
        XCTAssertEqual(m.guestRequested(.none, now: 50), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 60), [.prompt(.enroll, token: 4)])
        XCTAssertEqual(m.promptEnded(token: 4, .passed), [.enrollTouches(true)])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 61), [.enrollTouches(false)])
        XCTAssertTrue(m.rerequest)
        XCTAssertEqual(m.guestRequested(.none, now: 61.5), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 62), [.prompt(.enroll, token: 5)])
        XCTAssertEqual(m.promptEnded(token: 5, .passed), [.enrollTouches(true)])
        // the runs end while it touches
        XCTAssertEqual(m.end(), [.enrollTouches(false)])
    }

    /// One prompt per intent: a client that listens again right after each
    /// answered request (Settings' fingerprint list after every identified
    /// touch) gets no prompt for it, as long as it keeps doing so; the
    /// guest's quiet for longer than rerequestGap ends that
    func testReRequestAfterAnAnsweredOneAsksNothing() {
        let gap = Machine.rerequestGap
        var m = ready()
        XCTAssertEqual(m.guestRequested(.authenticate, now: 10), [.prompt(.authenticate, token: 1)])
        XCTAssertEqual(m.promptEnded(token: 1, .passed), [.touch(1)])
        XCTAssertFalse(m.rerequest)
        XCTAssertEqual(m.guestRequested(.none, now: 10.6), [])
        // again 30 ms later, Face ID's sheet still up: no prompt, nor once
        // the sheet went
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 10.63), [])
        XCTAssertTrue(m.rerequest)
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        // a touch of the panel's key ends it, the client listens again: still
        // a re-request, also at the window's last moment
        XCTAssertEqual(m.guestRequested(.none, now: 40), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 40 + gap), [])
        XCTAssertTrue(m.rerequest)
        // the guest quiet for longer: the next request asks
        XCTAssertEqual(m.guestRequested(.none, now: 50), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 50 + gap + 0.01), [.prompt(.authenticate, token: 2)])
        XCTAssertFalse(m.rerequest)
        // a failed, a cancelled or a withdrawn prompt opens no window
        XCTAssertEqual(m.promptEnded(token: 2, .failed), [.touch(2)])
        XCTAssertEqual(m.guestRequested(.none, now: 60), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 60.05), [.prompt(.authenticate, token: 3)])
        XCTAssertEqual(m.promptEnded(token: 3, .none), [])
        XCTAssertEqual(m.guestRequested(.none, now: 70), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 70.05), [.prompt(.authenticate, token: 4)])
        XCTAssertEqual(m.guestRequested(.none, now: 71), [.cancelPrompt])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 71.05), [.prompt(.authenticate, token: 5)])
        // an enroll is never a re-request (its own grant: enrollmentGap)
        XCTAssertEqual(m.promptEnded(token: 5, .passed), [.touch(1)])
        XCTAssertEqual(m.guestRequested(.none, now: 80), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 80.05), [.prompt(.enroll, token: 6)])
        // an enrolment's end opens it: an authenticate right after goes on
        XCTAssertEqual(m.promptEnded(token: 6, .passed), [.enrollTouches(true)])
        XCTAssertEqual(m.guestRequested(.none, now: 90), [.enrollTouches(false)])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 90.3), [])
        XCTAssertTrue(m.rerequest)
        // the runs' end ends it
        XCTAssertEqual(m.guestRequested(.none, now: 92), [])
        XCTAssertEqual(m.begin(enabled: true), [])
        _ = m.presence(screen: true, phase: .active)
        XCTAssertEqual(m.guestRequested(.authenticate, now: 92.05), [.prompt(.authenticate, token: 7)])
    }

    /// The re-request rule only breaks a loop: another client's request a
    /// moment after an answered one asks (an app's BiometricPrompt once the
    /// lock screen went, the lock screen again after the display off and
    /// on), and the app or the guest screen away ends the window: a
    /// re-request that went on without a prompt, or a request that comes
    /// while away, is asked once they are back
    func testOnlyAnAuthenticateAtOnceIsAReRequest() {
        let gap = Machine.rerequestGap
        var m = ready()
        // the lock screen unlocked by Face ID; an app's BiometricPrompt
        // 0.8 s after its end, Face ID's sheet still up: asked once it went
        XCTAssertEqual(m.guestRequested(.authenticate, now: 10), [.prompt(.authenticate, token: 1)])
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [])
        XCTAssertEqual(m.promptEnded(token: 1, .passed), [.touch(1)])
        XCTAssertEqual(m.guestRequested(.none, now: 10.6), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 11.4), [])
        XCTAssertFalse(m.rerequest)
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 2)])
        XCTAssertEqual(m.promptEnded(token: 2, .passed), [.touch(1)])
        // the lock screen after the display off and on, 1.4 s after: asked
        XCTAssertEqual(m.guestRequested(.none, now: 12), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 13.4), [.prompt(.authenticate, token: 3)])
        XCTAssertEqual(m.promptEnded(token: 3, .passed), [.touch(1)])
        // a re-request, then the app in the background: asked on the return
        XCTAssertEqual(m.guestRequested(.none, now: 14), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 14.03), [])
        XCTAssertTrue(m.rerequest)
        XCTAssertEqual(m.presence(screen: true, phase: .inactive), [], "Face ID's sheet is not away")
        XCTAssertTrue(m.rerequest)
        XCTAssertEqual(m.presence(screen: true, phase: .background), [])
        XCTAssertFalse(m.rerequest)
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 4)])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [], "once")
        // passed: the client listening again at once is a re-request again;
        // the guest screen covered and back asks it as well
        XCTAssertEqual(m.promptEnded(token: 4, .passed), [.touch(1)])
        XCTAssertEqual(m.guestRequested(.none, now: 45), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 45.02), [])
        XCTAssertTrue(m.rerequest)
        XCTAssertEqual(m.presence(screen: false, phase: .active), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 5)])
        // the app gone right after an answered request: an authenticate at
        // once while away is no re-request, asked on the return
        XCTAssertEqual(m.promptEnded(token: 5, .passed), [.touch(1)])
        XCTAssertEqual(m.guestRequested(.none, now: 50), [])
        XCTAssertEqual(m.presence(screen: true, phase: .background), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 50.2), [])
        XCTAssertFalse(m.rerequest)
        XCTAssertEqual(m.presence(screen: true, phase: .active), [.prompt(.authenticate, token: 6)])
        // ... also when the answered request ends while away, and when the
        // return comes within the window
        XCTAssertEqual(m.promptEnded(token: 6, .passed), [.touch(1)])
        XCTAssertEqual(m.presence(screen: true, phase: .background), [])
        XCTAssertEqual(m.guestRequested(.none, now: 60), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 60 + gap / 2), [.prompt(.authenticate, token: 7)])
        XCTAssertFalse(m.rerequest)
        // a re-request the guest ends without a touch, its retry later: asked
        XCTAssertEqual(m.promptEnded(token: 7, .passed), [.touch(1)])
        XCTAssertEqual(m.guestRequested(.none, now: 70), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 70.05), [])
        XCTAssertTrue(m.rerequest)
        XCTAssertEqual(m.guestRequested(.none, now: 80), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 81.5), [.prompt(.authenticate, token: 8)])
        // a re-request that the guest ends while away asks nothing on the
        // return
        XCTAssertEqual(m.promptEnded(token: 8, .passed), [.touch(1)])
        XCTAssertEqual(m.guestRequested(.none, now: 90), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 90.05), [])
        XCTAssertEqual(m.presence(screen: false, phase: .active), [])
        XCTAssertEqual(m.guestRequested(.none, now: 91), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        XCTAssertEqual(m.request, .none)
    }

    /// A recorded API 37 enrolment in Settings on an iPhone (seconds of the
    /// session log's minute): one prompt for the enrolment, then Settings'
    /// fingerprint list listening again 11-67 ms after each touch of a
    /// passed prompt, its request coming while Face ID's sheet still kept
    /// the app inactive; the list left (none), then the lock screen after
    /// the display off and on. One prompt per intent is 3: the enrolment's,
    /// the list's first (2.6 s after the enrolment's end: a person tapped
    /// Done), the lock screen's; 2 touches
    func testRecordedSettingsListAfterAnEnrolment() {
        enum Event {
            case request(GuestFingerprintRequest)
            case phase(GuestAppPhase)
            /// Face ID passed (the prompt showing, if any, ends so)
            case passed
        }
        let recorded: [(Double, Event)] = [
            (47.234, .request(.enroll)), (47.360, .phase(.inactive)), (48.040, .passed),
            (48.063, .request(.none)), (48.234, .request(.enroll)), (49.837, .request(.none)),
            (50.332, .phase(.active)),
            (52.485, .request(.authenticate)), (52.534, .phase(.inactive)), (52.997, .passed),
            (53.009, .request(.none)), (53.076, .request(.authenticate)),
            (55.363, .phase(.active)), (55.418, .phase(.inactive)), (55.859, .passed),
            (55.867, .request(.none)), (55.878, .request(.authenticate)),
            (58.216, .phase(.active)), (58.285, .phase(.inactive)), (58.723, .passed),
            (58.736, .request(.none)), (58.767, .request(.authenticate)),
            (61.082, .phase(.active)), (61.141, .phase(.inactive)), (61.568, .passed),
            (61.586, .request(.none)), (61.615, .request(.authenticate)),
            (63.932, .phase(.active)), (63.999, .phase(.inactive)), (64.433, .passed),
            (64.445, .request(.none)), (64.460, .request(.authenticate)),
            (65.942, .request(.none)), (66.778, .phase(.active)),
            (72.146, .request(.authenticate)), (72.216, .phase(.inactive)), (72.656, .passed),
            (72.666, .request(.none)), (74.965, .phase(.active)),
        ]
        var m = ready()
        var prompts: [GuestFingerprintRequest] = []
        var touches: [Int32] = []
        for (t, event) in recorded {
            var actions: [Machine.Action] = []
            switch event {
            case let .request(r): actions = m.guestRequested(r, now: t)
            case let .phase(p): actions = m.presence(screen: true, phase: p)
            case .passed:
                if let token = m.prompting { actions = m.promptEnded(token: token, .passed) }
            }
            for action in actions {
                switch action {
                case let .prompt(r, _): prompts.append(r)
                case let .touch(f): touches.append(f)
                default: break
                }
            }
        }
        XCTAssertEqual(prompts, [.enroll, .authenticate, .authenticate], "one prompt per intent")
        XCTAssertEqual(touches, [1, 1])
        XCTAssertEqual(m.request, .none)
        XCTAssertNil(m.prompting)
    }

    func testOffAsksNothing() {
        var m = Machine()
        _ = m.begin(enabled: false)
        _ = m.presence(screen: true, phase: .active)
        XCTAssertEqual(m.guestRequested(.authenticate, now: 0), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 1), [])
        XCTAssertEqual(m.request, .enroll, "followed all the same")
        // the screen's return asks nothing either
        XCTAssertEqual(m.presence(screen: false, phase: .active), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [])
        // the next start's
        XCTAssertEqual(m.begin(enabled: true), [])
        XCTAssertEqual(m.request, .none)
        XCTAssertEqual(m.guestRequested(.enroll, now: 2), [.prompt(.enroll, token: 1)])
    }

    // ---- the switch, the plan, van_vm_host ----

    func testSwitchFromSettingsWithoutIt() throws {
        let old = Data(#"{"camera":false,"microphone":true,"location":true,"network":true}"#.utf8)
        let s = try JSONDecoder().decode(GuestPeripheralSwitches.self, from: old)
        XCTAssertFalse(s.camera)
        XCTAssertTrue(s.autoFingerprint, "on by default")
        var off = GuestPeripheralSwitches()
        off.autoFingerprint = false
        let again = try JSONDecoder().decode(GuestPeripheralSwitches.self, from: JSONEncoder().encode(off))
        XCTAssertFalse(again.autoFingerprint)
        let bad = Data(#"{"autoFingerprint":"yes"}"#.utf8)
        XCTAssertTrue(try JSONDecoder().decode(GuestPeripheralSwitches.self, from: bad).autoFingerprint)
    }

    func testPlanAnswersRequestsWithBiometrics() {
        let permissions = GuestPermissionSnapshot(camera: .granted, microphone: .granted, location: .granted)
        var host = GuestHostCapabilities(cameras: [], sensors: 0)
        for b: GuestBiometrics in [.none, .notEnrolled, .denied] {
            host.biometrics = b
            XCTAssertFalse(GuestPeripheralDecision.plan(GuestPeripheralSwitches(), permissions, host).fingerprintRequests,
                           "\(b): no prompt")
        }
        host.biometrics = .available
        let on = GuestPeripheralDecision.plan(GuestPeripheralSwitches(), permissions, host)
        XCTAssertTrue(on.fingerprintRequests)
        XCTAssertTrue(on.summary.hasSuffix(", fingerprint requests"))
        var off = GuestPeripheralSwitches()
        off.autoFingerprint = false
        XCTAssertFalse(GuestPeripheralDecision.plan(off, permissions, host).fingerprintRequests)
        // locked out at the start: the prompts say so, the start answers
        host.biometrics = .lockedOut
        XCTAssertTrue(GuestPeripheralDecision.plan(GuestPeripheralSwitches(), permissions, host).fingerprintRequests)
    }

    /// The card's state line: the device's biometrics while on, then as
    /// the other switches' (a lockout says nothing of its own)
    func testCardStateOfTheBiometrics() {
        typealias S = DeviceFeatures.State
        func state(_ on: Bool, _ b: GuestBiometrics, _ inUse: Bool?) -> S {
            DeviceFeatures.state(on: on, biometrics: b, inUse: inUse)
        }
        XCTAssertEqual(state(true, .denied, nil), .offInSettings)
        XCTAssertEqual(state(true, .denied, false), .offInSettings)
        XCTAssertEqual(state(true, .notEnrolled, nil), .notSetUp, "not iOS Settings' refusal")
        XCTAssertEqual(state(true, .notEnrolled, false), .notSetUp)
        XCTAssertEqual(state(true, .none, nil), .unavailable)
        XCTAssertEqual(state(true, .lockedOut, nil), .none)
        XCTAssertEqual(state(true, .lockedOut, true), .inUse)
        XCTAssertEqual(state(true, .available, true), .inUse)
        XCTAssertEqual(state(true, .available, false), .notInThisRun)
        XCTAssertEqual(state(true, .available, nil), .none)
        XCTAssertEqual(state(false, .notEnrolled, nil), .none, "off: nothing to say")
        XCTAssertEqual(state(false, .denied, true), .inUseUntilStop)
    }

    func testHostReadsRequestsOnlyWithThePlan() throws {
        let bridges = GuestBridges()
        var plan = GuestPeripheralPlan()
        XCTAssertNil(bridges.makeHost(plan).fingerprint_request, "the runtime reads no request")
        plan.fingerprintRequests = true
        let host = bridges.makeHost(plan)
        XCTAssertEqual(host.version, VAN_VM_HOST_VERSION)
        XCTAssertGreaterThanOrEqual(VAN_VM_HOST_VERSION, 3, "fingerprint_request is version 3's")
        XCTAssertEqual(host.size, UInt64(MemoryLayout<van_vm_host>.size))
        let request = try XCTUnwrap(host.fingerprint_request)
        // the runtime's call hops to the main queue (nothing begun: no prompt)
        request(host.opaque, GuestFingerprintRequest.authenticate.rawValue)
        let hop = expectation(description: "main queue")
        DispatchQueue.main.async { hop.fulfill() }
        wait(for: [hop], timeout: 5)
    }
}
