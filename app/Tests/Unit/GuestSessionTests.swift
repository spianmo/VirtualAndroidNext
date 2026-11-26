// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's input lanes (Guest/GuestInputLanes.swift) and the session's
// lifecycle and frames (GuestVM/GuestSession.swift, built here without
// VanVM: a start that gets as far as the boot fails, "This build has no
// guest"). Lanes: a touch never waits behind a paste in progress, unless
// it puts a finger down after text committed before it, and then no longer
// than its bound; text committed while a paste runs joins the text queued
// before it, never across a key or a tap. Session: a stop while the
// instance is prepared ends the start before the boot; a restart stops
// the guest and runs its start once stopped (no screen involved), at once
// when it is stopped or failed, a failure drops it and a Stop meanwhile
// cancels it; a frame's surface
// is in use from the frame callback until it was shown, and the last
// frame's until a newer one came; a display attached later (the guest
// screen opened again) is shown the last frame at once; in the background
// frames wait, the last one shown on return; the session log's footprint
// line carries the peak footprint, and the thermal state is named; the
// keyboard: the start's, each change passed on to the guest once
// (van_vm_set_keyboard() through the bridges' sink), the session log
// naming each; at a guest reboot the bridges are cleared on the
// runtime's thread inside the state callback, so the next run's first
// enables stay on whenever the main queue gets to the report.
import Foundation
import IOSurface
import VanVMTypes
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

/// The bridges' pushes of a guest, of which only the keyboard is recorded
private final class KeyboardSink: GuestPeripheralSink, @unchecked Sendable {
    private let lock = NSLock()
    private var log: [GuestKeyboardChoice] = []

    var keyboards: [GuestKeyboardChoice] {
        lock.lock()
        defer { lock.unlock() }
        return log
    }

    func keyboard(_ choice: GuestKeyboardChoice) {
        lock.lock()
        log.append(choice)
        lock.unlock()
    }

    func sensor(_ sensor: GuestSensor, _ values: [Float]) {}
    func location(_ fix: GuestLocationFix) {}
    func cameraFrame(index: UInt32, nv21: UnsafeRawBufferPointer, width: UInt32, height: UInt32, timestampNs: Int64) {}
    func battery(_ state: GuestBattery) {}
    func fingerprint(_ finger: Int32) {}
    func audioRead(_ pcm: UnsafeMutablePointer<Int16>, frames: Int, channels: Int) -> Int { 0 }
    func audioWrite(_ pcm: UnsafePointer<Int16>, frames: Int, channels: Int) -> Int { frames }
}

/// A display that records whether each surface it was shown was in use then
@MainActor
private final class RecordingSink: GuestFrameSink {
    var shown: [(surface: IOSurfaceRef, inUse: Bool)] = []
    var cleared = 0
    func show(_ surface: IOSurfaceRef) { shown.append((surface, IOSurfaceIsInUse(surface))) }
    func clear() { cleared += 1 }
}

private func makeSurface() throws -> IOSurfaceRef {
    let props: [CFString: Any] = [
        kIOSurfaceWidth: 4, kIOSurfaceHeight: 4, kIOSurfaceBytesPerElement: 4,
        kIOSurfacePixelFormat: 0x4247_5241,  // 'BGRA'
    ]
    return try XCTUnwrap(IOSurfaceCreate(props as CFDictionary))
}

final class GuestSessionTests: XCTestCase {
    /// The session log's resources: the footprint with the highest it has
    /// been (at least the footprint), and the thermal state by its name
    func testTheSessionLogsThePeakFootprintAndTheThermalState() throws {
        let memory = GuestSession.memory()
        let m = try XCTUnwrap(memory.firstMatch(of: /^footprint (\d+) MiB, peak (\d+) MiB/), memory)
        XCTAssertGreaterThanOrEqual(try XCTUnwrap(Int(m.2)), try XCTUnwrap(Int(m.1)), memory)
        XCTAssertNotNil(GuestSession.thermal().wholeMatch(of: /thermal (nominal|fair|serious|critical)/),
                        GuestSession.thermal())
        XCTAssertEqual(GuestSession.thermalName(.nominal), "nominal")
        XCTAssertEqual(GuestSession.thermalName(.fair), "fair")
        XCTAssertEqual(GuestSession.thermalName(.serious), "serious")
        XCTAssertEqual(GuestSession.thermalName(.critical), "critical")
    }

