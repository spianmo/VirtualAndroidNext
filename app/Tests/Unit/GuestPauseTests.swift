// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's pause in the background (GuestPause.swift): the app's scene
// phases to pauses and resumes of a fake pauser, with a short delay.
import XCTest

/// Records the pauses and resumes (the pause queue's thread); answers the
/// pauses with `results` in turn (then .paused), each after `wait` s
final class FakePauser: GuestPauser, @unchecked Sendable {
    private let lock = NSLock()
    private var log: [String] = []
    private var results: [GuestPauseResult]
    private let wait: Double

    init(results: [GuestPauseResult] = [], wait: Double = 0) {
        self.results = results
        self.wait = wait
    }

    var calls: [String] {
        lock.lock()
        defer { lock.unlock() }
        return log
    }

    func pause(timeoutMs: UInt32) -> GuestPauseResult {
        if wait > 0 { Thread.sleep(forTimeInterval: wait) }
        lock.lock()
        defer { lock.unlock() }
        log.append("pause \(timeoutMs)")
        return results.isEmpty ? .paused : results.removeFirst()
    }

    func resume() {
        lock.lock()
        defer { lock.unlock() }
        log.append("resume")
    }
}

@MainActor
final class FakeBackgroundTasks: GuestBackgroundTasks {
    private(set) var begun = 0
    private(set) var open: Set<Int> = []
    private var expirations: [Int: @MainActor @Sendable () -> Void] = [:]

    func begin(_ name: String, expired: @escaping @MainActor @Sendable () -> Void) -> Int? {
        begun += 1
        open.insert(begun)
        expirations[begun] = expired
        return begun
    }

    func end(_ id: Int) {
        open.remove(id)
        expirations[id] = nil
    }

    /// iOS ends the open tasks
    func expireAll() {
        for (_, e) in expirations { e() }
    }
}

final class GuestPauseTests: XCTestCase {
    @MainActor
    private func controller(_ pauser: FakePauser, delay: Double = 0.2) -> (GuestPauseController, FakeBackgroundTasks,
                                                                             LogLines) {
        let tasks = FakeBackgroundTasks()
        let c = GuestPauseController(delay: delay, tasks: tasks)
        let lines = LogLines()
        c.onLog = { lines.add($0) }
        c.attach(pauser)
        c.setGuestRuns(true)
        return (c, tasks, lines)
    }

    @MainActor
    private func settle(_ seconds: Double) async throws {
        try await Task.sleep(nanoseconds: UInt64(seconds * 1e9))
    }

    /// Waits (at most 5 s) until cond holds
    @MainActor
    private func eventually(_ what: String, _ cond: () -> Bool) async throws {
        let deadline = Date().addingTimeInterval(5)
        while !cond() {
            if Date() > deadline {
                XCTFail("not within 5 s: \(what)")
                return
            }
            try await Task.sleep(nanoseconds: 20_000_000)
        }
    }

    /// 2 s (here 0.2 s) in the background: paused under a background task,
    /// which ends with the pause; inactive changes nothing; active resumes
    @MainActor
    func testPausesInTheBackgroundAndResumesWhenActive() async throws {
        let p = FakePauser()
        let (c, tasks, lines) = controller(p)
        var changes: [Bool] = []
        c.onChange = { changes.append($0) }
        c.phaseChanged(.inactive)
        c.phaseChanged(.background)
        XCTAssertEqual(tasks.begun, 1, "the background task begins with the background")
        XCTAssertEqual(tasks.open.count, 1)
        try await settle(0.1)
        XCTAssertTrue(p.calls.isEmpty, "not before the delay")
        try await eventually("paused") { c.paused }
        XCTAssertEqual(p.calls, ["pause \(GuestPauseController.timeoutMs)"])
        XCTAssertTrue(tasks.open.isEmpty, "the background task ends with the pause")
        XCTAssertTrue(lines.all.contains { $0.hasPrefix("pause: Android paused after ") })
        // the app switcher on the way back: still paused
        c.phaseChanged(.inactive)
        try await settle(0.1)
        XCTAssertTrue(c.paused)
        XCTAssertEqual(p.calls.count, 1)
        c.phaseChanged(.active)
        XCTAssertFalse(c.paused, "resumed at once")
        try await eventually("resumed") { p.calls.count == 2 && lines.all.contains { $0.hasPrefix("resume:") } }
        XCTAssertEqual(p.calls, ["pause \(GuestPauseController.timeoutMs)", "resume"])
        XCTAssertTrue(lines.all.contains {
            $0.hasPrefix("resume: Android resumed in ") && $0.contains("s paused")
                && $0.contains("% of a core) in ") && $0.contains("s in the background")
        })
        XCTAssertTrue(lines.all.contains { $0.hasPrefix("resume: the busiest threads in the background: ") })
        XCTAssertEqual(changes, [true, false])
        // a second stay pauses again
        c.phaseChanged(.background)
        try await eventually("paused again") { c.paused }
        XCTAssertEqual(tasks.begun, 2)
        c.phaseChanged(.active)
        try await eventually("resumed again") { p.calls.filter { $0 == "resume" }.count == 2 }
    }

