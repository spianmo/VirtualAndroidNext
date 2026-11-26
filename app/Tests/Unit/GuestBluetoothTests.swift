// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth LE bridge's pure parts (Bridges/BluetoothBridge.swift;
// README.md, Host bridges: Bluetooth), on macOS and in the Simulator,
// without a central manager (none is made: a test bundle has no Bluetooth
// usage string): the decision before a boot (asked with the switch on where
// the host has Bluetooth, the plan's Bluetooth with the permission only, a
// note otherwise, nothing with the switch off or without the radio); Core
// Bluetooth's advertisementData as the runtime takes it (the name and its
// fallback, the service, overflow and solicited UUIDs, manufacturer data,
// service data in order, TX power, connectable, an RSSI out of range); the
// ATT error of Core Bluetooth's errors and a disconnection's reason; a
// descriptor's value; a database's layout (ids, the includes, the
// descriptors after their characteristic); the van_vm_host of a plan with
// and without Bluetooth (version 5's fields) and its callbacks reaching the
// bridge, which answers a connection to a peripheral it never saw as
// failed.
import CoreBluetooth
import Foundation
import XCTest
import VanVMTypes

private final class BluetoothRecorder: GuestPeripheralSink, GuestBluetoothSink, @unchecked Sendable {
    private let lock = NSLock()
    private(set) var disconnected: [(UInt64, GuestBluetoothReason)] = []
    private(set) var results: [(UInt64, UInt64, Int32)] = []

    func sensor(_ sensor: GuestSensor, _ values: [Float]) {}
    func location(_ fix: GuestLocationFix) {}
    func cameraFrame(index: UInt32, nv21: UnsafeRawBufferPointer, width: UInt32, height: UInt32, timestampNs: Int64) {}
    func battery(_ state: GuestBattery) {}
    func fingerprint(_ finger: Int32) {}
    func keyboard(_ choice: GuestKeyboardChoice) {}
    func audioRead(_ pcm: UnsafeMutablePointer<Int16>, frames: Int, channels: Int) -> Int { 0 }
    func audioWrite(_ pcm: UnsafePointer<Int16>, frames: Int, channels: Int) -> Int { 0 }
    func bluetoothAdvertisement(_ advertisement: GuestBluetoothAdvertisement) {}
    func bluetoothConnected(_ peripheral: UInt64, database: [GuestGattAttribute], mtu: UInt32) {}
    func bluetoothDisconnected(_ peripheral: UInt64, reason: GuestBluetoothReason) {
        lock.lock()
        disconnected.append((peripheral, reason))
        lock.unlock()
    }
    func bluetoothResult(_ peripheral: UInt64, request: UInt64, attError: Int32, value: Data) {
        lock.lock()
        results.append((peripheral, request, attError))
        lock.unlock()
    }
    func bluetoothNotification(_ peripheral: UInt64, attribute: UInt32, value: Data) {}

    var snapshot: (disconnected: [(UInt64, GuestBluetoothReason)], results: [(UInt64, UInt64, Int32)]) {
        lock.lock()
        defer { lock.unlock() }
        return (disconnected, results)
    }
}

final class GuestBluetoothTests: XCTestCase {
    private let host = GuestHostCapabilities(cameras: [], sensors: 0, hasBluetooth: true)

    func testDecision() {
        var undecided = GuestPermissionSnapshot(camera: .granted, microphone: .granted, location: .granted)
        let on = GuestPeripheralSwitches()
        XCTAssertEqual(GuestPeripheralDecision.requests(on, undecided, host), [.bluetooth])
        var off = on
        off.bluetooth = false
        XCTAssertEqual(GuestPeripheralDecision.requests(off, undecided, host), [], "off: not asked")
        var noRadio = host
        noRadio.hasBluetooth = false
        XCTAssertEqual(GuestPeripheralDecision.requests(on, undecided, noRadio), [], "the Simulator: none")
        XCTAssertFalse(GuestPeripheralDecision.plan(on, undecided, host).bluetooth)
        XCTAssertEqual(GuestPeripheralDecision.plan(on, undecided, host).notes,
                       ["bluetooth: not answered; Android's Bluetooth finds nothing"])
        undecided.bluetooth = .granted
        let plan = GuestPeripheralDecision.plan(on, undecided, host)
        XCTAssertTrue(plan.bluetooth)
        XCTAssertTrue(plan.notes.isEmpty)
        XCTAssertTrue(plan.summary.hasSuffix(", bluetooth LE"))
        XCTAssertFalse(GuestPeripheralDecision.plan(off, undecided, host).summary.contains("bluetooth"))
        XCTAssertFalse(GuestPeripheralDecision.plan(off, undecided, host).bluetooth)
        XCTAssertFalse(GuestPeripheralDecision.plan(on, undecided, noRadio).bluetooth)
        undecided.bluetooth = .denied
        XCTAssertEqual(GuestPeripheralDecision.requests(on, undecided, host), [], "a denial is not asked again")
        XCTAssertEqual(GuestPeripheralDecision.plan(on, undecided, host).notes,
                       ["bluetooth: not allowed (Settings > Privacy > Bluetooth); Android's Bluetooth finds nothing"])
    }

