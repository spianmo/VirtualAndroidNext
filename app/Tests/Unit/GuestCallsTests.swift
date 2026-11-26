// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's calls (VirtualAndroidNext/Bridges/GuestCalls.swift,
// GuestCallBridge.swift; README.md, Host bridges: calls) without a guest
// or a phone: the hand-off's state machine (iOS's prompt cancelled, by its
// answer or by the return with no call; a call iOS connected and ended as
// its observer reports it; the return's fallback without the observer and
// its grace; Android's end of a call iOS goes on with; another dial while
// one runs, a number iOS does not call from an app, a dial in the
// background: ended at once; an emergency number like any other, never
// simulated, and never refused while another runs or in the background:
// the other followed no more, tel: opened); the bridge's actions (tel: opened, the states pushed); the
// choice in settings.json, in van_vm_host (version 7: every plan takes the
// hand-offs, so an emergency number always reaches the iPhone) and the
// numbers of a simulated incoming call.
import Foundation
import VanVMTypes
import XCTest

final class GuestCallsTests: XCTestCase {
    typealias Machine = GuestCallHandoff

    private func call(_ id: UUID, outgoing: Bool = true, connected: Bool = false, ended: Bool = false)
        -> GuestSystemCall {
        GuestSystemCall(id: id, outgoing: outgoing, connected: connected, ended: ended)
    }

    private let fictional = "+12025550123"

    private func url(_ n: String) -> URL { URL(string: "tel:" + n)! }

    /// A machine with a dial whose prompt is up (the app inactive under it)
    private func prompting(observing: Bool = true, id: UInt32 = 1) -> Machine {
        var m = Machine(observing: observing)
        XCTAssertEqual(m.systemCalls([]), [])
        let a = m.guestDialed(id: id, number: fictional, emergency: false)
        XCTAssertEqual(a.last, .open(url(fictional), id: id))
        XCTAssertEqual(m.appPhase(.inactive), [], "iOS's prompt over the app")
        XCTAssertEqual(m.status?.phase, .confirming)
        return m
    }

    private func states(_ actions: [Machine.Action]) -> [Machine.Action] {
        actions.filter { if case .log = $0 { return false } else { return true } }
    }

    func testThePromptCancelledByIOSsAnswerEndsTheCall() {
        var m = prompting()
        XCTAssertEqual(states(m.openCompleted(id: 1, success: false)), [.state(1, .ended)])
        XCTAssertNil(m.status)
        XCTAssertNil(m.call)
        // the app's return afterwards: nothing more
        XCTAssertEqual(states(m.appPhase(.active)), [])
    }

    func testThePromptCancelledEndsTheCallOnTheReturnWithNoCall() {
        var m = prompting()
        XCTAssertEqual(states(m.openCompleted(id: 1, success: true)), [.state(1, .dialing)])
        // Cancel: the app is active again, no call of iOS's
        XCTAssertEqual(states(m.appPhase(.active)), [.check(token: 1, seconds: Machine.returnGrace)])
        XCTAssertEqual(states(m.checkFired(token: 1)), [.state(1, .ended)])
        XCTAssertNil(m.status)
        XCTAssertEqual(m.checkFired(token: 1), [], "once")
    }

    func testIOSsAnswerAfterTheReturnStillChecks() {
        var m = prompting()
        // the return before the URL's answer: no check yet
        XCTAssertEqual(states(m.appPhase(.active)), [])
        XCTAssertEqual(states(m.openCompleted(id: 1, success: true)),
                       [.state(1, .dialing), .check(token: 1, seconds: Machine.returnGrace)])
        XCTAssertEqual(states(m.checkFired(token: 1)), [.state(1, .ended)])
    }

