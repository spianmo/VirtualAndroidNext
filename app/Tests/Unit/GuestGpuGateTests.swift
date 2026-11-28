// SPDX-License-Identifier: GPL-2.0-or-later
//
// The renderer's GPU gate across the app's lifecycle (GuestGpuGate.swift):
// a fake pauser's closes and opens for the scene's phases in UIKit's order
// (willResignActive, didEnterBackground, willEnterForeground,
// didBecomeActive): the close that the inactive phase begins is done
// before the background's handler returns, even when it takes a while; the
// background's wait is bounded; the active phase opens; rapid foreground
// and background changes keep their order and end open; a long inactive
// stay opens the gate again and a background after it closes it before
// returning; a guest made while the app is not active starts closed; the
// session presents frames while the scene is in the foreground, inactive
// included, and none in the background.
import IOSurface
import XCTest

/// Records the gate's closes and opens (its queue's thread); a close takes
/// `closeTime` s
final class FakeGpuPauser: GuestGpuPauser, @unchecked Sendable {
    private let lock = NSLock()
    private var log: [String] = []
    private var closing = false
    private let closeTime: Double
    private let result: GuestGpuCloseResult

    init(closeTime: Double = 0, result: GuestGpuCloseResult = .closed) {
        self.closeTime = closeTime
        self.result = result
    }

    var calls: [String] {
        lock.lock()
        defer { lock.unlock() }
        return log
    }

    /// A close began and has not returned yet
    var inClose: Bool {
        lock.lock()
        defer { lock.unlock() }
        return closing
    }

    func close(timeoutMs: UInt32) -> GuestGpuCloseResult {
        lock.lock()
        closing = true
        lock.unlock()
        if closeTime > 0 { Thread.sleep(forTimeInterval: closeTime) }
        lock.lock()
        defer { lock.unlock() }
        closing = false
        log.append("close \(timeoutMs)")
        return result
    }

    func open() {
        lock.lock()
        defer { lock.unlock() }
        log.append("open")
    }
}

private final class FrameSink: GuestFrameSink {
    var shown: [IOSurfaceRef] = []
    var cleared = 0
    func show(_ surface: IOSurfaceRef) { shown.append(surface) }
    func clear() { cleared += 1 }
}

final class GuestGpuGateTests: XCTestCase {
    /// The main queue's work queued so far (the gate's logs) ran
    @MainActor
    private func drain() {
        let e = expectation(description: "main queue")
        DispatchQueue.main.async { e.fulfill() }
        wait(for: [e], timeout: 5)
    }

    /// The inactive phase begins the close; the background's handler
    /// returns only once it is done, though it takes 0.4 s
    @MainActor
    func testTheCloseIsDoneBeforeTheBackgroundReturns() {
        let gate = GuestGpuGate()
        let fake = FakeGpuPauser(closeTime: 0.4)
        var lines: [String] = []
        gate.onLog = { lines.append($0) }
        gate.attach(fake)
        gate.phaseChanged(.inactive)  // willResignActive
        XCTAssertTrue(gate.closed)
        let t0 = Date()
        gate.phaseChanged(.background)  // didEnterBackground
        let waited = Date().timeIntervalSince(t0)
        XCTAssertEqual(fake.calls, ["open", "close \(GuestGpuGate.closeTimeoutMs)"], "closed before the handler returned")
        XCTAssertFalse(fake.inClose)
        XCTAssertGreaterThan(waited, 0.2)
        XCTAssertLessThan(waited, GuestGpuGate.backgroundWait)
        drain()
        XCTAssertTrue(lines.contains { $0.hasPrefix("gpu: the renderer's gate closed (the app is no longer active)") },
                      "\(lines)")
        // back: inactive (willEnterForeground) keeps it closed, active opens it
        gate.phaseChanged(.inactive)
        XCTAssertTrue(gate.closed)
        gate.phaseChanged(.active)
        XCTAssertFalse(gate.closed)
        XCTAssertTrue(gate.waitForQueue(2))
        XCTAssertEqual(fake.calls, ["open", "close \(GuestGpuGate.closeTimeoutMs)", "open"])
    }

    /// A background straight from active (no inactive phase seen) closes
    /// and waits too
    @MainActor
    func testABackgroundFromActiveClosesAndWaits() {
        let gate = GuestGpuGate()
        let fake = FakeGpuPauser(closeTime: 0.2)
        gate.attach(fake)
        gate.phaseChanged(.background)
        XCTAssertEqual(fake.calls, ["open", "close \(GuestGpuGate.closeTimeoutMs)"])
        XCTAssertFalse(fake.inClose)
    }

    /// A close that takes longer than the background may wait: the handler
    /// returns at the bound, says so, and the close completes later
    @MainActor
    func testTheBackgroundsWaitIsBounded() {
        let gate = GuestGpuGate()
        let fake = FakeGpuPauser(closeTime: GuestGpuGate.backgroundWait + 1.0)
        var lines: [String] = []
        gate.onLog = { lines.append($0) }
        gate.attach(fake)
        gate.phaseChanged(.inactive)
        let t0 = Date()
        gate.phaseChanged(.background)
        let waited = Date().timeIntervalSince(t0)
        XCTAssertGreaterThanOrEqual(waited, GuestGpuGate.backgroundWait - 0.05)
        XCTAssertLessThan(waited, GuestGpuGate.backgroundWait + 0.5)
        XCTAssertTrue(fake.inClose)
        XCTAssertTrue(lines.contains { $0.hasPrefix("gpu: the renderer's gate did not close within") }, "\(lines)")
        XCTAssertTrue(gate.waitForQueue(5))
        XCTAssertEqual(fake.calls, ["open", "close \(GuestGpuGate.closeTimeoutMs)"])
    }