    /// A moment in the background (shorter than the delay) and Control
    /// Center (inactive only) do not pause
    @MainActor
    func testABriefBackgroundOrControlCenterDoesNotPause() async throws {
        let p = FakePauser()
        let (c, tasks, _) = controller(p)
        c.phaseChanged(.background)
        try await settle(0.05)
        c.phaseChanged(.inactive)
        c.phaseChanged(.active)
        try await settle(0.5)
        XCTAssertTrue(p.calls.isEmpty, "no pause for a moment in the background")
        XCTAssertFalse(c.paused)
        XCTAssertTrue(tasks.open.isEmpty, "the background task ended on the return")
        c.phaseChanged(.inactive)
        try await settle(0.5)
        c.phaseChanged(.active)
        try await settle(0.1)
        XCTAssertTrue(p.calls.isEmpty, "no pause while only inactive")
        XCTAssertEqual(tasks.begun, 1)
    }

    /// The return while the pause waits for the vCPUs: the resume follows
    /// the pause, and nothing stays paused
    @MainActor
    func testReturnDuringThePauseResumesAfterIt() async throws {
        let p = FakePauser(wait: 0.4)
        let (c, tasks, lines) = controller(p)
        c.phaseChanged(.background)
        try await settle(0.3)
        c.phaseChanged(.active)
        try await eventually("the resume after the pause") { lines.all.contains { $0.contains("back while it paused") } }
        XCTAssertEqual(p.calls, ["pause \(GuestPauseController.timeoutMs)", "resume"])
        XCTAssertFalse(c.paused)
        XCTAssertTrue(tasks.open.isEmpty)
        XCTAssertTrue(lines.all.contains { $0.contains("back while it paused") })
    }

    /// Back and in the background again while the first stay's pause
    /// still waits for the vCPUs: the second stay has a background task
    /// from its start, the resume follows the first pause, and the second
    /// stay pauses after the delay (then the return resumes it)
    @MainActor
    func testASecondStayDuringASlowPausePausesToo() async throws {
        let p = FakePauser(wait: 0.4)
        let (c, tasks, lines) = controller(p)
        c.phaseChanged(.background)
        try await settle(0.3)
        c.phaseChanged(.active)
        c.phaseChanged(.background)
        XCTAssertEqual(tasks.begun, 2, "the second stay's background task begins with it")
        XCTAssertEqual(tasks.open.count, 1)
        try await eventually("the second stay paused") { c.paused }
        let pause = "pause \(GuestPauseController.timeoutMs)"
        XCTAssertEqual(p.calls, [pause, "resume", pause])
        XCTAssertTrue(tasks.open.isEmpty, "the background task ends with the second pause")
        XCTAssertEqual(tasks.begun, 2)
        XCTAssertTrue(lines.all.contains { $0.contains("after the app came back; the resume follows") })
        XCTAssertEqual(lines.all.filter { $0.hasPrefix("pause: Android paused after ") }.count, 1,
                       "only the second stay's pause is the app's")
        c.phaseChanged(.active)
        XCTAssertFalse(c.paused)
        try await eventually("resumed") { p.calls.count == 4 }
        XCTAssertEqual(p.calls.last, "resume")
    }