    func testAdvertisementData() {
        let hr = CBUUID(string: "180D")
        let custom = CBUUID(string: "7F1E0001-5642-4C45-9B3A-56414E544553")
        let data: [String: Any] = [
            CBAdvertisementDataLocalNameKey: "Pulse",
            CBAdvertisementDataIsConnectable: NSNumber(value: true),
            CBAdvertisementDataTxPowerLevelKey: NSNumber(value: -4),
            CBAdvertisementDataServiceUUIDsKey: [hr],
            CBAdvertisementDataOverflowServiceUUIDsKey: [custom],
            CBAdvertisementDataSolicitedServiceUUIDsKey: [CBUUID(string: "1812")],
            CBAdvertisementDataManufacturerDataKey: Data([0xff, 0xff, 1]),
            CBAdvertisementDataServiceDataKey: [CBUUID(string: "FEAA"): Data([1, 2]), hr: Data([3])],
        ]
        let a = GuestBluetoothAdvertisement.from(data, peripheral: 7, rssi: -61, fallbackName: "GAP name")
        XCTAssertEqual(a.peripheral, 7)
        XCTAssertEqual(a.rssi, -61)
        XCTAssertTrue(a.connectable)
        XCTAssertEqual(a.name, "Pulse")
        XCTAssertEqual(a.txPower, -4)
        XCTAssertEqual(a.services, [Data([0x18, 0x0d]), custom.data])
        XCTAssertEqual(a.solicited, [Data([0x18, 0x12])])
        XCTAssertEqual(a.manufacturer, Data([0xff, 0xff, 1]))
        XCTAssertEqual(a.serviceData, [GuestServiceData(uuid: Data([0x18, 0x0d]), data: Data([3])),
                                       GuestServiceData(uuid: Data([0xfe, 0xaa]), data: Data([1, 2]))])
        // a bare advertisement: the peripheral's name, unknown RSSI, nothing else
        let bare = GuestBluetoothAdvertisement.from([:], peripheral: 8, rssi: 127, fallbackName: "GAP name")
        XCTAssertEqual(bare, GuestBluetoothAdvertisement(peripheral: 8, rssi: 127, connectable: false, name: "GAP name"))
        XCTAssertEqual(GuestBluetoothAdvertisement.from([:], peripheral: 8, rssi: 50, fallbackName: nil).rssi, 127)
        XCTAssertNil(GuestBluetoothAdvertisement.from([:], peripheral: 8, rssi: -50, fallbackName: nil).name)
    }

    func testErrorsAndReasons() {
        XCTAssertEqual(GuestBluetoothErrors.attError(nil), 0)
        XCTAssertEqual(GuestBluetoothErrors.attError(NSError(domain: CBATTErrorDomain, code: 5)), 5)
        XCTAssertEqual(GuestBluetoothErrors.attError(NSError(domain: CBATTErrorDomain, code: 0x80)), 0x80)
        XCTAssertEqual(GuestBluetoothErrors.attError(NSError(domain: CBErrorDomain, code: 3)), 0x0e)
        XCTAssertEqual(GuestBluetoothErrors.attError(NSError(domain: NSPOSIXErrorDomain, code: 1)), 0x0e)
        XCTAssertEqual(GuestBluetoothReason.ofDisconnect(nil), .local)
        XCTAssertEqual(GuestBluetoothReason.ofDisconnect(NSError(domain: CBErrorDomain,
                                                                 code: CBError.Code.connectionTimeout.rawValue)),
                       .timeout)
        XCTAssertEqual(GuestBluetoothReason.ofDisconnect(NSError(domain: CBErrorDomain,
                                                                 code: CBError.Code.peripheralDisconnected.rawValue)),
                       .remote)
        XCTAssertEqual(GuestBluetoothErrors.descriptorValue(Data([1, 2])), Data([1, 2]))
        XCTAssertEqual(GuestBluetoothErrors.descriptorValue("Pulse"), Data("Pulse".utf8))
        XCTAssertEqual(GuestBluetoothErrors.descriptorValue(NSNumber(value: 0x0102)), Data([0x02, 0x01]))
        XCTAssertEqual(GuestBluetoothErrors.descriptorValue(nil), Data())
    }

