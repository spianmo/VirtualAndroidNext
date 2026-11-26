// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's fingerprint sensor touched from the guest screen's panel:
// Face ID or Touch ID, where the device has it set up, decides whose
// finger touches it (locked out: the device's passcode; refused the app in
// iOS Settings: none; GuestPeripheralDecision.fingerprintCheck and
// .fingerprint). And Face ID
// automatically (GuestFingerprintAuto): the guest's requests
// (van_vm_host.fingerprint_request) answered by a prompt of their own, as
// GuestFingerprintRequests decides (one per request, none for a
// re-request right after an answered one).
import LocalAuthentication
import SwiftUI

/// The guest's fingerprint sensor on the device: Face ID or Touch ID,
/// where it is set up, decides whose finger touches it
@MainActor
enum GuestFingerprint {
    /// The panel item's symbol: the device's biometry, asked once (an
    /// LAContext's query is a call to the system, too slow for every
    /// redraw of the guest screen)
    static let symbol: String = {
        let context = LAContext()
        _ = context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: nil)
        return context.biometryType == .faceID ? "faceid" : "touchid"
    }()

    /// A touch, checked as GuestPeripheralDecision.fingerprintCheck decides
    /// from the device's biometrics: the owner's finger once Face ID or
    /// Touch ID passed (locked out, the device's passcode), another finger
    /// when they failed, none when the check was cancelled; at once where
    /// neither is set up or the device has none; none where iOS Settings
    /// refuse the app Face ID or Touch ID, and then the text to show
    @discardableResult
    static func touch(_ session: GuestSession) -> String? {
        let device = GuestFingerprintAuto.deviceBiometrics()
        let policy: LAPolicy
        switch GuestPeripheralDecision.fingerprintCheck(device.state) {
        case .atOnce:
            press(session, GuestPeripheralDecision.fingerprint(biometrics: false, passed: false, cancelled: false))
            return nil
        case .refused:
            session.log("fingerprint: the button touches nothing: the app's biometrics are off in iOS Settings")
            return refusedText(device.type)
        case .biometrics: policy = .deviceOwnerAuthenticationWithBiometrics
        case .passcode: policy = .deviceOwnerAuthentication
        }
        let context = LAContext()
        let reason = String(localized: "Touch Android's fingerprint sensor")
        context.evaluatePolicy(policy, localizedReason: reason) { passed, error in
            let cancelled = (error as? LAError).map { [.userCancel, .systemCancel, .appCancel].contains($0.code) }
                ?? false
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    press(session, GuestPeripheralDecision.fingerprint(biometrics: true, passed: passed,
                                                                       cancelled: cancelled))
                }
            }
        }
        return nil
    }

    /// The fingerprint button with the app's Face ID or Touch ID refused
    /// in iOS Settings (the Device features card's fingerprint row too)
    static func refusedText(_ type: LABiometryType) -> String {
        let name = type == .touchID ? "Touch ID" : "Face ID"  // i18n-verbatim: Apple's names
        return String(localized: "\(name) is off for this app in iOS Settings: the fingerprint button touches nothing",
                      comment: "Face ID or Touch ID")
    }

    /// The finger down for half a second
    private static func press(_ session: GuestSession, _ finger: Int32?) {
        guard let finger else { return }
        session.fingerprint(finger)
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 500_000_000)
            session.fingerprint(0)
        }
    }
}

/// Face ID automatically: the guest's fingerprint requests to the state
/// machine (GuestFingerprintRequests), its actions run here: Face ID or
/// Touch ID asked (LAContext, invalidated when the machine cancels it), the
/// finger pushed to the run in progress (`output`: GuestSession's sink).
/// The runtime's callback comes on its thread and hops to the main queue;
/// the rest is the main actor's.
final class GuestFingerprintAuto: @unchecked Sendable {
    private let output: GuestSinkBox
    /// A line for the session log (main queue)
    var onLog: (@MainActor @Sendable (String) -> Void)?

    // main queue
    private(set) var machine = GuestFingerprintRequests()
    private var context: LAContext?
    private var touches: Task<Void, Never>?

    init(output: GuestSinkBox) {
        self.output = output
    }

    /// The device's biometrics: whether a prompt can run (set up, allowed;
    /// GuestBiometrics), and their kind (also when not set up); none in the
    /// macOS viewer, which has no guest screen to ask over (so its runs read
    /// no requests)
    static func biometrics() -> (state: GuestBiometrics, type: LABiometryType) {
#if os(macOS)
        (.none, .none)
#else
        deviceBiometrics()
#endif
    }

