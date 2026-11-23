// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's input off the main thread (GuestSession), in two lanes. Keys,
// text, pastes and the clipboard go in their order on one, where text that
// is pasted waits for the guest (its clipboard, about a second: van/vm.h);
// text committed while that lane is busy joins the text queued before it,
// so a burst of an input method's commits is one paste. Touches go on the
// other and never wait behind them, except that a touch that puts a finger
// down waits until the text and pastes queued before it went out, up to
// `downWait` (a tap lands after the text committed before it, in the field
// that had the focus). Foundation only: the model tests check it.
import Foundation

final class GuestInputLanes: @unchecked Sendable {
    typealias Work = @Sendable () -> Void

    /// Text queued and not yet taken by its lane; later text joins it
    /// (guarded by `state`)
    private final class Pending: @unchecked Sendable {
        var text: String
        /// The number of the last text joined (counted in `queued`)
        var last: UInt64
        var taken = false
        init(_ text: String, _ number: UInt64) {
            self.text = text
            last = number
        }
    }

    private let keys = DispatchQueue(label: "guest-input")
    private let touches = DispatchQueue(label: "guest-touch")
    private let downWait: TimeInterval
    private let state = NSCondition()
    // texts and pastes queued, and of them the ones that went out (in order)
    private var queued: UInt64 = 0
    private var sent: UInt64 = 0
    private var open: Pending?
    private var fingersDown = Set<UInt32>()

    init(downWait: TimeInterval = 2) {
        self.downWait = downWait
    }

    /// A touch (the fingers that moved, went down or up); one that puts a
    /// finger down waits for the text and pastes queued before it
    func touch(_ fingers: [GuestFinger], _ work: @escaping Work) {
        state.lock()
        var begins = false
        for f in fingers {
            if f.down {
                begins = fingersDown.insert(f.id).inserted || begins
            } else {
                fingersDown.remove(f.id)
            }
        }
        let target = queued
        if begins { open = nil }  // text after the tap does not join text before it
        state.unlock()
        guard begins else {
            touches.async(execute: work)
            return
        }
        let wait = downWait
        touches.async {
            let deadline = Date(timeIntervalSinceNow: wait)
            self.state.lock()
            while self.sent < target, self.state.wait(until: deadline) {}
            self.state.unlock()
            work()
        }
    }

    /// Every finger lifted
    func release(_ work: @escaping Work) {
        state.lock()
        fingersDown.removeAll()
        state.unlock()
        touches.async(execute: work)
    }

    /// A key event or a change of the clipboard, in order with the text
    func ordered(_ work: @escaping Work) {
        state.lock()
        open = nil
        state.unlock()
        keys.async(execute: work)
    }

    /// Committed text: `send` gets it, joined by the text committed after
    /// it until its lane takes it
    func text(_ s: String, send: @escaping @Sendable (String) -> Void) {
        state.lock()
        queued += 1
        if let p = open, !p.taken {
            p.text += s
            p.last = queued
            state.unlock()
            return
        }
        let p = Pending(s, queued)
        open = p
        state.unlock()
        keys.async {
            self.state.lock()
            p.taken = true
            if self.open === p { self.open = nil }
            let text = p.text, last = p.last
            self.state.unlock()
            send(text)
            self.went(last)
        }
    }

    /// A paste, in order with the text; a tap after it waits for it
    func paste(_ work: @escaping Work) {
        state.lock()
        queued += 1
        let number = queued
        open = nil
        state.unlock()
        keys.async {
            work()
            self.went(number)
        }
    }

    private func went(_ number: UInt64) {
        state.lock()
        if number > sent { sent = number }
        state.broadcast()
        state.unlock()
    }
}
