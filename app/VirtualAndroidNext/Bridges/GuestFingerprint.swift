// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's fingerprint sensor touched from the guest screen's panel:
// Face ID or Touch ID, where the device has it set up, decides whose
// finger touches it (GuestPeripheralDecision.fingerprint).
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

    /// A touch: the owner's finger once the device's biometrics passed (or
    /// at once without them), another finger when they failed, none when
    /// the check was cancelled
    static func touch(_ session: GuestSession) {
        let context = LAContext()
        var error: NSError?
        guard context.canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: &error) else {
            press(session, GuestPeripheralDecision.fingerprint(biometrics: false, passed: false, cancelled: false))
            return
        }
        let reason = String(localized: "Touch Android's fingerprint sensor")
        context.evaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, localizedReason: reason) { passed, error in
            let cancelled = (error as? LAError).map { [.userCancel, .systemCancel, .appCancel].contains($0.code) }
                ?? false
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    press(session, GuestPeripheralDecision.fingerprint(biometrics: true, passed: passed,
                                                                       cancelled: cancelled))
                }
            }
        }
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
