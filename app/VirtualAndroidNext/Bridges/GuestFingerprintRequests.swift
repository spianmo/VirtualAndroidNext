// SPDX-License-Identifier: GPL-2.0-or-later
//
// Face ID automatically (README.md, Host bridges: the fingerprint): the
// guest's fingerprint requests (van/vm.h's van_vm_host.fingerprint_request:
// its HAL waits for a finger to authenticate or to enrol, or for none)
// answered with Face ID or Touch ID, as a pure state machine the unit tests
// drive; GuestFingerprintAuto (GuestFingerprint.swift) runs its actions.
//
// - A prompt only while the guest screen is up with nothing over it and
//   the app is active; a request that comes otherwise waits and is asked
//   once the screen is back. A prompt the app leaves (the background, the
//   guest screen closed or covered) is invalidated and asked again on the
//   return; Face ID's own sheet (the app inactive) does not end it. A
//   prompt the system ended (interrupted: iOS cancels it when the app
//   leaves, which may come before the app's background) is asked again
//   once the app was in the background or the screen away and is back; an
//   interruption without that is no answer (no loop).
// - Once per request: one prompt; passed touches the owner's finger (1),
//   a face that did not match another (2), anything else (cancelled, no
//   biometrics, a lockout) none; nothing more until the guest asks again (a
//   lock screen that keeps listening after a wrong finger does not loop).
//   The guest's end of its request, or another request, invalidates the
//   prompt showing.
// - One prompt per intent: an authenticate that starts within
//   rerequestGap seconds of the end of a request that finger 1 answered
//   (a passed prompt's touch, an enrolment's touches) or that was itself
//   such a re-request goes on without a prompt (a client that listens
//   again at once after each identified touch gets one prompt, not one
//   per touch); the guest's quiet for longer ends that, and so does the
//   app or the guest screen going away: a re-request then, and any
//   request that comes while they are away, is asked once they are back.
// - Enrolment: one prompt, then touches paced like a real finger (down,
//   lifted, the next) until the guest's enroll ends; an enroll that starts
//   within enrollmentGap seconds of the last passed one's end goes on
//   without a prompt (Settings' enrolment is two enroll sessions, its
//   find-sensor step's and the enrolling step's, 0.2 s apart). A failed or
//   cancelled prompt enrols nothing (no stranger's finger is enrolled).
import Foundation

/// What the guest's fingerprint HAL waits for (enum van_vm_fingerprint_request)
enum GuestFingerprintRequest: Int32, Sendable {
    case none = 0
    case authenticate = 1
    case enroll = 2
}

/// How a Face ID or Touch ID prompt ended
enum GuestBiometricOutcome: Equatable, Sendable {
    /// The owner
    case passed
    /// A face or finger that did not match
    case failed
    /// Cancelled, no biometrics, locked out: no answer
    case none
    /// Ended by the system (the app left, another app came in front): asked
    /// again on the return
    case interrupted
}

/// The application's state for a prompt (SwiftUI's ScenePhase)
enum GuestAppPhase: Sendable {
    case active, inactive, background
}

struct GuestFingerprintRequests: Sendable {
    enum Action: Equatable, Sendable {
        /// Ask Face ID or Touch ID for this request (the prompt's token)
        case prompt(GuestFingerprintRequest, token: Int)
        /// Invalidate the prompt showing (its outcome is dropped)
        case cancelPrompt
        /// One touch of the sensor: the finger down, then lifted
        case touch(Int32)
        /// The enrolment's paced touches on or off
        case enrollTouches(Bool)
    }

    /// Seconds after a passed enrolment's end in which the next enroll goes
    /// on without a prompt
    static let enrollmentGap = 5.0
    /// Seconds after the end of a request finger 1 answered (or of a
    /// re-request) in which the guest's next authenticate, the app and the
    /// guest screen there all the while, is a re-request: no prompt (a
    /// client listening again at once does so within tens of milliseconds,
    /// a third of a second on a busy guest; another client asks seconds
    /// after the last one's end)
    static let rerequestGap = 0.5

