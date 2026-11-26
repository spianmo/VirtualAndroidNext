// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth LE bridge's bookkeeping (Bridges/BluetoothState.swift),
// without Core Bluetooth: the guest's connections matched with Core
// Bluetooth's answers (an off and an on again before the cancel's
// didDisconnect: that answer ends nothing, the connect follows it; an
// attempt's cancel answered by didFailToConnect; a link's own end; a cancel
// overdue, settled at once or later; the radio off and on; the run's end;
// didConnect of nothing asked), the services of a database (the primary
// ones, then the secondary ones their includes name, an included primary
// service by its UUID, the GAP and GATT services left out, self-includes and
// cycles, at most 512), and the peripherals held
// (let go 5 minutes after the last sight unless in use, looked for at most
// every 30 s, held again when seen again).
import Foundation
import XCTest

private final class FakeService {
    let uuid: Data
    var includes: [FakeService] = []
    init(_ short: UInt8) { uuid = Data([0x18, short]) }
    init(_ uuid: Data) { self.uuid = uuid }
}

final class GuestBluetoothStateTests: XCTestCase {
    func testReconnectBeforeTheCancelIsAnswered() {
        var c = GuestBluetoothConnections()
        XCTAssertNil(c.want(1, true), "the radio is not on yet")
        XCTAssertEqual(c.power(true), [1])
        XCTAssertEqual(c.asked[1], .connect)
        XCTAssertTrue(c.didConnect(1).link)
        // the guest's off, then its on again within milliseconds (AOSP's
        // disarm and re-arm): no connect while the cancel is unanswered;
        // the cancel's didDisconnect ends nothing and the connect follows
        guard case .cancel? = c.want(1, false) else { return XCTFail("a cancel") }
        XCTAssertNil(c.want(1, true), "no connect while it disconnects")
        let answer = c.didEnd(1)
        XCTAssertFalse(answer.ended, "the cancel's answer is not the new attempt's end")
        XCTAssertEqual(answer.then, .connect)
        XCTAssertTrue(c.wanted.contains(1))
        XCTAssertTrue(c.didConnect(1).link)
        // the new link's own end is the guest's
        XCTAssertTrue(c.didEnd(1).ended)
        XCTAssertFalse(c.wanted.contains(1))
        XCTAssertNil(c.asked[1])
        // an attempt cancelled and asked again; didFailToConnect answers the
        // cancel, then the new attempt's failure is the guest's
        XCTAssertEqual(c.want(2, true), .connect)
        guard case .cancel? = c.want(2, false) else { return XCTFail("a cancel") }
        XCTAssertNil(c.want(2, true))
        XCTAssertEqual(c.didEnd(2).then, .connect)
        let failed = c.didEnd(2)
        XCTAssertTrue(failed.ended)
        XCTAssertNil(failed.then)
        // a stray answer: nothing
        XCTAssertFalse(c.didEnd(2).ended)
    }

    func testCancelOverdueRadioAndRunEnd() {
        var c = GuestBluetoothConnections()
        _ = c.power(true)
        XCTAssertEqual(c.want(3, true), .connect)
        guard case .cancel(let first)? = c.want(3, false) else { return XCTFail("a cancel") }
        XCTAssertNil(c.want(3, true))
        // unanswered, not settled: it still waits
        XCTAssertNil(c.overdue(3, cancel: first, settled: false))
        XCTAssertEqual(c.asked[3], .cancel(first))
        XCTAssertNil(c.overdue(3, cancel: first + 1, settled: true), "another cancel's check: nothing")
        // settled (the peripheral disconnected, or waited long enough): over,
        // the connect the guest asked follows; the late answer then is not
        // the cancel's (a race the bridge's waits make unlikely)
        XCTAssertEqual(c.overdue(3, cancel: first, settled: true), .connect)
        XCTAssertNil(c.overdue(3, cancel: first, settled: true), "once")
        XCTAssertTrue(c.didConnect(3).link)
        // a didConnect after a cancel: not the guest's (the cancel's answer follows)
        guard case .cancel(let third)? = c.want(3, false) else { return XCTFail("a cancel") }
        let late = c.didConnect(3)
        XCTAssertFalse(late.link)
        XCTAssertNil(late.then)
        XCTAssertEqual(c.asked[3], .cancel(third))
        XCTAssertFalse(c.didEnd(3).ended)
        // a didConnect nothing asked for: cancelled
        let stray = c.didConnect(9)
        XCTAssertFalse(stray.link)
        guard case .cancel? = stray.then else { return XCTFail("cancelled") }
        // the radio off: what the guest wanted ends, nothing is asked any more
        XCTAssertEqual(c.want(4, true), .connect)
        XCTAssertEqual(c.want(5, true), .connect)
        XCTAssertTrue(c.didConnect(5).link)
        XCTAssertEqual(c.power(false), [4, 5])
        XCTAssertTrue(c.wanted.isEmpty && c.asked.isEmpty)
        XCTAssertNil(c.want(6, true), "off: no connect")
        XCTAssertEqual(c.power(true), [6])
        // the run's end: every attempt and link cancelled, nothing wanted
        XCTAssertEqual(c.want(7, true), .connect)
        XCTAssertTrue(c.didConnect(7).link)
        let cancels = c.stopAll()
        XCTAssertEqual(cancels.map(\.id), [6, 7])
        XCTAssertTrue(c.wanted.isEmpty)
        XCTAssertNil(c.drop(6), "already cancelled")
        XCTAssertFalse(c.didEnd(6).ended)
        XCTAssertNil(c.didEnd(7).then)
    }