    func testACallIOSConnectsAndEndsIsFollowed() {
        let other = UUID(), ours = UUID()
        var m = Machine(observing: true)
        // a call of iOS's before the hand-off is not the hand-off's
        XCTAssertEqual(m.systemCalls([call(other, outgoing: true, connected: true)]), [])
        _ = m.guestDialed(id: 7, number: fictional, emergency: false)
        XCTAssertEqual(m.appPhase(.inactive), [])
        XCTAssertEqual(states(m.openCompleted(id: 7, success: true)), [.state(7, .dialing)])
        // the confirmation: iOS's call comes up, the app goes away
        XCTAssertEqual(states(m.systemCalls([call(other, connected: true), call(ours)])), [])
        XCTAssertEqual(m.call?.systemCall, ours)
        XCTAssertEqual(m.status?.phase, .calling)
        XCTAssertEqual(m.appPhase(.background), [])
        XCTAssertEqual(states(m.systemCalls([call(other, connected: true), call(ours, connected: true)])),
                       [.state(7, .active)])
        XCTAssertEqual(m.status?.phase, .connected)
        // back in the app during the call: no fallback
        XCTAssertEqual(states(m.appPhase(.active)), [])
        XCTAssertEqual(states(m.systemCalls([call(other, connected: true),
                                             call(ours, connected: true, ended: true)])),
                       [.state(7, .ended)])
        XCTAssertNil(m.status)
        // the other call ending is not the hand-off's
        XCTAssertEqual(m.systemCalls([call(other, connected: true, ended: true)]), [])
    }

    func testTheReturnsGraceWaitsForIOSsCall() {
        let ours = UUID()
        var m = prompting()
        XCTAssertEqual(states(m.openCompleted(id: 1, success: true)), [.state(1, .dialing)])
        // the confirmation dismissed: active for a moment, then the call
        XCTAssertEqual(states(m.appPhase(.active)), [.check(token: 1, seconds: Machine.returnGrace)])
        XCTAssertEqual(states(m.systemCalls([call(ours)])), [])
        XCTAssertEqual(m.checkFired(token: 1), [], "iOS's call came within the grace")
        XCTAssertEqual(m.appPhase(.background), [])
        XCTAssertEqual(states(m.systemCalls([call(ours, ended: true)])), [.state(1, .ended)])
    }

    func testLeavingAgainCancelsTheCheck() {
        var m = prompting()
        _ = m.openCompleted(id: 1, success: true)
        XCTAssertEqual(states(m.appPhase(.active)), [.check(token: 1, seconds: Machine.returnGrace)])
        XCTAssertEqual(m.appPhase(.inactive), [])
        XCTAssertEqual(m.checkFired(token: 1), [], "a stale check")
        XCTAssertNotNil(m.call)
        XCTAssertEqual(states(m.appPhase(.active)), [.check(token: 2, seconds: Machine.returnGrace)])
        XCTAssertEqual(states(m.checkFired(token: 2)), [.state(1, .ended)])
    }

    func testWithoutTheObserverTheReturnDecides() {
        var m = prompting(observing: false)
        XCTAssertEqual(states(m.openCompleted(id: 1, success: true)), [.state(1, .dialing)])
        XCTAssertEqual(m.appPhase(.background), [])
        // the user comes back (whatever iOS's call does): ended, never active
        XCTAssertEqual(states(m.appPhase(.active)), [.check(token: 1, seconds: Machine.returnGrace)])
        XCTAssertEqual(states(m.checkFired(token: 1)), [.state(1, .ended)])
    }

    func testAndroidsEndLeavesIOSsCallAndTheLine() {
        let ours = UUID()
        var m = prompting()
        _ = m.openCompleted(id: 1, success: true)
        _ = m.systemCalls([call(ours, connected: true)])
        XCTAssertEqual(m.status?.phase, .connected)
        // Android hangs up: no push (its call is gone), the line says iOS's goes on
        XCTAssertEqual(states(m.guestEnded(id: 1)), [])
        XCTAssertEqual(m.status?.phase, .androidEnded)
        XCTAssertEqual(states(m.appPhase(.active)), [])
        XCTAssertEqual(states(m.systemCalls([call(ours, connected: true, ended: true)])), [], "no push")
        XCTAssertNil(m.status)
    }