    /// Rapid changes (a foreground directly followed by a background, 50
    /// times): every close and open in order, none twice in a row, open at
    /// the end, each background returning with its close done
    @MainActor
    func testRapidForegroundAndBackground() {
        let gate = GuestGpuGate()
        let fake = FakeGpuPauser(closeTime: 0.005)
        gate.attach(fake)
        let t0 = Date()
        for _ in 0..<50 {
            gate.phaseChanged(.inactive)
            gate.phaseChanged(.background)
            XCTAssertFalse(fake.inClose)
            XCTAssertEqual(fake.calls.last, "close \(GuestGpuGate.closeTimeoutMs)")
            gate.phaseChanged(.inactive)
            gate.phaseChanged(.active)
            // a stay only inactive, and back
            gate.phaseChanged(.inactive)
            gate.phaseChanged(.active)
        }
        XCTAssertTrue(gate.waitForQueue(5))
        XCTAssertLessThan(Date().timeIntervalSince(t0), 10)
        let calls = Array(fake.calls.dropFirst())  // the attach's open
        XCTAssertEqual(calls.count, 200)
        for (i, c) in calls.enumerated() {
            XCTAssertEqual(c, i % 2 == 0 ? "close \(GuestGpuGate.closeTimeoutMs)" : "open", "call \(i)")
        }
        XCTAssertFalse(gate.closed)
        drain()
        XCTAssertEqual(gate.history.count, 201)
    }

    /// Inactive longer than inactiveReopen (Control Center left open): the
    /// gate opens again; the background after it closes it before returning
    @MainActor
    func testALongInactiveStayOpensTheGateAgain() async throws {
        let gate = GuestGpuGate(inactiveReopen: 0.2)
        let fake = FakeGpuPauser(closeTime: 0.1)
        var lines: [String] = []
        gate.onLog = { lines.append($0) }
        gate.attach(fake)
        gate.phaseChanged(.inactive)
        try await Task.sleep(nanoseconds: 600_000_000)
        XCTAssertFalse(gate.closed)
        XCTAssertTrue(gate.waitForQueue(2))
        XCTAssertEqual(fake.calls, ["open", "close \(GuestGpuGate.closeTimeoutMs)", "open"])
        XCTAssertTrue(lines.contains { $0.contains("open (inactive for 0 s)") }, "\(lines)")
        gate.phaseChanged(.background)
        XCTAssertTrue(gate.closed)
        XCTAssertEqual(fake.calls.count, 4, "the background's close done before it returned")
        XCTAssertFalse(fake.inClose)
        // a short inactive stay does not open it
        gate.phaseChanged(.inactive)
        gate.phaseChanged(.active)
        gate.phaseChanged(.inactive)
        try await Task.sleep(nanoseconds: 100_000_000)
        gate.phaseChanged(.active)
        try await Task.sleep(nanoseconds: 300_000_000)
        XCTAssertTrue(gate.waitForQueue(2))
        XCTAssertEqual(fake.calls.suffix(3), ["open", "close \(GuestGpuGate.closeTimeoutMs)", "open"])
    }

    /// Without a guest nothing is asked; one made while the app is not
    /// active starts closed, one made while active open (the runtime's
    /// gate may still be closed from the guest before)
    @MainActor
    func testAGuestMadeWhileNotActiveStartsClosed() {
        let gate = GuestGpuGate()
        gate.phaseChanged(.inactive)
        gate.phaseChanged(.background)
        let fake = FakeGpuPauser()
        gate.attach(fake)
        XCTAssertTrue(gate.waitForQueue(2))
        XCTAssertEqual(fake.calls, ["close \(GuestGpuGate.closeTimeoutMs)"])
        gate.attach(nil)
        gate.phaseChanged(.inactive)
        gate.phaseChanged(.active)
        let other = FakeGpuPauser()
        gate.attach(other)
        XCTAssertTrue(gate.waitForQueue(2))
        XCTAssertEqual(other.calls, ["open"])
    }

    /// The session presents frames while the scene is in the foreground,
    /// inactive included (with the app's own command queue; the renderer's
    /// gate is closed then): a frame that comes while inactive is shown at
    /// once; one that comes in the background is kept and shown on the
    /// return
    @MainActor
    func testFramesArePresentedWhileInactiveButNotInTheBackground() throws {
        let session = GuestSession()
        let sink = FrameSink()
        session.display = sink
        let props: [CFString: Any] = [kIOSurfaceWidth: 4, kIOSurfaceHeight: 4, kIOSurfaceBytesPerElement: 4,
                                      kIOSurfacePixelFormat: 0x4247_5241]
        let a = try XCTUnwrap(IOSurfaceCreate(props as CFDictionary))
        let b = try XCTUnwrap(IOSurfaceCreate(props as CFDictionary))
        session.scenePhase(.inactive)
        session.box.frame(SendableSurface(surface: a, width: 4, height: 4, number: 1))
        drain()
        XCTAssertEqual(sink.shown.count, 1, "presented while inactive")
        XCTAssertTrue(sink.shown.first === a)
        session.scenePhase(.background)
        session.box.frame(SendableSurface(surface: b, width: 4, height: 4, number: 2))
        drain()
        XCTAssertEqual(sink.shown.count, 1, "nothing presented in the background")
        XCTAssertTrue(IOSurfaceIsInUse(b), "kept for the return")
        // back (willEnterForeground: inactive): shown, and once only
        session.scenePhase(.inactive)
        XCTAssertEqual(sink.shown.count, 2)
        XCTAssertTrue(sink.shown.last === b)
        session.scenePhase(.active)
        XCTAssertEqual(sink.shown.count, 2)
    }
}