    /// The switch and the device's biometrics, for this start's runs
    private(set) var enabled = false
    private(set) var request: GuestFingerprintRequest = .none
    /// The token of the prompt showing
    private(set) var prompting: Int?
    /// The enrolment's touches run
    private(set) var touching = false
    // this request had its prompt (or is having it)
    private var asked = false
    // its prompt was interrupted: asked again once the app or the screen
    // was away and is back
    private var awaitingReturn = false
    /// This request is a re-request: it goes on without a prompt
    private(set) var rerequest = false
    // finger 1 answered this request, or it is a re-request: its end opens
    // the re-request window (not while away)
    private var answered = false
    private var rerequestUntil: Double?
    /// The guest screen is up with nothing over it
    private(set) var screen = false
    private var phase = GuestAppPhase.background
    private var enrollGrantUntil: Double?
    private var tokens = 0

    /// A start's runs begin: requests answered when `enabled`
    mutating func begin(enabled: Bool) -> [Action] {
        let actions = end()
        self.enabled = enabled
        return actions
    }

    /// The runs ended: the prompt and the touches stop, the request is over
    mutating func end() -> [Action] {
        var actions = stop()
        if touching {
            touching = false
            actions.append(.enrollTouches(false))
        }
        enabled = false
        request = .none
        asked = false
        awaitingReturn = false
        enrollGrantUntil = nil
        rerequest = false
        answered = false
        rerequestUntil = nil
        return actions
    }

    /// The guest's request changed (now: seconds of a monotonic clock)
    mutating func guestRequested(_ r: GuestFingerprintRequest, now: Double) -> [Action] {
        guard r != request else { return [] }
        var actions = stop()
        if request == .enroll, touching {
            touching = false
            actions.append(.enrollTouches(false))
            enrollGrantUntil = now + Self.enrollmentGap
        }
        if request != .none {
            rerequestUntil = answered && !away ? now + Self.rerequestGap : nil
        }
        if r == .authenticate { enrollGrantUntil = nil }
        request = r
        asked = false
        awaitingReturn = false
        rerequest = false
        answered = false
        guard enabled, r != .none else { return actions }
        if r == .enroll, let until = enrollGrantUntil, now <= until {
            enrollGrantUntil = nil
            asked = true
            touching = true
            answered = true
            return actions + [.enrollTouches(true)]
        }
        if r == .authenticate, let until = rerequestUntil, now <= until {
            asked = true
            rerequest = true
            answered = true
            return actions
        }
        return actions + ask()
    }

    /// The guest screen is up with nothing over it (`screen`), and the
    /// application's phase
    mutating func presence(screen: Bool, phase: GuestAppPhase) -> [Action] {
        self.screen = screen
        self.phase = phase
        if away {
            awaitingReturn = false
            // the window ends: the next authenticate is no re-request, and
            // one that went on without a prompt is asked on the return
            rerequestUntil = nil
            if rerequest {
                rerequest = false
                answered = false
                asked = false
            }
        }
        if prompting != nil, away {
            // left: asked again on the return
            asked = false
            return stop()
        }
        return ask()
    }

    /// The prompt `token` ended
    mutating func promptEnded(token: Int, _ outcome: GuestBiometricOutcome) -> [Action] {
        guard token == prompting else { return [] }
        prompting = nil
        switch (request, outcome) {
        case (.authenticate, .passed):
            answered = true
            return [.touch(1)]
        case (.authenticate, .failed): return [.touch(2)]
        case (.enroll, .passed):
            touching = true
            answered = true
            return [.enrollTouches(true)]
        case (_, .interrupted):
            // asked again once the app or the screen was away and is back
            // (a prompt showing has both up: leaving withdraws it)
            asked = false
            awaitingReturn = true
            return []
        default: return []
        }
    }

    /// The app in the background, or the guest screen closed or covered
    private var away: Bool { !screen || phase == .background }

    private mutating func ask() -> [Action] {
        guard enabled, request != .none, !asked, !awaitingReturn, prompting == nil, screen, phase == .active else {
            return []
        }
        asked = true
        tokens += 1
        prompting = tokens
        return [.prompt(request, token: tokens)]
    }

    private mutating func stop() -> [Action] {
        guard prompting != nil else { return [] }
        prompting = nil
        return [.cancelPrompt]
    }
}