    /// A guest reboot between two runs (van/vm.h: VAN_VM_REBOOTING on the
    /// boot thread, then the next run at once): what the run that ended
    /// turned on is off when the state callback returns, and the next
    /// run's enables, which may come before the main queue gets to the
    /// report, stay on after it
    @MainActor
    func testARebootClearsTheBridgesBeforeTheNextRun() throws {
        let session = GuestSession()
        let bridges = session.bridges, box = session.box
        var plan = GuestPeripheralPlan()
        plan.location = true
        plan.speaker = true
        bridges.begin(plan)
        let host = bridges.makeHost(plan)
        let locationEnable = try XCTUnwrap(host.location_enable)
        let audioStream = try XCTUnwrap(host.audio_stream)
        XCTAssertEqual(host.opaque, Unmanaged.passUnretained(bridges).toOpaque())
        let report = Record()
        let runs = expectation(description: "the runtime's threads")
        DispatchQueue.global().async {
            let opaque = Unmanaged.passUnretained(bridges).toOpaque()
            // run 1's enables, its end reported, run 2's first enables
            locationEnable(opaque, 1)
            audioStream(opaque, 0, 1, 48000, 2)
            box.state(Int32(VAN_VM_REBOOTING.rawValue), 1)
            report.add("location \(bridges.location.isEnabled), speaker \(bridges.audio.streams.speaker != nil)")
            locationEnable(opaque, 1)
            audioStream(opaque, 0, 1, 44100, 1)
            runs.fulfill()
        }
        wait(for: [runs], timeout: 10)
        XCTAssertEqual(report.all, ["location false, speaker false"], "run 1's state cleared when the report returned")
        // the main queue's part of the report (the session's), after run 2's enables
        let main = expectation(description: "the main queue")
        DispatchQueue.main.async { main.fulfill() }
        wait(for: [main], timeout: 10)
        XCTAssertTrue(bridges.location.isEnabled, "run 2's location stays on")
        XCTAssertEqual(bridges.audio.streams.speaker, AudioBridge.Stream(rate: 44100, channels: 1),
                       "run 2's speaker stays on")
        bridges.stopAll()
    }

    /// A frame's surface is in use from the renderer's callback until the
    /// display was shown it, and as the last frame until a newer one was;
    /// one replaced before the main thread took it is let go at once
    @MainActor
    func testAFramesSurfaceIsInUseUntilShown() throws {
        let session = GuestSession()
        let sink = RecordingSink()
        session.display = sink
        let a = try makeSurface(), b = try makeSurface()
        let box = session.box
        // from the renderer's thread, while the main thread is blocked (it
        // takes no frame meanwhile)
        let frames = [SendableSurface(surface: a, width: 4, height: 4, number: 1),
                      SendableSurface(surface: b, width: 4, height: 4, number: 2)]
        let seen = Record()
        let posted = DispatchSemaphore(value: 0)
        DispatchQueue.global().async {
            box.frame(frames[0])
            seen.add("a pending: \(IOSurfaceIsInUse(frames[0].surface))")
            box.frame(frames[1])
            seen.add("a replaced: \(IOSurfaceIsInUse(frames[0].surface))")
            seen.add("b pending: \(IOSurfaceIsInUse(frames[1].surface))")
            posted.signal()
        }
        XCTAssertEqual(posted.wait(timeout: .now() + 5), .success)
        XCTAssertEqual(seen.all, ["a pending: true", "a replaced: false", "b pending: true"],
                       "a frame not yet shown is in use, one replaced before it was shown is not")
        // the main thread shows the latest
        let shown = expectation(description: "the main thread ran")
        DispatchQueue.main.async { shown.fulfill() }
        wait(for: [shown], timeout: 5)
        XCTAssertEqual(sink.shown.count, 1)
        XCTAssertTrue(sink.shown.first?.surface === b)
        XCTAssertEqual(sink.shown.first?.inUse, true, "in use while it is shown")
        XCTAssertEqual(session.frames, 2)
        XCTAssertFalse(IOSurfaceIsInUse(a))
        XCTAssertTrue(IOSurfaceIsInUse(b), "the last frame stays in use")
        // a newer frame: shown, and the one before it let go
        let c = try makeSurface()
        box.frame(SendableSurface(surface: c, width: 4, height: 4, number: 3))
        let next = expectation(description: "the main thread ran again")
        DispatchQueue.main.async { next.fulfill() }
        wait(for: [next], timeout: 5)
        XCTAssertEqual(sink.shown.count, 2)
        XCTAssertTrue(sink.shown.last?.surface === c)
        XCTAssertFalse(IOSurfaceIsInUse(b), "let go once a newer frame came")
        XCTAssertTrue(IOSurfaceIsInUse(c))
    }