    func testAndroidsEndBeforeIOSsCallKeepsTheLineUntilTheReturn() {
        let ours = UUID()
        var m = prompting()
        _ = m.openCompleted(id: 1, success: true)
        // iOS took the URL, its prompt may still be up: the line stays
        XCTAssertEqual(states(m.guestEnded(id: 1)), [])
        XCTAssertEqual(m.status?.phase, .androidEnded)
        XCTAssertEqual(states(m.guestEnded(id: 9)), [], "not the hand-off's")
        // confirmed: iOS's call is followed to its end, nothing pushed
        XCTAssertEqual(states(m.systemCalls([call(ours, connected: true)])), [])
        XCTAssertEqual(m.status?.phase, .androidEnded)
        XCTAssertEqual(states(m.systemCalls([call(ours, connected: true, ended: true)])), [])
        XCTAssertNil(m.status)

        // cancelled: the return drops it, nothing pushed
        var c = prompting(id: 2)
        _ = c.openCompleted(id: 2, success: true)
        _ = c.guestEnded(id: 2)
        XCTAssertEqual(states(c.appPhase(.active)), [.check(token: 1, seconds: Machine.returnGrace)])
        XCTAssertEqual(states(c.checkFired(token: 1)), [])
        XCTAssertNil(c.status)

        // Android's end after iOS's call ended is the end
        var e = prompting(id: 3)
        _ = e.openCompleted(id: 3, success: true)
        _ = e.systemCalls([call(ours)])
        XCTAssertEqual(states(e.systemCalls([call(ours, ended: true)])), [.state(3, .ended)])
        XCTAssertEqual(states(e.guestEnded(id: 3)), [])
        XCTAssertNil(e.status)
    }

    func testAndroidsEndWhileThePromptIsUpKeepsTheLine() {
        var m = prompting()
        XCTAssertEqual(states(m.guestEnded(id: 1)), [])
        XCTAssertEqual(m.status?.phase, .androidEnded)
        // the prompt cancelled: nothing to push (Android's call is gone)
        XCTAssertEqual(states(m.openCompleted(id: 1, success: false)), [])
        XCTAssertNil(m.status)
    }

    func testAnotherDialTheBackgroundAndUncallableNumbersEndAtOnce() {
        var m = prompting()
        XCTAssertEqual(states(m.guestDialed(id: 2, number: "2025550124", emergency: false)), [.state(2, .ended)])
        XCTAssertEqual(m.call?.id, 1, "the first one goes on")

        var u = Machine(observing: true)
        for n in ["*#06#", "*21*2025550123#", "12A4", "+", "", "1+2", String(repeating: "1", count: 41)] {
            XCTAssertEqual(states(u.guestDialed(id: 3, number: n, emergency: false)), [.state(3, .ended)], n)
            XCTAssertNil(u.call)
        }

        var b = Machine(observing: true)
        XCTAssertEqual(b.appPhase(.background), [])
        XCTAssertEqual(states(b.guestDialed(id: 4, number: fictional, emergency: false)), [.state(4, .ended)])
        XCTAssertNil(b.call)
    }

    func testAnEmergencyNumberIsAHandoffLikeAnyOther() {
        var m = Machine(observing: true)
        let a = m.guestDialed(id: 5, number: "112", emergency: true)
        XCTAssertEqual(states(a), [.open(url("112"), id: 5)], "tel:, iOS's own prompt; never simulated")
        XCTAssertEqual(m.status, GuestCallStatus(number: "112", emergency: true, phase: .confirming))
        XCTAssertEqual(states(m.openCompleted(id: 5, success: false)), [.state(5, .ended)])
    }

    func testAnEmergencyNumberDuringAnotherHandoffAlwaysOpensTel() {
        // while iOS's prompt of another is up: that one is followed no more
        var p = prompting()
        XCTAssertEqual(states(p.guestDialed(id: 2, number: "112", emergency: true)),
                       [.state(1, .ended), .open(url("112"), id: 2)])
        XCTAssertEqual(p.status, GuestCallStatus(number: "112", emergency: true, phase: .confirming))
        XCTAssertEqual(p.openCompleted(id: 1, success: true), [], "the other's late answer")

        // during a connected one (Android's add call): iOS's emergency call
        // is the one after its prompt, not the other
        let ours = UUID(), sos = UUID()
        var c = prompting()
        _ = c.openCompleted(id: 1, success: true)
        _ = c.systemCalls([call(ours, connected: true)])
        XCTAssertEqual(states(c.guestDialed(id: 2, number: "112", emergency: true)),
                       [.state(1, .ended), .open(url("112"), id: 2)])
        XCTAssertEqual(states(c.openCompleted(id: 2, success: true)), [.state(2, .dialing)])
        XCTAssertEqual(states(c.systemCalls([call(ours, connected: true), call(sos)])), [])
        XCTAssertEqual(c.call?.systemCall, sos)
        XCTAssertEqual(states(c.systemCalls([call(ours, connected: true), call(sos, connected: true)])),
                       [.state(2, .active)])

        // after Android ended its side of one iOS goes on with: nothing to end
        var e = prompting()
        _ = e.openCompleted(id: 1, success: true)
        _ = e.systemCalls([call(ours, connected: true)])
        _ = e.guestEnded(id: 1)
        XCTAssertEqual(e.status?.phase, .androidEnded)
        XCTAssertEqual(states(e.guestDialed(id: 2, number: "112", emergency: true)), [.open(url("112"), id: 2)])
        XCTAssertEqual(e.status?.emergency, true)

        // an ordinary number during the emergency one: busy; an emergency
        // number iOS does not call: ended, the emergency one goes on
        XCTAssertEqual(states(e.guestDialed(id: 3, number: fictional, emergency: false)), [.state(3, .ended)])
        XCTAssertEqual(states(e.guestDialed(id: 4, number: "*112#", emergency: true)), [.state(4, .ended)])
        XCTAssertEqual(e.call?.id, 2)
    }