    func testDatabaseLayout() {
        let hr = GuestGattDatabase.Service(uuid: Data([0x18, 0x0d]), primary: true, includes: [1, 7, 0],
                                           characteristics: [
                                               .init(uuid: Data([0x2a, 0x37]), properties: 0x10,
                                                     descriptors: [Data([0x29, 0x02])]),
                                               .init(uuid: Data([0x2a, 0x38]), properties: 0x02, descriptors: []),
                                           ])
        let other = GuestGattDatabase.Service(uuid: Data(repeating: 9, count: 16), primary: false, includes: [],
                                              characteristics: [.init(uuid: Data([0x2a, 0x00]), properties: 0x02,
                                                                      descriptors: [Data([0x29, 0x01]),
                                                                                    Data([0x29, 0x04])])])
        let l = GuestGattDatabase.layout([hr, other])
        XCTAssertEqual(l.attributes.map(\.kind), [.primaryService, .include, .characteristic, .descriptor,
                                                  .characteristic, .secondaryService, .characteristic, .descriptor,
                                                  .descriptor])
        XCTAssertEqual(l.attributes.map(\.id), [1, 0, 3, 4, 5, 2, 6, 7, 8])
        XCTAssertEqual(l.attributes[1].include, 2, "the second service; itself and one not listed left out")
        XCTAssertEqual(l.attributes[2].properties, 0x10)
        XCTAssertEqual(l.characteristicIds, [[3, 5], [6]])
        XCTAssertEqual(l.descriptorIds, [[[4], []], [[7, 8]]])
        XCTAssertTrue(GuestGattDatabase.layout([]).attributes.isEmpty)
    }

    func testHostOfAPlan() {
        XCTAssertGreaterThanOrEqual(VAN_VM_HOST_VERSION, 5, "bluetooth is version 5's")
        let bridges = GuestBridges()
        let recorder = BluetoothRecorder()
        bridges.sink = recorder
        var plan = GuestPeripheralPlan()
        let without = bridges.makeHost(plan)
        XCTAssertEqual(without.bluetooth, 0)
        XCTAssertNil(without.bluetooth_scan)
        XCTAssertNil(without.bluetooth_connect)
        XCTAssertNil(without.bluetooth_gatt)
        plan.bluetooth = true
        let host = bridges.makeHost(plan)
        XCTAssertEqual(host.bluetooth, 1)
        XCTAssertNotNil(host.bluetooth_scan)
        XCTAssertNotNil(host.bluetooth_gatt)
        // the callbacks reach the bridge (no manager made: the plan was not
        // begun): a peripheral it never saw fails, a request without a link
        // gets Unlikely Error
        host.bluetooth_connect?(host.opaque, 42, 1)
        var request = van_vm_bt_gatt_request()
        request.size = UInt64(MemoryLayout<van_vm_bt_gatt_request>.size)
        request.peripheral = 42
        request.request = 9
        request.op = 0
        host.bluetooth_gatt?(host.opaque, &request)
        host.bluetooth_scan?(host.opaque, 1, 1)
        let done = expectation(description: "the bridge's queue")
        DispatchQueue.global().async {
            for _ in 0..<200 {
                if recorder.snapshot.results.count == 1 { break }
                Thread.sleep(forTimeInterval: 0.01)
            }
            done.fulfill()
        }
        wait(for: [done], timeout: 5)
        let s = recorder.snapshot
        XCTAssertEqual(s.disconnected.map(\.0), [42])
        XCTAssertEqual(s.disconnected.map(\.1), [.failed])
        XCTAssertEqual(s.results.map(\.1), [9])
        XCTAssertEqual(s.results.map(\.2), [0x0e])
        _ = withExtendedLifetime(bridges) { bridges.bluetooth.status }
    }
}
