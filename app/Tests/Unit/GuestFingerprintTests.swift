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
// (inactive) does not; an enrolment is one prompt and touches until it
// ends, Settings' second enroll session without a prompt; off, nothing. And
// the switch (settings.json without it, the plan, the van_vm_host a plan
// makes).
import Foundation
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
        XCTAssertEqual(m.guestRequested(.authenticate, now: 3), [.prompt(.authenticate, token: 2)])
        XCTAssertEqual(m.promptEnded(token: 2, .failed), [.touch(2)])
        XCTAssertEqual(m.presence(screen: false, phase: .active), [])
        XCTAssertEqual(m.presence(screen: true, phase: .active), [], "the request had its prompt")
        // cancelled: no touch, no second prompt
        XCTAssertEqual(m.guestRequested(.none, now: 4), [])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 5), [.prompt(.authenticate, token: 3)])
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
        // an authenticate between two enrolls ends the grant
        XCTAssertEqual(m.guestRequested(.none, now: 50), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 60), [.prompt(.enroll, token: 4)])
        XCTAssertEqual(m.promptEnded(token: 4, .passed), [.enrollTouches(true)])
        XCTAssertEqual(m.guestRequested(.authenticate, now: 61), [.enrollTouches(false), .prompt(.authenticate, token: 5)])
        XCTAssertEqual(m.promptEnded(token: 5, .none), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 62), [.prompt(.enroll, token: 6)])
        XCTAssertEqual(m.promptEnded(token: 6, .passed), [.enrollTouches(true)])
        // the runs end while it touches
        XCTAssertEqual(m.end(), [.enrollTouches(false)])
    }

    func testOffAsksNothing() {
        var m = Machine()
        _ = m.begin(enabled: false)
        _ = m.presence(screen: true, phase: .active)
        XCTAssertEqual(m.guestRequested(.authenticate, now: 0), [])
        XCTAssertEqual(m.guestRequested(.enroll, now: 1), [])
        XCTAssertEqual(m.request, .enroll, "followed all the same")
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
        XCTAssertFalse(GuestPeripheralDecision.plan(GuestPeripheralSwitches(), permissions, host).fingerprintRequests,
                       "no Face ID or Touch ID set up")
        host.biometrics = true
        let on = GuestPeripheralDecision.plan(GuestPeripheralSwitches(), permissions, host)
        XCTAssertTrue(on.fingerprintRequests)
        XCTAssertTrue(on.summary.hasSuffix(", fingerprint requests"))
        var off = GuestPeripheralSwitches()
        off.autoFingerprint = false
        XCTAssertFalse(GuestPeripheralDecision.plan(off, permissions, host).fingerprintRequests)
    }

    func testHostReadsRequestsOnlyWithThePlan() throws {
        let bridges = GuestBridges()
        var plan = GuestPeripheralPlan()
        XCTAssertNil(bridges.makeHost(plan).fingerprint_request, "the runtime reads no request")
        plan.fingerprintRequests = true
        let host = bridges.makeHost(plan)
        XCTAssertEqual(host.version, 3, "VAN_VM_HOST_VERSION 3: fingerprint_request")
        XCTAssertEqual(host.size, UInt64(MemoryLayout<van_vm_host>.size))
        let request = try XCTUnwrap(host.fingerprint_request)
        // the runtime's call hops to the main queue (nothing begun: no prompt)
        request(host.opaque, GuestFingerprintRequest.authenticate.rawValue)
        let hop = expectation(description: "main queue")
        DispatchQueue.main.async { hop.fulfill() }
        wait(for: [hop], timeout: 5)
    }
}