    func testAnEmergencyNumberInTheBackgroundOpensTelAndIOSsAnswerDecides() {
        var b = Machine(observing: true)
        XCTAssertEqual(b.appPhase(.background), [])
        XCTAssertEqual(states(b.guestDialed(id: 4, number: "911", emergency: true)), [.open(url("911"), id: 4)])
        XCTAssertEqual(states(b.openCompleted(id: 4, success: false)), [.state(4, .ended)])
        XCTAssertNil(b.call)
    }

    func testTheRunsEndForgetTheHandoff() {
        var m = prompting()
        XCTAssertEqual(m.end(), [])
        XCTAssertNil(m.call)
        XCTAssertEqual(m.openCompleted(id: 1, success: true), [], "a late answer")
    }

    func testTelURLs() {
        XCTAssertEqual(Machine.telURL("+12025550123")?.absoluteString, "tel:+12025550123")
        XCTAssertEqual(Machine.telURL("2025550123")?.absoluteString, "tel:2025550123")
        XCTAssertEqual(Machine.telURL("911")?.absoluteString, "tel:911")
        XCTAssertNil(Machine.telURL("*#06#"))
        XCTAssertNil(Machine.telURL("٣٣٣"), "ASCII digits only")
    }

    // ---- the bridge ----

    @MainActor
    func testTheBridgeOpensTelAndPushesTheStates() {
        let box = GuestSinkBox()
        let sink = CallSink()
        box.sink = sink
        let bridge = GuestCallBridge(output: box)
        var opened: [URL] = []
        var answer: (@MainActor @Sendable (Bool) -> Void)?
        bridge.open = { url, done in
            opened.append(url)
            answer = done
        }
        let lines = StatusLines()
        bridge.onStatus = { lines.all.append($0) }
        bridge.handle(GuestCallEvent.dial.rawValue, id: 3, number: fictional, emergency: false)
        XCTAssertEqual(opened, [url(fictional)])
        XCTAssertEqual(lines.all, [GuestCallStatus(number: fictional, emergency: false, phase: .confirming)])
        answer?(false)
        XCTAssertEqual(sink.states, [Pushed(id: 3, state: .ended)])
        XCTAssertEqual(lines.all.last, .some(nil))

        // the C callback's form: copied, then on the main queue
        "911".withCString { bridge.guestCall(GuestCallEvent.dial.rawValue, id: 4, number: $0, emergency: 1) }
        let done = expectation(description: "dial handled")
        DispatchQueue.main.async { done.fulfill() }
        wait(for: [done], timeout: 10)
        XCTAssertEqual(opened.last, url("911"))
        XCTAssertEqual(bridge.machine.status?.emergency, true)
        bridge.end()
        XCTAssertNil(bridge.machine.call)
    }

    // ---- the choice ----

