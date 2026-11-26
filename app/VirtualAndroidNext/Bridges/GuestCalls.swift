// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's calls (README.md, Host bridges: calls; runtime/README.md,
// Host bridges: calls): where Android's outgoing calls go (an instance's
// choice, GuestOutgoingCalls: simulated on the virtual SIM's network, or
// with the iPhone), and the hand-off of a call to the iPhone as a pure
// state machine the unit tests drive (GuestCallHandoff); GuestCallBridge
// (GuestCallBridge.swift) runs its actions.
//
// A hand-off: the runtime's call_handoff (van_vm_host version 7) gives the
// number Android dialled (every outgoing call with the choice "Call with
// the iPhone", an emergency number's always). The app opens tel:<number>,
// for which iOS shows its own confirmation; nothing places a call without
// it, and nothing reports a real call connected that iOS did not report.
// Android's call follows: dialling until iOS's call connects (CallKit's
// call observer: the first outgoing call iOS lists after the prompt is
// the hand-off's), active while it lasts, ended when it ends; a prompt
// the user cancelled (iOS refused the URL, or the app is active again
// with no call of iOS's), ended. Without the observer (it cannot run) the
// return to the app decides alone: no call seen, ended. Android's end of
// the call cannot end iOS's (no API ends a phone call): the in-call state
// line says so. One hand-off at a time: another dial meanwhile ends at
// once (busy), but an emergency number's: it is handed off, the other
// followed no more (Android's side of it ended); a dial in the background
// ends at once, but an emergency number's: tel: is opened and iOS's answer
// decides; a number iOS does not call from an app (* # or letters:
// supplementary service codes) ends at once.
import Foundation

/// Where an instance's guest's outgoing calls go (van/vm.h, enum
/// van_vm_outgoing_calls; DeviceSettings.outgoingCalls, nil: never chosen,
/// `simulated`). An emergency number's call goes to the iPhone whatever
/// this says. A choice takes effect at once, during a run too.
enum GuestOutgoingCalls: String, Codable, CaseIterable, Identifiable, Sendable {
    /// Simulated on the virtual SIM's network: it dials, rings, is answered
    case simulated
    /// Handed to the iPhone (tel:, iOS's confirmation first)
    case iPhone

    /// The choice of an instance that has none
    static let appDefault = GuestOutgoingCalls.simulated

    var id: String { rawValue }

    /// The choice as the pickers show it
    var title: LocalizedStringResource {
        switch self {
        case .simulated: "Simulated"
        case .iPhone: "Call with the iPhone"
        }
    }

    /// The choice in the session log (English, as the log is)
    var logName: String {
        switch self {
        case .simulated: "simulated"
        case .iPhone: "with the iPhone"
        }
    }

    /// van/vm.h's value: VAN_VM_OUTGOING_SIMULATED (0) or _HOST (1)
    var vmValue: UInt32 { self == .iPhone ? 1 : 0 }
}

/// The runtime's call event (enum van_vm_call_event)
enum GuestCallEvent: Int32, Sendable {
    /// The guest dialled a number handed to the host
    case dial = 0
    /// The guest ended its side of a hand-off
    case guestEnded = 1
}

/// The host's call of a hand-off, for the runtime (enum van_vm_handoff_state)
enum GuestHandoffState: Int32, Sendable {
    case dialing = 0
    case active = 1
    case ended = 2
}

/// A call iOS lists (CallKit's CXCall, as the hand-off needs it)
struct GuestSystemCall: Equatable, Sendable {
    var id: UUID
    var outgoing: Bool
    var connected: Bool
    var ended: Bool
}

/// The hand-off as the in-call state line shows it
struct GuestCallStatus: Equatable, Sendable {
    enum Phase: Equatable, Sendable {
        /// iOS's confirmation is up
        case confirming
        /// iOS's call is placed, not yet connected
        case calling
        /// iOS's call is connected
        case connected
        /// Android ended its side; iOS's call goes on
        case androidEnded
    }

    var number: String
    var emergency: Bool
    var phase: Phase
}

