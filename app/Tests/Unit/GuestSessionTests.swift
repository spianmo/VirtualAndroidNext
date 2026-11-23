// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's input lanes (Guest/GuestInputLanes.swift) and the session's
// lifecycle (GuestVM/GuestSession.swift, built here without VanVM: a start
// that gets as far as the boot fails, "This build has no guest"). Lanes: a
// touch never waits behind a paste in progress, unless it puts a finger
// down after text committed before it, and then no longer than its bound;
// text committed while a paste runs joins the text queued before it, never
// across a key or a tap. Session: a stop while the instance is prepared
// ends the start before the boot.
import Foundation
import XCTest

/// What the lanes ran, in order, from any thread
private final class Record: @unchecked Sendable {
    private let lock = NSLock()
    private var items: [String] = []

    func add(_ s: String) {
        lock.lock()
        items.append(s)
        lock.unlock()
    }

    var all: [String] {
        lock.lock()
        defer { lock.unlock() }
        return items
    }
}

private func finger(_ id: UInt32, down: Bool) -> GuestFinger {
    GuestFinger(id: id, down: down, x: 10, y: 20)
}

final class GuestInputLanesTests: XCTestCase {
    /// A paste the guest takes long over (its clipboard) holds up neither
    /// the moves of a gesture begun before it nor a lift; the key after it
    /// still waits for it
    func testTouchesDoNotWaitBehindAPaste() {
        let lanes = GuestInputLanes(downWait: 5)
        let record = Record()
        let paste = DispatchSemaphore(value: 0)
        let began = expectation(description: "the finger down")
        lanes.touch([finger(0, down: true)]) { record.add("down"); began.fulfill() }
        wait(for: [began], timeout: 5)
        lanes.text("你") { s in
            _ = paste.wait(timeout: .now() + 10)
            record.add(s)
        }
        lanes.ordered { record.add("key") }
        let moved = expectation(description: "the move during the paste")
        lanes.touch([finger(0, down: true)]) { record.add("move"); moved.fulfill() }
        let lifted = expectation(description: "the lift during the paste")
        lanes.touch([finger(0, down: false)]) { record.add("up"); lifted.fulfill() }
        wait(for: [moved, lifted], timeout: 2)
        XCTAssertEqual(record.all, ["down", "move", "up"], "the paste and the key still wait")
        paste.signal()
        let keyed = expectation(description: "the key after the paste")
        lanes.ordered { keyed.fulfill() }
        wait(for: [keyed], timeout: 10)
        XCTAssertEqual(record.all, ["down", "move", "up", "你", "key"])
    }

    /// Commits that come while a paste runs go out as one text
    func testTextCommittedDuringAPasteJoins() {
        let lanes = GuestInputLanes()
        let record = Record()
        let paste = DispatchSemaphore(value: 0)
        let started = DispatchSemaphore(value: 0)
        lanes.text("a") { s in
            started.signal()
            _ = paste.wait(timeout: .now() + 10)
            record.add(s)
        }
        XCTAssertEqual(started.wait(timeout: .now() + 5), .success)
        for s in ["你", "好", "世界"] { lanes.text(s) { record.add($0) } }
        paste.signal()
        let done = expectation(description: "the lane drained")
        lanes.ordered { done.fulfill() }
        wait(for: [done], timeout: 10)
        XCTAssertEqual(record.all, ["a", "你好世界"])
    }

    /// Text joins only the text right before it: not across a key, a paste
    /// or a finger put down; a tap waits for the text committed before it
    func testTextJoinsNeitherAcrossAKeyNorATap() {
        let lanes = GuestInputLanes(downWait: 5)
        let record = Record()
        let paste = DispatchSemaphore(value: 0)
        let started = DispatchSemaphore(value: 0)
        lanes.text("a") { s in
            started.signal()
            _ = paste.wait(timeout: .now() + 10)
            record.add(s)
        }
        XCTAssertEqual(started.wait(timeout: .now() + 5), .success)
        lanes.text("b") { record.add($0) }
        lanes.ordered { record.add("K") }
        lanes.text("c") { record.add($0) }
        lanes.paste { record.add("P") }
        lanes.text("d") { record.add($0) }
        let tapped = expectation(description: "the tap")
        lanes.touch([finger(1, down: true)]) { record.add("tap"); tapped.fulfill() }
        lanes.text("e") { record.add($0) }
        paste.signal()
        wait(for: [tapped], timeout: 10)
        let done = expectation(description: "the lane drained")
        lanes.ordered { done.fulfill() }
        wait(for: [done], timeout: 10)
        let all = record.all
        XCTAssertEqual(all.filter { $0 != "tap" }, ["a", "b", "K", "c", "P", "d", "e"])
        let tap = all.firstIndex(of: "tap") ?? -1, d = all.firstIndex(of: "d") ?? Int.max
        XCTAssertGreaterThan(tap, d, "the tap after the text committed before it: \(all)")
    }

    /// A tap waits for the text before it no longer than its bound
    func testATapWaitsNoLongerThanItsBound() {
        let lanes = GuestInputLanes(downWait: 0.3)
        let record = Record()
        let paste = DispatchSemaphore(value: 0)
        lanes.text("你") { s in
            _ = paste.wait(timeout: .now() + 10)
            record.add(s)
        }
        let tapped = expectation(description: "the tap")
        let t0 = Date()
        lanes.touch([finger(0, down: true)]) { record.add("tap"); tapped.fulfill() }
        wait(for: [tapped], timeout: 3)
        XCTAssertGreaterThanOrEqual(Date().timeIntervalSince(t0), 0.25, "the tap waited for the paste")
        XCTAssertEqual(record.all, ["tap"])
        paste.signal()
        let done = expectation(description: "the lane drained")
        lanes.ordered { done.fulfill() }
        wait(for: [done], timeout: 10)
    }
}

final class GuestSessionTests: XCTestCase {
    /// Stop while the instance is prepared: the start ends there, stopped,
    /// without a boot
    @MainActor
    func testStopWhilePreparingEndsTheStart() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("van-session-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let config = GuestConfiguration(
            kernel: dir.appendingPathComponent("kernel"), gfx: dir.appendingPathComponent("gfx"),
            instance: dir.appendingPathComponent("instance", isDirectory: true),
            logs: dir.appendingPathComponent("logs", isDirectory: true), image: "test")
        let session = GuestSession()
        session.start(config) {
            try await Task.sleep(nanoseconds: 300_000_000)
        }
        XCTAssertEqual(session.phase, .starting)
        XCTAssertTrue(session.isActive, "Stop is offered while the instance is prepared")
        session.stop()
        let deadline = Date().addingTimeInterval(10)
        while session.phase == .starting || session.phase == .stopping, Date() < deadline {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        XCTAssertEqual(session.phase, .stopped, "\(session.detail)")
        XCTAssertFalse(session.isActive)
        let log = try String(contentsOf: config.logs.appendingPathComponent("session.log"), encoding: .utf8)
        XCTAssertFalse(log.contains("failed"), log)
        // a start after it starts again
        session.start(config) {}
        XCTAssertEqual(session.phase, .starting)
        while session.phase == .starting, Date() < deadline.addingTimeInterval(10) {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        XCTAssertEqual(session.phase, .failed, "this build has no guest: \(session.detail)")
    }
}