    /// The guest screen closed and opened again while the guest posts
    /// nothing: the new display is shown the last frame at once (also one
    /// that came while there was no display), in use; attached in the
    /// background, on the return
    @MainActor
    func testADisplayAttachedLaterShowsTheLastFrame() throws {
        let session = GuestSession()
        let first = RecordingSink()
        session.display = first
        let a = try makeSurface(), b = try makeSurface()
        let drained = { (label: String) in
            let e = self.expectation(description: label)
            DispatchQueue.main.async { e.fulfill() }
            self.wait(for: [e], timeout: 5)
        }
        session.box.frame(SendableSurface(surface: a, width: 4, height: 4, number: 1))
        drained("the first frame")
        XCTAssertEqual(first.shown.count, 1)
        // the screen closed; a frame comes meanwhile
        session.display = nil
        session.box.frame(SendableSurface(surface: b, width: 4, height: 4, number: 2))
        drained("the frame without a display")
        XCTAssertFalse(IOSurfaceIsInUse(a))
        XCTAssertTrue(IOSurfaceIsInUse(b), "kept for the next display")
        // opened again: the last frame at once
        let second = RecordingSink()
        session.display = second
        XCTAssertEqual(second.shown.count, 1, "the new display shown the last frame")
        XCTAssertTrue(second.shown.first?.surface === b)
        XCTAssertEqual(second.shown.first?.inUse, true)
        session.display = second
        XCTAssertEqual(second.shown.count, 1, "the same display is not shown it again")
        session.redisplay()
        XCTAssertEqual(second.shown.count, 2, "on screen: shown it again")
        XCTAssertEqual(first.shown.count, 1)
        // attached in the background: shown it on the return
        session.setForeground(false)
        let third = RecordingSink()
        session.display = third
        XCTAssertTrue(third.shown.isEmpty, "nothing shown in the background")
        session.setForeground(true)
        XCTAssertEqual(third.shown.count, 1)
        XCTAssertTrue(third.shown.first?.surface === b)
        XCTAssertTrue(IOSurfaceIsInUse(b))
    }