    /// The device's biometrics as canEvaluatePolicy answers (also in the
    /// macOS build): the fingerprint button's check (GuestFingerprint.touch)
    static func deviceBiometrics() -> (state: GuestBiometrics, type: LABiometryType) {
        let context = LAContext()
        var error: NSError?
        let ok = context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: &error)
        let code = error.flatMap { $0.domain == LAErrorDomain ? LAError.Code(rawValue: $0.code) : nil }
        return (state(ok, code, context.biometryType), context.biometryType)
    }

    /// canEvaluatePolicy's answer as GuestBiometrics: a lockout can still
    /// prompt (the prompt reports it), a refused permission is iOS
    /// Settings' (LAError.biometryNotAvailable of a device that has the
    /// biometry), not set up (no face or finger, no passcode) and none
    /// (no biometry) are not
    static func state(_ ok: Bool, _ code: LAError.Code?, _ type: LABiometryType) -> GuestBiometrics {
        if ok { return .available }
        switch code {
        case .biometryLockout?: return .lockedOut
        case .biometryNotEnrolled?, .passcodeNotSet?: return .notEnrolled
        case .biometryNotAvailable? where type != .none: return .denied
        default: return .none
        }
    }

    /// How evaluatePolicy ended, for the state machine: passed; a face or
    /// finger that did not match; ended by the system or another app's
    /// context (not ours: a withdrawn prompt's outcome is dropped before),
    /// or refused because the app was not in front, interrupted; anything
    /// else (cancelled, locked out, not available) none
    static func outcome(passed: Bool, _ code: LAError.Code?) -> GuestBiometricOutcome {
        if passed { return .passed }
        switch code {
        case .authenticationFailed?: return .failed
        case .systemCancel?, .appCancel?, .notInteractive?: return .interrupted
        default: return .none
        }
    }

    /// The runtime's call (any thread, at once): to the main queue
    func guestRequested(_ kind: Int32) {
        DispatchQueue.main.async {
            MainActor.assumeIsolated { self.handle(kind) }
        }
    }

    @MainActor
    func handle(_ kind: Int32) {
        let request = GuestFingerprintRequest(rawValue: kind) ?? .none
        onLog?("fingerprint: the guest's request \(Self.name(request))")
        run(machine.guestRequested(request, now: ProcessInfo.processInfo.systemUptime))
        if machine.rerequest {
            onLog?("fingerprint: no prompt: asked again within \(GuestFingerprintRequests.rerequestGap) s of an answered request's end")
        }
    }

    /// A start's runs begin; `enabled`: its plan answers the requests
    @MainActor
    func begin(enabled: Bool) {
        run(machine.begin(enabled: enabled))
    }

    /// The runs ended
    @MainActor
    func end() {
        run(machine.end())
    }

    /// The guest screen up with nothing over it, and the application's phase
    @MainActor
    func presence(screen: Bool, phase: GuestAppPhase) {
        run(machine.presence(screen: screen, phase: phase))
    }

    @MainActor
    private func run(_ actions: [GuestFingerprintRequests.Action]) {
        for action in actions {
            switch action {
            case let .prompt(request, token): prompt(request, token)
            case .cancelPrompt:
                context?.invalidate()
                context = nil
                onLog?("fingerprint: prompt withdrawn")
            case let .touch(finger): press(finger)
            case let .enrollTouches(on): on ? startTouches() : stopTouches()
            }
        }
    }

    @MainActor
    private func prompt(_ request: GuestFingerprintRequest, _ token: Int) {
        let context = LAContext()
        // no passcode fallback: Android's own PIN is the fallback
        context.localizedFallbackTitle = ""
        self.context = context
        onLog?("fingerprint: prompt for \(Self.name(request))")
        let reason = request == .enroll ? String(localized: "Android enrols a fingerprint")
            : String(localized: "Android asks for your fingerprint")
        context.evaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, localizedReason: reason) { passed, error in
            let outcome = Self.outcome(passed: passed, (error as? LAError)?.code)
            let why = (error as? LAError).map { "LAError \($0.code.rawValue)" } ?? ""
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    guard self.machine.prompting == token else { return }
                    self.context = nil
                    self.onLog?("fingerprint: prompt \(outcome) \(why)")
                    self.run(self.machine.promptEnded(token: token, outcome))
                }
            }
        }
    }

    /// The finger down for half a second
    @MainActor
    private func press(_ finger: Int32) {
        onLog?("fingerprint: finger \(finger) touches the sensor")
        output.sink?.fingerprint(finger)
        Task { @MainActor in
            try? await Task.sleep(nanoseconds: 500_000_000)
            self.output.sink?.fingerprint(0)
        }
    }

    /// The enrolment's touches: down for half a second, a second lifted
    @MainActor
    private func startTouches() {
        guard touches == nil else { return }
        onLog?("fingerprint: enrolment touches on")
        touches = Task { @MainActor [output] in
            while !Task.isCancelled {
                output.sink?.fingerprint(1)
                try? await Task.sleep(nanoseconds: 500_000_000)
                output.sink?.fingerprint(0)
                try? await Task.sleep(nanoseconds: 1_000_000_000)
            }
        }
    }

    @MainActor
    private func stopTouches() {
        guard let t = touches else { return }
        t.cancel()
        touches = nil
        output.sink?.fingerprint(0)
        onLog?("fingerprint: enrolment touches off")
    }

    private static func name(_ request: GuestFingerprintRequest) -> String {
        switch request {
        case .none: "none"
        case .authenticate: "authenticate"
        case .enroll: "enroll"
        }
    }
}
