// SPDX-License-Identifier: GPL-2.0-or-later
//
// The calls handed to the iPhone (README.md, Host bridges: calls): the
// runtime's call_handoff (van_vm_host version 7) to the state machine
// (GuestCallHandoff, GuestCalls.swift), its actions run here: tel: opened
// with UIApplication.open (iOS's own confirmation first), the hand-off's
// states pushed to the run in progress (`output`: GuestSession's sink,
// van_vm_modem_handoff_state()), the in-call state line to the session.
// iOS's calls come from CallKit's CXCallObserver (made at the first
// hand-off; it needs no entitlement), the application's activity from
// UIApplication's notifications. The macOS viewer has no phone: its
// hand-offs end at once (an emergency call is never simulated). The
// runtime's callback comes on the device models' event loop and hops to
// the main queue; the rest is the main actor's.
import Foundation
#if os(iOS)
import CallKit
import UIKit
#endif

final class GuestCallBridge: @unchecked Sendable {
    private let output: GuestSinkBox
    /// A line for the session log (main queue)
    var onLog: (@MainActor @Sendable (String) -> Void)?
    /// The in-call state line changed (main queue)
    var onStatus: (@MainActor @Sendable (GuestCallStatus?) -> Void)?
    /// Opens tel: (main queue): iOS's UIApplication.open, which asks the
    /// user first; the tests' stand-in. The completion says whether iOS
    /// took the URL.
    var open: @MainActor (URL, @escaping @MainActor @Sendable (Bool) -> Void) -> Void

    // main queue
    private(set) var machine: GuestCallHandoff
    // the in-call state line last reported (onStatus)
    private var reported: GuestCallStatus?
#if os(iOS)
    private var observer: CXCallObserver?
    private var delegate: ObserverDelegate?
    private var notifications: [NSObjectProtocol] = []
#endif

    init(output: GuestSinkBox) {
        self.output = output
#if os(iOS)
        machine = GuestCallHandoff(observing: true)
        open = { url, done in
            UIApplication.shared.open(url, options: [:]) { ok in done(ok) }
        }
#else
        machine = GuestCallHandoff(observing: false)
        open = { _, done in done(false) }
#endif
    }

    /// The runtime's call (any thread, at once): copied, to the main queue
    func guestCall(_ event: Int32, id: UInt32, number: UnsafePointer<CChar>?, emergency: Int32) {
        let n = number.map { String(cString: $0) } ?? ""
        DispatchQueue.main.async {
            MainActor.assumeIsolated { self.handle(event, id: id, number: n, emergency: emergency != 0) }
        }
    }

    @MainActor
    func handle(_ event: Int32, id: UInt32, number: String, emergency: Bool) {
        switch GuestCallEvent(rawValue: event) {
        case .dial?:
            startObserving()
            run(machine.guestDialed(id: id, number: number, emergency: emergency))
        case .guestEnded?:
            run(machine.guestEnded(id: id))
        case nil:
            onLog?("calls: an unknown event \(event) of hand-off \(id)")
        }
    }

    /// The application's phase (UIApplication's notifications; the tests')
    @MainActor
    func appPhase(_ phase: GuestAppPhase) {
#if os(iOS)
        // iOS's calls as they are now first (callbacks held while the app
        // was suspended come later)
        if phase == .active, let observer { run(machine.systemCalls(Self.calls(observer))) }
#endif
        run(machine.appPhase(phase))
    }

    /// iOS's calls changed (the observer's list; the tests')
    @MainActor
    func systemCalls(_ calls: [GuestSystemCall]) {
        run(machine.systemCalls(calls))
    }

    /// The runs ended: no hand-off is followed any more
    @MainActor
    func end() {
        run(machine.end())
    }

    @MainActor
    private func run(_ actions: [GuestCallHandoff.Action]) {
        for action in actions {
            switch action {
            case let .open(url, id):
                open(url) { ok in self.run(self.machine.openCompleted(id: id, success: ok)) }
            case let .state(id, state):
                output.sink?.handoffState(id: id, state)
            case let .check(token, seconds):
                DispatchQueue.main.asyncAfter(deadline: .now() + seconds) {
                    MainActor.assumeIsolated { self.run(self.machine.checkFired(token: token)) }
                }
            case let .log(line):
                onLog?("calls: " + line)
            }
        }
        let now = machine.status
        if now != reported {
            reported = now
            onStatus?(now)
        }
    }

    @MainActor
    private func startObserving() {
#if os(iOS)
        if notifications.isEmpty {
            let center = NotificationCenter.default
            for (name, phase) in [(UIApplication.didBecomeActiveNotification, GuestAppPhase.active),
                                  (UIApplication.willResignActiveNotification, .inactive),
                                  (UIApplication.didEnterBackgroundNotification, .background)] {
                notifications.append(center.addObserver(forName: name, object: nil, queue: .main) { _ in
                    MainActor.assumeIsolated { self.appPhase(phase) }
                })
            }
            switch UIApplication.shared.applicationState {
            case .active: run(machine.appPhase(.active))
            case .inactive: run(machine.appPhase(.inactive))
            default: run(machine.appPhase(.background))
            }
        }
        guard observer == nil else { return }
        let o = CXCallObserver()
        let d = ObserverDelegate { [weak self] calls in self?.systemCalls(calls) }
        o.setDelegate(d, queue: .main)
        observer = o
        delegate = d
        onLog?("calls: following iOS's calls (CallKit's call observer)")
        run(machine.systemCalls(Self.calls(o)))
#endif
    }

#if os(iOS)
    private static func calls(_ observer: CXCallObserver) -> [GuestSystemCall] {
        observer.calls.map {
            GuestSystemCall(id: $0.uuid, outgoing: $0.isOutgoing, connected: $0.hasConnected, ended: $0.hasEnded)
        }
    }

    /// CXCallObserver's delegate: the whole list after each change
    private final class ObserverDelegate: NSObject, CXCallObserverDelegate, @unchecked Sendable {
        let changed: @MainActor ([GuestSystemCall]) -> Void

        init(changed: @escaping @MainActor ([GuestSystemCall]) -> Void) {
            self.changed = changed
        }

        func callObserver(_ callObserver: CXCallObserver, callChanged call: CXCall) {
            let calls = GuestCallBridge.calls(callObserver)
            MainActor.assumeIsolated { changed(calls) }
        }
    }
#endif
}