    /// In the background no frame reaches the display: the last one that
    /// came is held (in use) and shown on return
    @MainActor
    func testFramesWaitForTheForeground() throws {
        let session = GuestSession()
        let sink = RecordingSink()
        session.display = sink
        let a = try makeSurface(), b = try makeSurface()
        session.setForeground(false)
        let drained = { (label: String) in
            let e = self.expectation(description: label)
            DispatchQueue.main.async { e.fulfill() }
            self.wait(for: [e], timeout: 5)
        }
        session.box.frame(SendableSurface(surface: a, width: 4, height: 4, number: 1))
        drained("the first frame")
        XCTAssertTrue(sink.shown.isEmpty, "nothing shown in the background")
        XCTAssertTrue(IOSurfaceIsInUse(a), "the held frame is in use")
        session.box.frame(SendableSurface(surface: b, width: 4, height: 4, number: 2))
        drained("the second frame")
        XCTAssertTrue(sink.shown.isEmpty)
        XCTAssertFalse(IOSurfaceIsInUse(a), "an older held frame is let go")
        XCTAssertTrue(IOSurfaceIsInUse(b))
        XCTAssertEqual(session.frames, 2)
        session.setForeground(true)
        XCTAssertEqual(sink.shown.count, 1)
        XCTAssertTrue(sink.shown.first?.surface === b, "the last frame shown on return")
        XCTAssertTrue(IOSurfaceIsInUse(b), "kept as the last frame")
        XCTAssertEqual(sink.cleared, 0)
    }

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
        XCTAssertEqual(session.status, .preparing)
        XCTAssertTrue(session.isActive, "Stop is offered while the instance is prepared")
        session.stop()
        XCTAssertEqual(session.status, .stopping)
        let deadline = Date().addingTimeInterval(10)
        while session.phase == .starting || session.phase == .stopping, Date() < deadline {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        XCTAssertEqual(session.phase, .stopped, "\(session.status.logText)")
        XCTAssertEqual(session.status, .stopped)
        XCTAssertFalse(session.isActive)
        let log = try String(contentsOf: config.logs.appendingPathComponent("session.log"), encoding: .utf8)
        XCTAssertFalse(log.contains("failed"), log)
        // a start after it starts again
        session.start(config) {}
        XCTAssertEqual(session.phase, .starting)
        while session.phase == .starting, Date() < deadline.addingTimeInterval(10) {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        XCTAssertEqual(session.phase, .failed, "this build has no guest: \(session.status.logText)")
        XCTAssertEqual(session.status, .failed(GuestFailure(.noGuest)))
    }

    /// A prepare's failure: its message (the user's language) under the
    /// app's title, its English words in the session log; the app's own
    /// failure from a prepare as it is
    @MainActor
    func testAPreparesFailureIsShownAndLoggedInEnglish() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("van-session-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let config = configuration(dir, "first")
        let session = GuestSession()
        session.start(config) {
            throw GuestPrepareError(shown: "镜像库报告了错误。\nprofile api37 is invalid", english: "profile api37 is invalid")
        }
        try await waitWhile { session.isActive }
        let failure = try XCTUnwrap(session.status.failure)
        XCTAssertEqual(failure.kind, .prepare)
        XCTAssertEqual(failure.reason, "profile api37 is invalid")
        XCTAssertEqual(failure.detail, "镜像库报告了错误。\nprofile api37 is invalid", "the prepare's message as shown")
        let log = try String(contentsOf: config.logs.appendingPathComponent("session.log"), encoding: .utf8)
        XCTAssertTrue(log.contains("failed: prepare: profile api37 is invalid"), log)
        XCTAssertNil(log.range(of: "\\p{Han}", options: .regularExpression), "the session log stays English: \(log)")

        session.start(config) { throw GuestFailure(.closing) }
        try await waitWhile { session.isActive }
        XCTAssertEqual(session.status, .failed(GuestFailure(.closing)))
        // any other error: its description, as its own words too
        session.start(config) { throw CocoaError(.fileReadNoPermission) }
        try await waitWhile { session.isActive }
        XCTAssertEqual(session.status.failure?.kind, .prepare)
        XCTAssertEqual(session.status.failure?.detail, CocoaError(.fileReadNoPermission).localizedDescription)
    }

    /// The keyboard: the start's (none chosen by default), then each change
    /// to the guest once (the bridges' sink, van_vm_set_keyboard()), the
    /// same one again not; none reaches a guest before one exists (its
    /// start takes the choice); the session log names each
    @MainActor
    func testKeyboardGoesToTheGuest() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("van-session-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        var config = GuestConfiguration(
            kernel: dir.appendingPathComponent("kernel"), gfx: dir.appendingPathComponent("gfx"),
            instance: dir.appendingPathComponent("instance", isDirectory: true),
            logs: dir.appendingPathComponent("logs", isDirectory: true), image: "test")
        let session = GuestSession()
        XCTAssertNil(session.keyboard, "none chosen by default")
        XCTAssertNil(config.keyboard)
        // no guest yet: kept for the start, nothing called
        session.setKeyboard(.android)
        XCTAssertEqual(session.keyboard, .android)
        // a start takes its configuration's
        config.keyboard = .android
        session.start(config) { try await Task.sleep(nanoseconds: 1_000_000_000) }
        XCTAssertEqual(session.keyboard, .android)
        // (the start's fresh session log is there once its prepare runs)
        try await Task.sleep(nanoseconds: 300_000_000)
        // the guest's sink (a guest made): each change once
        let sink = KeyboardSink()
        session.bridges.sink = sink
        session.setKeyboard(.ios)
        session.setKeyboard(.ios)
        session.setKeyboard(.android)
        XCTAssertEqual(sink.keyboards, [.ios, .android])
        XCTAssertEqual(session.keyboard, .android)
        let deadline = Date().addingTimeInterval(10)
        while session.phase == .starting, Date() < deadline {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        let log = try String(contentsOf: config.logs.appendingPathComponent("session.log"), encoding: .utf8)
        XCTAssertTrue(log.contains("keyboard: the iOS keyboard") && log.contains("keyboard: the Android keyboard"), log)
        session.bridges.sink = nil
        // a start without a choice: none
        config.keyboard = nil
        session.start(config) {}
        XCTAssertNil(session.keyboard)
        while session.phase == .starting, Date() < deadline.addingTimeInterval(10) {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
    }

    /// A configuration of its own below dir (its own session log)
    private func configuration(_ dir: URL, _ image: String) -> GuestConfiguration {
        GuestConfiguration(
            kernel: dir.appendingPathComponent("kernel"), gfx: dir.appendingPathComponent("gfx"),
            instance: dir.appendingPathComponent("instance", isDirectory: true),
            logs: dir.appendingPathComponent("logs-\(image)", isDirectory: true), image: image)
    }

    @MainActor
    private func waitWhile(_ busy: () -> Bool) async throws {
        let deadline = Date().addingTimeInterval(10)
        while busy(), Date() < deadline {
            try await Task.sleep(nanoseconds: 50_000_000)
        }
    }

    /// Restart (the guest screen's, a new display's "Restart to apply"):
    /// the session stops the guest and, once it is stopped, runs the
    /// restart's start, whose prepare follows the stopped one; the screen
    /// that asked for it plays no part (it may have closed). A stopped or
    /// failed session's restart starts at once.
    @MainActor
    func testRestartStopsThenStartsAgain() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("van-session-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let first = configuration(dir, "first"), second = configuration(dir, "second")
        let record = Record()
        let session = GuestSession()
        session.start(first) {
            record.add("prepare first")
            try await Task.sleep(nanoseconds: 300_000_000)
        }
        var restarts = 0
        session.restart {
            restarts += 1
            session.start(second) { record.add("prepare second") }
        }
        XCTAssertEqual(session.phase, .stopping)
        XCTAssertEqual(restarts, 0, "the restart's start waits for the stop")
        try await waitWhile { session.configuration?.image != "second" || session.isActive }
        XCTAssertEqual(restarts, 1)
        XCTAssertEqual(record.all, ["prepare first", "prepare second"])
        XCTAssertEqual(session.phase, .failed, "this build has no guest: \(session.status.logText)")
        let log = try String(contentsOf: first.logs.appendingPathComponent("session.log"), encoding: .utf8)
        XCTAssertTrue(log.contains("stopped before the boot") && !log.contains("failed"), log)

        // failed: the restart starts at once
        session.restart {
            restarts += 1
            session.start(first) {}
        }
        XCTAssertEqual(restarts, 2)
        XCTAssertEqual(session.phase, .starting)
        try await waitWhile { session.isActive }
        XCTAssertEqual(session.phase, .failed)
    }

    /// A restart whose stop ends in a failure starts nothing: the failure
    /// is what the session shows
    @MainActor
    func testAFailureDropsTheRestart() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("van-session-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let session = GuestSession()
        session.start(configuration(dir, "first")) {
            try await Task.sleep(nanoseconds: 300_000_000)
        }
        var restarts = 0
        session.restart { restarts += 1 }
        session.fail(GuestFailure(runtime: "the stop failed"))
        try await waitWhile { session.phase != .stopped }
        try await Task.sleep(nanoseconds: 200_000_000)
        XCTAssertEqual(restarts, 0)
        XCTAssertFalse(session.isActive)
    }

    /// A Stop while a restart waits for its stop (the guest screen's Stop
    /// after its Restart) cancels the restart: the guest stays stopped
    @MainActor
    func testAStopCancelsTheRestart() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("van-session-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let first = configuration(dir, "first")
        let record = Record()
        let session = GuestSession()
        session.start(first) {
            record.add("prepare")
            try await Task.sleep(nanoseconds: 300_000_000)
        }
        // in the prepare: the session log is this start's
        try await waitWhile { record.all.isEmpty }
        var restarts = 0
        session.restart { restarts += 1 }
        XCTAssertEqual(session.phase, .stopping)
        session.stop()
        try await waitWhile { session.isActive }
        try await Task.sleep(nanoseconds: 200_000_000)
        XCTAssertEqual(session.phase, .stopped)
        XCTAssertEqual(restarts, 0, "the Stop cancelled the restart")
        let log = try String(contentsOf: first.logs.appendingPathComponent("session.log"), encoding: .utf8)
        XCTAssertTrue(log.contains("restart asked") && log.contains("restart cancelled"), log)

        // a restart after it is a restart again
        session.restart { restarts += 1 }
        XCTAssertEqual(restarts, 1)
    }
}