struct GuestCallHandoff: Sendable {
    enum Action: Equatable, Sendable {
        /// Open tel:<number> (iOS asks first); openCompleted() with the result
        case open(URL, id: UInt32)
        /// The host's call's state to the runtime (van_vm_modem_handoff_state)
        case state(UInt32, GuestHandoffState)
        /// checkFired(token) after `seconds` (the return's grace)
        case check(token: Int, seconds: Double)
        /// A line for the session log (no number)
        case log(String)
    }

    /// Seconds the app is active before the return ends a hand-off with no
    /// call of iOS's (the call's own screen comes after the prompt; the
    /// observer reports the call within them)
    static let returnGrace = 2.0

    /// Where a hand-off is
    enum Phase: Equatable, Sendable {
        /// tel: opened, iOS's confirmation up (or the URL not yet taken)
        case prompting
        /// iOS took the URL: its call is placed or the prompt is still up
        case placed
        /// iOS's call connected
        case connected
    }

    struct Call: Equatable, Sendable {
        var id: UInt32
        var number: String
        var emergency: Bool
        var phase: Phase
        /// iOS's call of this hand-off (the observer's)
        var systemCall: UUID?
        /// Android ended its side (iOS's call goes on)
        var guestEnded = false
    }

    /// CallKit's observer reports iOS's calls (false: the return decides alone)
    private(set) var observing: Bool
    /// The hand-off in progress
    private(set) var call: Call?
    /// The calls iOS listed before the hand-off's prompt (not the hand-off's)
    private var before: Set<UUID> = []
    /// iOS's calls as last reported
    private var system: [GuestSystemCall] = []
    private var phase = GuestAppPhase.active
    private var token = 0
    /// The check that is pending
    private var pending: Int?

    init(observing: Bool) {
        self.observing = observing
    }

    /// The in-call state line; nil without a hand-off
    var status: GuestCallStatus? {
        guard let call else { return nil }
        let p: GuestCallStatus.Phase
        if call.guestEnded {
            p = .androidEnded
        } else {
            switch call.phase {
            case .prompting: p = .confirming
            case .placed: p = call.systemCall == nil ? .confirming : .calling
            case .connected: p = .connected
            }
        }
        return GuestCallStatus(number: call.number, emergency: call.emergency, phase: p)
    }

    /// tel:<number> for a number iOS calls from an app: digits, '+' first;
    /// nil for the rest (* # and letters: iOS does not dial them for an app)
    static func telURL(_ number: String) -> URL? {
        guard !number.isEmpty, number.count <= 40 else { return nil }
        for (i, c) in number.enumerated() {
            if c == "+", i == 0, number.count > 1 { continue }
            guard c.isASCII, c.isNumber else { return nil }
        }
        return URL(string: "tel:" + number)
    }

    /// The guest dialled `number` (hand-off `id`). An emergency number
    /// always opens tel:: the hand-off in progress, if any, is followed no
    /// more (Android's side of it ended), and in the background iOS's
    /// answer decides (openCompleted(false) ends it)
    mutating func guestDialed(id: UInt32, number: String, emergency: Bool) -> [Action] {
        let kind = emergency ? "an emergency number" : "a number"
        if call != nil, !emergency {
            return [.log("call hand-off \(id): \(kind) while another hand-off is in progress: ended (busy)"),
                    .state(id, .ended)]
        }
        guard let url = Self.telURL(number) else {
            return [.log("call hand-off \(id): \(kind) iOS does not call from an app (* # or letters): ended"),
                    .state(id, .ended)]
        }
        var actions: [Action] = []
        if let old = call {
            // the emergency call comes first: the other is followed no more
            call = nil
            actions.append(.log("call hand-off \(old.id): followed no more (hand-off \(id) is an emergency number)"))
            if !old.guestEnded { actions.append(.state(old.id, .ended)) }
        }
        if phase == .background {
            guard emergency else {
                return [.log("call hand-off \(id): the app is in the background, iOS shows no prompt: ended"),
                        .state(id, .ended)]
            }
            actions.append(.log("call hand-off \(id): an emergency number with the app in the background: tel: "
                + "opened all the same (iOS may refuse it)"))
        }
        call = Call(id: id, number: number, emergency: emergency, phase: .prompting)
        before = Set(system.filter { !$0.ended }.map(\.id))
        pending = nil
        return actions + [.log("call hand-off \(id): \(kind) to the iPhone, iOS asks first"), .open(url, id: id)]
    }