    /// A pause while the kernel loads (a start, a reboot) is asked again;
    /// a pause that times out leaves the guest running
    @MainActor
    func testLoadingIsAskedAgainAndATimeoutRunsOn() async throws {
        let p = FakePauser(results: [.loading("the guest's kernel is loading"), .paused])
        let (c, tasks, lines) = controller(p, delay: 0.1)
        c.phaseChanged(.background)
        try await settle(0.3)
        XCTAssertEqual(p.calls.count, 1)
        XCTAssertFalse(c.paused)
        XCTAssertEqual(tasks.open.count, 1, "the background task lasts for the next try")
        try await eventually("paused at the second try") { c.paused }
        XCTAssertEqual(p.calls.count, 2)
        XCTAssertTrue(tasks.open.isEmpty)
        XCTAssertTrue(lines.all.contains { $0.hasPrefix("pause: not yet (the guest's kernel is loading)") })
        c.phaseChanged(.active)

        let q = FakePauser(results: [.timeout("3 of 4 vCPUs parked at once within 5000 ms")])
        let (d, dTasks, dLines) = controller(q, delay: 0.1)
        d.phaseChanged(.background)
        try await eventually("the timeout's answer") { dLines.all.contains { $0.hasPrefix("pause: Android runs on") } }
        try await settle(0.2)
        XCTAssertEqual(q.calls.count, 1, "a timeout is not asked again")
        XCTAssertFalse(d.paused)
        XCTAssertTrue(dTasks.open.isEmpty)
        XCTAssertTrue(dLines.all.contains { $0.hasPrefix("pause: Android runs on: 3 of 4 vCPUs") })
        d.phaseChanged(.active)
        try await settle(0.1)
        XCTAssertEqual(q.calls.count, 1, "nothing to resume")
    }

    /// A stop (or a failure) while paused ends the run: nothing is paused,
    /// and the return resumes nothing; a guest that does not run is not
    /// paused; the guest gone ends its pause
    @MainActor
    func testStopWhilePausedAndNoRun() async throws {
        let p = FakePauser()
        let (c, tasks, lines) = controller(p)
        c.phaseChanged(.background)
        try await eventually("paused") { c.paused }
        c.setGuestRuns(false)
        XCTAssertFalse(c.paused)
        XCTAssertTrue(lines.all.contains("pause: the run ended while paused"))
        c.phaseChanged(.active)
        try await settle(0.1)
        XCTAssertEqual(p.calls, ["pause \(GuestPauseController.timeoutMs)"], "no resume of a run that ended")
        // no run: no pause and no background task
        c.phaseChanged(.background)
        try await settle(0.4)
        XCTAssertEqual(p.calls.count, 1)
        XCTAssertEqual(tasks.begun, 1)
        // the run begins in the background: paused after the delay
        c.setGuestRuns(true)
        try await eventually("the run that began in the background paused") { c.paused }
        XCTAssertEqual(p.calls.count, 2)
        // the guest gone
        c.attach(nil)
        XCTAssertFalse(c.paused)
        c.phaseChanged(.active)
        try await settle(0.1)
        XCTAssertEqual(p.calls.count, 2)
    }

    /// iOS ends the background task before the pause: ended, said so
    @MainActor
    func testBackgroundTaskExpiry() async throws {
        let p = FakePauser()
        let (c, tasks, lines) = controller(p, delay: 1)
        c.phaseChanged(.background)
        tasks.expireAll()
        XCTAssertTrue(tasks.open.isEmpty)
        XCTAssertTrue(lines.all.contains("pause: iOS ended the background task"))
        c.phaseChanged(.active)
    }

    /// The session without a guest: the background holds the frames, and
    /// nothing is paused
    @MainActor
    func testSessionWithoutAGuestDoesNotPause() async throws {
        let tasks = FakeBackgroundTasks()
        let session = GuestSession(pause: GuestPauseController(delay: 0.1, tasks: tasks))
        session.scenePhase(.background)
        try await Task.sleep(nanoseconds: 300_000_000)
        XCTAssertFalse(session.paused)
        XCTAssertEqual(tasks.begun, 0)
        session.scenePhase(.active)
    }
}

/// The threads' CPU times: this thread's own grows with its work, and
/// the busiest of a span are named with their time
final class ThreadCPUTests: XCTestCase {
    func testThreadCPUSecondsAndTheBusiest() {
        let worker = Thread {
            let end = Date().addingTimeInterval(2)
            var x = 0.0
            while Date() < end { x += sin(x) }
            _ = x
        }
        worker.name = "van-test-busy"
        let before = threadCPUSeconds()
        XCTAssertFalse(before.isEmpty)
        worker.start()
        var after = before
        let deadline = Date().addingTimeInterval(3)
        while Date() < deadline {
            Thread.sleep(forTimeInterval: 0.05)
            after = threadCPUSeconds()
            if let busy = after.first(where: { $0.value.name == "van-test-busy" }), busy.value.seconds > 0.2 { break }
        }
        let line = busiestThreads(from: before, to: after)
        XCTAssertTrue(line.hasPrefix("van-test-busy "), line)
        XCTAssertEqual(busiestThreads(from: after, to: after), "none")
    }
}

/// Log lines from the main actor
@MainActor
final class LogLines {
    private(set) var all: [String] = []
    func add(_ line: String) { all.append(line) }
}