    func testTheChoiceInSettings() throws {
        XCTAssertEqual(GuestOutgoingCalls.appDefault, .simulated)
        XCTAssertEqual(GuestOutgoingCalls.simulated.vmValue, VAN_VM_OUTGOING_SIMULATED.rawValue)
        XCTAssertEqual(GuestOutgoingCalls.iPhone.vmValue, VAN_VM_OUTGOING_HOST.rawValue)
        XCTAssertEqual(GuestOutgoingCalls.allCases, [.simulated, .iPhone], "the pickers' order")

        // never chosen: no key written
        let plain = try JSONEncoder().encode(DeviceSettings())
        XCTAssertFalse(String(decoding: plain, as: UTF8.self).contains("outgoingCalls"))
        var d = DeviceSettings()
        d.outgoingCalls = .iPhone
        let data = try JSONEncoder().encode(d)
        XCTAssertTrue(String(decoding: data, as: UTF8.self).contains("\"outgoingCalls\":\"iPhone\""))
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data).outgoingCalls, .iPhone)
        // an unknown value: never chosen, the entry's other keys kept
        let odd = Data(#"{"outgoingCalls":"satellite","keyboard":"ios","later":1}"#.utf8)
        let read = try JSONDecoder().decode(DeviceSettings.self, from: odd)
        XCTAssertNil(read.outgoingCalls)
        XCTAssertEqual(read.keyboard, .ios)
        let again = String(decoding: try JSONEncoder().encode(read), as: UTF8.self)
        XCTAssertTrue(again.contains("\"later\":1"))
    }

    func testEveryPlanTakesTheHandoffs() {
        XCTAssertGreaterThanOrEqual(VAN_VM_HOST_VERSION, 7, "the calls are version 7's")
        let bridges = GuestBridges()
        let plan = GuestPeripheralPlan()
        let simulated = bridges.makeHost(plan)
        XCTAssertEqual(simulated.outgoing_calls, VAN_VM_OUTGOING_SIMULATED.rawValue)
        XCTAssertNotNil(simulated.call_handoff, "an emergency number reaches the iPhone with the calls simulated")
        var sim = plan
        sim.cellular = true
        let iPhone = bridges.makeHost(sim, outgoingCalls: .iPhone)
        XCTAssertEqual(iPhone.outgoing_calls, VAN_VM_OUTGOING_HOST.rawValue)
        XCTAssertNotNil(iPhone.call_handoff)
    }

    func testTheNumbersOfASimulatedIncomingCall() {
        XCTAssertEqual(GuestSession.dialable(""), "", "an unknown caller")
        XCTAssertEqual(GuestSession.dialable("+1 202-555-0123"), "+12025550123")
        XCTAssertEqual(GuestSession.dialable("(202) 555.0123"), "2025550123")
        XCTAssertEqual(GuestSession.dialable(String(repeating: "9", count: 20)), String(repeating: "9", count: 20))
        XCTAssertNil(GuestSession.dialable(String(repeating: "9", count: 21)))
        XCTAssertNil(GuestSession.dialable("+"))
        XCTAssertNil(GuestSession.dialable("*#06#"))
        XCTAssertNil(GuestSession.dialable("12a"))
    }
}

@MainActor
private final class StatusLines {
    var all: [GuestCallStatus?] = []
}

private struct Pushed: Equatable {
    var id: UInt32
    var state: GuestHandoffState
}

/// The bridges' pushes of a guest, of which only the hand-offs' states are
/// recorded
private final class CallSink: GuestPeripheralSink, @unchecked Sendable {
    private let lock = NSLock()
    private var log: [Pushed] = []

    var states: [Pushed] {
        lock.lock()
        defer { lock.unlock() }
        return log
    }

    func handoffState(id: UInt32, _ state: GuestHandoffState) {
        lock.lock()
        log.append(Pushed(id: id, state: state))
        lock.unlock()
    }

    func sensor(_ sensor: GuestSensor, _ values: [Float]) {}
    func location(_ fix: GuestLocationFix) {}
    func cameraFrame(index: UInt32, nv21: UnsafeRawBufferPointer, width: UInt32, height: UInt32, timestampNs: Int64) {}
    func battery(_ state: GuestBattery) {}
    func fingerprint(_ finger: Int32) {}
    func keyboard(_ choice: GuestKeyboardChoice) {}
    func audioRead(_ pcm: UnsafeMutablePointer<Int16>, frames: Int, channels: Int) -> Int { 0 }
    func audioWrite(_ pcm: UnsafePointer<Int16>, frames: Int, channels: Int) -> Int { frames }
}