    /// iOS's answer to the URL: false (refused, or the prompt cancelled where
    /// iOS says so) ends the hand-off
    mutating func openCompleted(id: UInt32, success: Bool) -> [Action] {
        guard var c = call, c.id == id, c.phase == .prompting else { return [] }
        guard success else {
            call = nil
            pending = nil
            let line = Action.log("call hand-off \(id): iOS did not call (the prompt cancelled or the URL refused)")
            return c.guestEnded ? [line] : [line, .state(id, .ended)]
        }
        c.phase = .placed
        call = c
        var actions: [Action] = [.log("call hand-off \(id): iOS took the URL")]
        if !c.guestEnded { actions.append(.state(id, .dialing)) }
        // the app may be active already (an answer after the return)
        actions += returned()
        return actions
    }

    /// iOS's calls (the observer's list, all of them, after each change)
    mutating func systemCalls(_ calls: [GuestSystemCall]) -> [Action] {
        system = calls
        guard var c = call else { return [] }
        if c.systemCall == nil, c.phase != .connected,
           let found = calls.first(where: { $0.outgoing && !$0.ended && !before.contains($0.id) }) {
            c.systemCall = found.id
            if c.phase == .prompting { c.phase = .placed }
            call = c
        }
        guard let sid = c.systemCall else { return [] }
        let now = calls.first { $0.id == sid }
        if now == nil || now?.ended == true {
            call = nil
            pending = nil
            if c.guestEnded { return [.log("call hand-off \(c.id): iOS's call ended")] }
            return [.log("call hand-off \(c.id): iOS's call ended"), .state(c.id, .ended)]
        }
        if now?.connected == true, c.phase != .connected {
            c.phase = .connected
            call = c
            pending = nil
            if c.guestEnded { return [.log("call hand-off \(c.id): iOS's call connected")] }
            return [.log("call hand-off \(c.id): iOS's call connected"), .state(c.id, .active)]
        }
        pending = nil
        return []
    }

    /// The application's phase
    mutating func appPhase(_ p: GuestAppPhase) -> [Action] {
        let was = phase
        phase = p
        guard p == .active else {
            pending = nil
            return []
        }
        return was == .active ? [] : returned()
    }

    /// A check's time is up: with the app still active and no call of
    /// iOS's for the hand-off, it ended (the prompt cancelled, or the call
    /// over before the return)
    mutating func checkFired(token t: Int) -> [Action] {
        guard pending == t, phase == .active, let c = call else { return [] }
        pending = nil
        if let sid = c.systemCall, observing, system.contains(where: { $0.id == sid && !$0.ended }) { return [] }
        call = nil
        let why = observing ? "the app is active again and iOS has no call of it"
            : "the app is active again (no call observer)"
        if c.guestEnded { return [.log("call hand-off \(c.id): \(why)")] }
        return [.log("call hand-off \(c.id): \(why): ended"), .state(c.id, .ended)]
    }

    /// The guest ended its side of hand-off `id` (its run's end too): iOS's
    /// call, if any, goes on
    mutating func guestEnded(id: UInt32) -> [Action] {
        guard var c = call, c.id == id else { return [] }
        // iOS's call goes on, or none yet: its prompt may still be up
        let live = c.systemCall.map { sid in system.contains { $0.id == sid && !$0.ended } } ?? true
        if live {
            // the line stays while iOS's call (or its prompt) is up; the
            // return with no call of iOS's drops it
            c.guestEnded = true
            call = c
            return [.log("call hand-off \(id): Android ended its side; iOS's call goes on (no API ends it)")]
        }
        call = nil
        pending = nil
        return [.log("call hand-off \(id): Android ended its side")]
    }

    /// The runs ended: nothing is followed any more
    mutating func end() -> [Action] {
        call = nil
        pending = nil
        before = []
        return []
    }

    /// The app is active again: a check after the grace, while a hand-off
    /// waits for iOS's call
    private mutating func returned() -> [Action] {
        guard phase == .active, let c = call, c.phase != .prompting else { return [] }
        if let sid = c.systemCall, observing, system.contains(where: { $0.id == sid && !$0.ended }) { return [] }
        token += 1
        pending = token
        return [.check(token: token, seconds: Self.returnGrace)]
    }
}