    func testDropEndsTheGuestsAttempt() {
        var c = GuestBluetoothConnections()
        _ = c.power(true)
        XCTAssertEqual(c.want(8, true), .connect)
        XCTAssertTrue(c.didConnect(8).link)
        guard case .cancel? = c.drop(8) else { return XCTFail("a cancel") }
        XCTAssertFalse(c.wanted.contains(8))
        XCTAssertFalse(c.didEnd(8).ended, "the bridge pushed the end itself")
    }

    func testServicesWithSecondaryOnes() {
        let hr = FakeService(0x0d)
        let battery = FakeService(0x0f)
        let hid = FakeService(0x12)
        let secondary = FakeService(0xa0)  // only through an include
        let nested = FakeService(0xa1)     // included by the secondary one
        let batteryAgain = FakeService(0x0f)  // Core Bluetooth's own object of an included primary
        let gatt = FakeService(0x01)
        let gap = FakeService(0x00)  // listed (Core Bluetooth hides it), never included
        hr.includes = [battery, gatt, gap]
        hid.includes = [batteryAgain, secondary]
        secondary.includes = [nested, secondary, hid]
        let entries = GuestGattServices.gather([hr, battery, hid, gap], uuid: { $0.uuid }, includes: { $0.includes })
        XCTAssertEqual(entries.map(\.service.uuid), [hr, battery, hid, gap, secondary, nested].map(\.uuid))
        guard entries.count == 6 else { return XCTFail("the secondary services listed") }
        XCTAssertEqual(entries.map(\.primary), [true, true, true, true, false, false])
        XCTAssertEqual(entries[0].includes, [1])
        XCTAssertEqual(entries[2].includes, [1, 4], "the included primary by its UUID, the secondary appended")
        XCTAssertEqual(entries[4].includes, [5, 4, 2])
        XCTAssertTrue(entries[5].includes.isEmpty)
        XCTAssertTrue(entries[1].includes.isEmpty)
        XCTAssertTrue(GuestGattServices.gather([FakeService](), uuid: { $0.uuid }, includes: { $0.includes }).isEmpty)
        // at most `limit` services
        let root = FakeService(Data([0x18, 0x00]))
        var last = root
        for i in 1...600 {
            let s = FakeService(Data([0xa0 | UInt8(i >> 8), UInt8(i & 0xff)]))
            last.includes = [s]
            last = s
        }
        let long = GuestGattServices.gather([root], uuid: { $0.uuid }, includes: { $0.includes })
        XCTAssertEqual(long.count, GuestGattServices.limit)
        XCTAssertEqual(long.last?.includes, [], "the one past the limit left out")
    }

    func testRecentPeripherals() {
        var r = GuestBluetoothRecent<String>()
        r.saw(1, "a", at: 0, inUse: { _ in false })
        r.saw(2, "b", at: 10, inUse: { _ in false })
        r.saw(3, "c", at: 100, inUse: { _ in false })
        XCTAssertEqual(r.count, 3)
        // more than 5 minutes since its last sight and not in use: let go
        r.saw(3, "c", at: 305, inUse: { _ in false })
        XCTAssertNil(r[1])
        XCTAssertEqual(r[2], "b", "seen 295 s ago")
        // looked for at most every 30 s
        r.saw(4, "d", at: 320, inUse: { _ in false })
        XCTAssertEqual(r[2], "b", "within 30 s of the last look")
        // in use: kept
        r.saw(4, "d", at: 340, inUse: { $0 == 2 })
        XCTAssertEqual(r[2], "b")
        r.saw(4, "d", at: 380, inUse: { _ in false })
        XCTAssertNil(r[2])
        XCTAssertEqual(r[3], "c")
        XCTAssertEqual(r.count, 2)
        // seen again: held again
        r.saw(1, "a", at: 400, inUse: { _ in false })
        XCTAssertEqual(r[1], "a")
    }
}
