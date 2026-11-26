// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host's Bluetooth LE central behind the guest's Bluetooth controller
// (README.md, Host bridges: Bluetooth; runtime/README.md, Bluetooth):
// Core Bluetooth's CBCentralManager, foreground only (no restore
// identifier, no background mode), its power alert off. The guest's LE
// scans (van_vm_host.bluetooth_scan) scan for every peripheral with
// duplicates, each advertisement pushed (van_vm_bluetooth_advertisement:
// advertisementData as it is, the runtime rebuilds the guest's reports);
// its connection attempts (bluetooth_connect) connect the peripheral of
// that id (each of Core Bluetooth's answers matched with the connect or
// cancel it answers: GuestBluetoothConnections, BluetoothState.swift),
// read its whole GATT database (the primary services, the secondary ones
// their includes name, the includes, characteristics, descriptors:
// GuestGattServices; at most 20 s) and push it with the ATT MTU
// (maximumWriteValueLength(.withoutResponse) + 3); its GATT requests
// (bluetooth_gatt) are reads, writes (with or without a response) and
// notify switches of those characteristics and descriptors, each result
// pushed with the ATT error Core Bluetooth gives (CBATTErrorDomain's code,
// else Unlikely Error 0x0e). A characteristic's update that no read waits
// for is a notification or indication. iOS gives an application only the
// LE central role: no classic Bluetooth (BR/EDR) and no peripheral role.
// The peripherals' ids are this process's (one per CBPeripheral
// identifier, from 1, kept for the process's life); the guest never sees
// them (the runtime gives each a random static address of its own). The
// CBPeripherals held are those seen in the last 5 minutes or in use
// (GuestBluetoothRecent); a connect to one let go retrieves it by its
// identifier. The runtime calls on the device
// models' event loop: every call only records and hops to this bridge's
// queue, where the manager's delegate calls come too. A run's end
// (stopAll) cancels everything; a plan without Bluetooth (setAllowed)
// keeps the manager idle. The Bluetooth permission is settled before the
// boot (GuestPermissions: a manager made then asks, iOS's prompt waited
// for); refused, the plan has no Bluetooth and the guest's controller has
// no radio.
import CoreBluetooth
import Foundation

/// Where the Bluetooth pushes go (van/vm.h, van_vm_bluetooth_*): the run
/// in progress (GuestSession's sink); thread-safe, never waiting for the
/// guest, dropped without a run
protocol GuestBluetoothSink: AnyObject, Sendable {
    func bluetoothAdvertisement(_ advertisement: GuestBluetoothAdvertisement)
    func bluetoothConnected(_ peripheral: UInt64, database: [GuestGattAttribute], mtu: UInt32)
    func bluetoothDisconnected(_ peripheral: UInt64, reason: GuestBluetoothReason)
    func bluetoothResult(_ peripheral: UInt64, request: UInt64, attError: Int32, value: Data)
    func bluetoothNotification(_ peripheral: UInt64, attribute: UInt32, value: Data)
}

struct GuestServiceData: Equatable, Sendable {
    /// CBUUID.data: 2, 4 or 16 bytes as written
    var uuid: Data
    var data: Data
}

/// An advertisement as van_vm_bt_advertisement takes it
struct GuestBluetoothAdvertisement: Equatable, Sendable {
    var peripheral: UInt64
    /// dBm; 127 unknown
    var rssi: Int32 = 127
    var connectable = false
    var name: String?
    var txPower: Int32?
    /// CBUUID.data of each (2, 4 or 16 bytes as written)
    var services: [Data] = []
    var solicited: [Data] = []
    var manufacturer: Data?
    var serviceData: [GuestServiceData] = []

    /// Core Bluetooth's advertisementData of a peripheral: its local name,
    /// else the peripheral's own (GAP) name; the service UUIDs and the
    /// overflow ones (a backgrounded iOS advertiser's), the solicited ones,
    /// manufacturer data, service data, TX power, connectable; an RSSI of
    /// 127 or beyond -128..20 is unknown
    static func from(_ data: [String: Any], peripheral: UInt64, rssi: Int, fallbackName: String?) -> Self {
        var a = GuestBluetoothAdvertisement(peripheral: peripheral)
        a.rssi = (-128...20).contains(rssi) ? Int32(rssi) : 127
        a.connectable = (data[CBAdvertisementDataIsConnectable] as? NSNumber)?.boolValue ?? false
        a.name = (data[CBAdvertisementDataLocalNameKey] as? String) ?? fallbackName
        if let tx = data[CBAdvertisementDataTxPowerLevelKey] as? NSNumber, (-128...127).contains(tx.intValue) {
            a.txPower = tx.int32Value
        }
        var services = (data[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID]) ?? []
        services += (data[CBAdvertisementDataOverflowServiceUUIDsKey] as? [CBUUID]) ?? []
        a.services = services.map(\.data)
        a.solicited = ((data[CBAdvertisementDataSolicitedServiceUUIDsKey] as? [CBUUID]) ?? []).map(\.data)
        a.manufacturer = data[CBAdvertisementDataManufacturerDataKey] as? Data
        if let sd = data[CBAdvertisementDataServiceDataKey] as? [CBUUID: Data] {
            a.serviceData = sd.map { GuestServiceData(uuid: $0.key.data, data: $0.value) }
                .sorted { $0.uuid.lexicographicallyPrecedes($1.uuid) }
        }
        return a
    }
}

/// van/vm.h's enum van_vm_bt_kind
enum GuestGattKind: UInt32, Sendable {
    case primaryService = 0
    case secondaryService = 1
    case include = 2
    case characteristic = 3
    case descriptor = 4
}

/// One attribute of a database as van_vm_bt_attribute takes it
struct GuestGattAttribute: Equatable, Sendable {
    var kind: GuestGattKind
    var id: UInt32
    /// CBUUID.data (empty for an include)
    var uuid: Data
    var properties: UInt32 = 0
    var include: UInt32 = 0
}

/// van/vm.h's enum van_vm_bt_reason
enum GuestBluetoothReason: Int32, Sendable {
    case local = 0
    case remote = 1
    case timeout = 2
    case failed = 3

    /// A link's end: none asked by the host (no error) is the host's own;
    /// Core Bluetooth's connection timeout a lost link; the peripheral's
    /// disconnect, and any other error, the peripheral's
    static func ofDisconnect(_ error: Error?) -> Self {
        guard let error = error as NSError? else { return .local }
        if error.domain == CBErrorDomain, error.code == CBError.Code.connectionTimeout.rawValue { return .timeout }
        return .remote
    }
}

enum GuestBluetoothErrors {
    /// The ATT error code of a GATT operation's error: CBATTErrorDomain's
    /// own code (the ATT error, the application's 0x80..0x9f too), else
    /// Unlikely Error (0x0e); 0 without an error
    static func attError(_ error: Error?) -> Int32 {
        guard let error = error as NSError? else { return 0 }
        if error.domain == CBATTErrorDomain, (1...0xff).contains(error.code) { return Int32(error.code) }
        return 0x0e
    }

    /// A descriptor's value as bytes: Data as it is, a String as UTF-8, a
    /// number as 16 bits little-endian (the CCCD's, Extended Properties'),
    /// anything else none
    static func descriptorValue(_ value: Any?) -> Data {
        switch value {
        case let d as Data: return d
        case let s as String: return Data(s.utf8)
        case let n as NSNumber:
            let v = n.uint16Value
            return Data([UInt8(v & 0xff), UInt8(v >> 8)])
        default: return Data()
        }
    }
}

/// A peripheral's database in the runtime's order (van_vm_bt_attribute):
/// each service, its includes (of services in the list), then each
/// characteristic followed by its descriptors; ids from 1, the services'
/// first (so an include names its service), unique
enum GuestGattDatabase {
    struct Characteristic: Sendable {
        var uuid: Data
        var properties: UInt32
        var descriptors: [Data]
    }

    struct Service: Sendable {
        var uuid: Data
        var primary: Bool
        /// The indices of the services it includes
        var includes: [Int]
        var characteristics: [Characteristic]
    }

    struct Layout: Sendable {
        var attributes: [GuestGattAttribute]
        /// The id of each characteristic, by service and characteristic index
        var characteristicIds: [[UInt32]]
        /// ... of each descriptor
        var descriptorIds: [[[UInt32]]]
    }

    static func layout(_ services: [Service]) -> Layout {
        var out = Layout(attributes: [], characteristicIds: [], descriptorIds: [])
        var next = UInt32(services.count) + 1
        for (i, s) in services.enumerated() {
            out.attributes.append(GuestGattAttribute(kind: s.primary ? .primaryService : .secondaryService,
                                                     id: UInt32(i) + 1, uuid: s.uuid))
            for inc in s.includes where services.indices.contains(inc) && inc != i {
                out.attributes.append(GuestGattAttribute(kind: .include, id: 0, uuid: Data(), include: UInt32(inc) + 1))
            }
            var chars: [UInt32] = []
            var descs: [[UInt32]] = []
            for c in s.characteristics {
                let id = next
                next += 1
                chars.append(id)
                out.attributes.append(GuestGattAttribute(kind: .characteristic, id: id, uuid: c.uuid,
                                                         properties: c.properties))
                var d: [UInt32] = []
                for u in c.descriptors {
                    d.append(next)
                    out.attributes.append(GuestGattAttribute(kind: .descriptor, id: next, uuid: u))
                    next += 1
                }
                descs.append(d)
            }
            out.characteristicIds.append(chars)
            out.descriptorIds.append(descs)
        }
        return out
    }
}

final class BluetoothBridge: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate, @unchecked Sendable {
    /// The longest a connected peripheral's database may take to read
    static let discoveryLimit: TimeInterval = 20
    /// Writes without a response waiting for the peripheral, at most
    static let writeQueueLimit = 64
    /// A cancel unanswered this long is settled by the peripheral's state
    /// (disconnected), else after cancelChecks such waits regardless
    /// (GuestBluetoothConnections.overdue)
    static let cancelLimit: TimeInterval = 10
    static let cancelChecks = 3

    private let output: GuestSinkBox
    private let queue = DispatchQueue(label: "VirtualAndroidNext.bluetooth")
    // ---- on queue ----
    private var central: CBCentralManager?
    private var allowed = false
    private var scanWanted = false
    private var scanning = false
    private var connections = GuestBluetoothConnections()
    private var ids: [UUID: UInt64] = [:]
    private var identifiers: [UInt64: UUID] = [:]
    private var recent = GuestBluetoothRecent<CBPeripheral>()
    private var nextId: UInt64 = 1
    private var links: [UInt64: Link] = [:]
    private var permissionWaiters: [CheckedContinuation<GuestPermission, Never>] = []
    private var discoveries = 0
    private var counts = (advertisements: 0, connects: 0, connected: 0, requests: 0, notifications: 0)

    /// A peripheral the guest wants connected: its attempt, then its link
    private final class Link {
        let id: UInt64
        let peripheral: CBPeripheral
        var connected = false
        var discovering = false
        var reported = false
        var pending = 0
        var generation = 0
        var characteristics: [UInt32: CBCharacteristic] = [:]
        var descriptors: [UInt32: CBDescriptor] = [:]
        var characteristicIds: [ObjectIdentifier: UInt32] = [:]
        /// The services whose includes and characteristics were asked for
        var explored: Set<ObjectIdentifier> = []
        // the requests waiting for Core Bluetooth's answer, by object
        var reads: [ObjectIdentifier: [UInt64]] = [:]
        var writes: [ObjectIdentifier: [UInt64]] = [:]
        var notifies: [ObjectIdentifier: [UInt64]] = [:]
        var unanswered: [(CBCharacteristic, Data)] = []

        init(id: UInt64, peripheral: CBPeripheral) {
            self.id = id
            self.peripheral = peripheral
        }
    }

    init(output: GuestSinkBox) {
        self.output = output
        super.init()
    }

    /// Bluetooth LE here (none in the Simulator)
    static var available: Bool {
#if targetEnvironment(simulator)
        false
#else
        true
#endif
    }

    /// The Bluetooth permission now
    static var permission: GuestPermission {
        switch CBManager.authorization {
        case .allowedAlways: .granted
        case .notDetermined: .undecided
        default: .denied
        }
    }

    /// Asks iOS (a manager made now shows its prompt) and waits for the
    /// answer, up to `seconds`
    func requestPermission(seconds: Double) async -> GuestPermission {
        let answer = await awaitBounded(seconds: seconds) { [self] in
            await withCheckedContinuation { (k: CheckedContinuation<GuestPermission, Never>) in
                queue.async { [self] in
                    if let central, central.state != .unknown, central.state != .resetting {
                        k.resume(returning: Self.permission)
                        return
                    }
                    permissionWaiters.append(k)
                    makeCentral()
                }
            }
        }
        return answer ?? Self.permission
    }

    /// The plan of the next start: Bluetooth on (the manager made) or not
    func setAllowed(_ on: Bool) {
        queue.async { [self] in
            allowed = on
            if on { makeCentral() }
            apply()
        }
    }

    /// A run ended: everything the guest turned on is off, nothing pushed
    func stopAll() {
        queue.async { [self] in
            scanWanted = false
            cancelAll()
            apply()
        }
    }

    /// One line for the session log
    var status: String {
        queue.sync {
            "bluetooth \(allowed ? "on" : "off"): scan \(scanning ? "on" : "off"), \(ids.count) peripherals seen "
                + "(\(recent.count) held), "
                + "\(links.count) linked; \(counts.advertisements) advertisements, \(counts.connects) connects "
                + "(\(counts.connected) connected), \(counts.requests) GATT requests, \(counts.notifications) notifications"
        }
    }

    // ---- the guest's calls (the runtime's device models' event loop: record and hop) ----

    func guestScan(on: Bool, active: Bool) {
        queue.async { [self] in
            scanWanted = on
            apply()
        }
    }

    func guestConnect(_ peripheral: UInt64, on: Bool) {
        queue.async { [self] in
            if on {
                guard allowed, let p = held(peripheral) else {
                    sink?.bluetoothDisconnected(peripheral, reason: .failed)
                    return
                }
                counts.connects += 1
                if links[peripheral] == nil { links[peripheral] = Link(id: peripheral, peripheral: p) }
                act(peripheral, p, connections.want(peripheral, true))
            } else {
                let p = links.removeValue(forKey: peripheral)?.peripheral ?? recent[peripheral]
                let action = connections.want(peripheral, false)
                if let p { act(peripheral, p, action) }
            }
        }
    }

    func guestGatt(peripheral: UInt64, request: UInt64, op: UInt32, attribute: UInt32, value: Data) {
        queue.async { [self] in
            counts.requests += 1
            guard let link = links[peripheral], link.connected, link.reported else {
                if op != 2 { sink?.bluetoothResult(peripheral, request: request, attError: 0x0e, value: Data()) }
                return
            }
            let p = link.peripheral
            let c = link.characteristics[attribute]
            let d = link.descriptors[attribute]
            switch (op, c, d) {
            case (0, let c?, _):
                link.reads[ObjectIdentifier(c), default: []].append(request)
                p.readValue(for: c)
            case (0, _, let d?):
                link.reads[ObjectIdentifier(d), default: []].append(request)
                p.readValue(for: d)
            case (1, let c?, _):
                link.writes[ObjectIdentifier(c), default: []].append(request)
                p.writeValue(value, for: c, type: .withResponse)
            case (1, _, let d?):
                link.writes[ObjectIdentifier(d), default: []].append(request)
                p.writeValue(value, for: d)
            case (2, let c?, _):
                if p.canSendWriteWithoutResponse, link.unanswered.isEmpty {
                    p.writeValue(value, for: c, type: .withoutResponse)
                } else {
                    if link.unanswered.count >= Self.writeQueueLimit { link.unanswered.removeFirst() }
                    link.unanswered.append((c, value))
                }
            case (3, let c?, _), (4, let c?, _):
                link.notifies[ObjectIdentifier(c), default: []].append(request)
                p.setNotifyValue(op == 3, for: c)
            default:
                if op != 2 { sink?.bluetoothResult(peripheral, request: request, attError: 0x0e, value: Data()) }
            }
        }
    }

    // ---- on queue ----

    private var sink: (any GuestBluetoothSink)? { output.sink as? any GuestBluetoothSink }

    private func makeCentral() {
        guard central == nil else { return }
        central = CBCentralManager(delegate: self, queue: queue, options: [CBCentralManagerOptionShowPowerAlertKey: false])
    }

    /// The scan and the connections as the guest wants them, where the
    /// plan allows and the radio is on
    private func apply() {
        guard let central else { return }
        let on = allowed && scanWanted && central.state == .poweredOn
        if on, !scanning {
            central.scanForPeripherals(withServices: nil, options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
        } else if !on, scanning, central.state == .poweredOn {
            central.stopScan()
        }
        scanning = on
        if !allowed { cancelAll() }
    }

    /// Every attempt and link cancelled, nothing wanted
    private func cancelAll() {
        let peripherals = links.mapValues(\.peripheral)
        links.removeAll()
        for (id, action) in connections.stopAll() {
            if let p = peripherals[id] ?? recent[id] { act(id, p, action) }
        }
    }

    /// What Core Bluetooth is asked now (GuestBluetoothConnections): a
    /// cancel of a peripheral already disconnected gets no answer (settled
    /// at once); another is checked after cancelLimit
    private func act(_ id: UInt64, _ p: CBPeripheral, _ action: GuestBluetoothConnections.Action?) {
        guard let action, let central, central.state == .poweredOn else { return }
        switch action {
        case .connect:
            central.connect(p, options: nil)
        case .cancel(let number):
            if p.state == .disconnected {
                act(id, p, connections.overdue(id, cancel: number, settled: true))
                return
            }
            central.cancelPeripheralConnection(p)
            check(id, cancel: number, waits: 1)
        }
    }

    /// A cancel still unanswered after `waits` cancelLimits: settled once
    /// the peripheral is disconnected, or after cancelChecks
    private func check(_ id: UInt64, cancel number: Int, waits: Int) {
        queue.asyncAfter(deadline: .now() + Self.cancelLimit) { [self] in
            guard connections.asked[id] == .cancel(number) else { return }
            // held while asked (inUse)
            let p = links[id]?.peripheral ?? recent[id]
            let settled = waits >= Self.cancelChecks || p.map { $0.state == .disconnected } ?? true
            guard settled else { return check(id, cancel: number, waits: waits + 1) }
            let action = connections.overdue(id, cancel: number, settled: true)
            if let p { act(id, p, action) }
        }
    }

    private func id(of p: CBPeripheral) -> UInt64 {
        if let id = ids[p.identifier] { return id }
        let id = nextId
        nextId += 1
        ids[p.identifier] = id
        identifiers[id] = p.identifier
        return id
    }

    private func inUse(_ id: UInt64) -> Bool {
        links[id] != nil || connections.wanted.contains(id) || connections.asked[id] != nil
    }

    /// The peripheral of an id: held, else retrieved by its identifier (one
    /// let go)
    private func held(_ id: UInt64) -> CBPeripheral? {
        if let p = recent[id] { return p }
        guard let central, central.state == .poweredOn, let identifier = identifiers[id],
              let p = central.retrievePeripherals(withIdentifiers: [identifier]).first else { return nil }
        recent.saw(id, p, at: ProcessInfo.processInfo.systemUptime, inUse: inUse)
        return p
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        if central.state != .unknown, central.state != .resetting {
            let waiters = permissionWaiters
            permissionWaiters.removeAll()
            for k in waiters { k.resume(returning: Self.permission) }
        }
        if central.state == .poweredOn {
            scanning = false
            apply()
            for id in connections.power(true) {
                if let p = links[id]?.peripheral { act(id, p, .connect) }
            }
        } else {
            scanning = false
            // the radio went off (or was refused): every link and attempt ends
            for id in connections.power(false) {
                let link = links.removeValue(forKey: id)
                sink?.bluetoothDisconnected(id, reason: link?.reported == true ? .timeout : .failed)
            }
            links.removeAll()
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        guard allowed, scanning else { return }
        let id = id(of: peripheral)
        recent.saw(id, peripheral, at: ProcessInfo.processInfo.systemUptime, inUse: inUse)
        counts.advertisements += 1
        sink?.bluetoothAdvertisement(GuestBluetoothAdvertisement.from(advertisementData, peripheral: id,
                                                                      rssi: RSSI.intValue,
                                                                      fallbackName: peripheral.name))
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        let id = id(of: peripheral)
        let answer = connections.didConnect(id)
        act(id, peripheral, answer.then)
        guard answer.link else { return }
        guard let link = links[id] else {
            act(id, peripheral, connections.drop(id))
            return
        }
        link.connected = true
        peripheral.delegate = self
        discover(link)
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: (any Error)?) {
        ended(peripheral) { _ in .failed }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral,
                        error: (any Error)?) {
        ended(peripheral) { link in link?.reported == true ? GuestBluetoothReason.ofDisconnect(error) : .failed }
    }

    /// Core Bluetooth ended an attempt or a link: the guest's (pushed), or
    /// one it cancelled (then the connect it asked meanwhile)
    private func ended(_ peripheral: CBPeripheral, reason: (Link?) -> GuestBluetoothReason) {
        let id = id(of: peripheral)
        let answer = connections.didEnd(id)
        if answer.ended {
            let link = links.removeValue(forKey: id)
            sink?.bluetoothDisconnected(id, reason: reason(link))
        }
        act(id, peripheral, answer.then)
    }

    // ---- the database ----

    private func discover(_ link: Link) {
        discoveries += 1
        link.discovering = true
        link.generation = discoveries
        link.pending = 1
        link.explored.removeAll()
        link.peripheral.discoverServices(nil)
        let id = link.id, generation = link.generation
        queue.asyncAfter(deadline: .now() + Self.discoveryLimit) { [self] in
            guard let l = links[id], l.discovering, l.generation == generation else { return }
            // too slow: the attempt failed (or the change is not reported)
            drop(l, reason: l.reported ? .remote : .failed)
        }
    }

    /// The bridge ends the guest's attempt or link itself
    private func drop(_ link: Link, reason: GuestBluetoothReason) {
        links.removeValue(forKey: link.id)
        act(link.id, link.peripheral, connections.drop(link.id))
        sink?.bluetoothDisconnected(link.id, reason: reason)
    }

    /// The services of the link's database: the primary ones, then the
    /// secondary ones their includes name (GuestGattServices)
    private func services(of link: Link) -> [GuestGattServices.Entry<CBService>] {
        GuestGattServices.gather(link.peripheral.services ?? [], uuid: { $0.uuid.data },
                                 includes: { $0.includedServices ?? [] })
    }

    /// Each service not explored yet: its includes and characteristics asked for
    private func explore(_ link: Link) {
        for entry in services(of: link) where link.explored.insert(ObjectIdentifier(entry.service)).inserted {
            link.pending += 2
            link.peripheral.discoverIncludedServices(nil, for: entry.service)
            link.peripheral.discoverCharacteristics(nil, for: entry.service)
        }
    }

    private func link(of peripheral: CBPeripheral) -> Link? { ids[peripheral.identifier].flatMap { links[$0] } }

    private func discovered(_ link: Link) {
        link.pending -= 1
        guard link.pending <= 0, link.discovering else { return }
        link.discovering = false
        let entries = services(of: link)
        let services = entries.map(\.service)
        let model = entries.map { e in
            GuestGattDatabase.Service(
                uuid: e.service.uuid.data, primary: e.primary, includes: e.includes,
                characteristics: (e.service.characteristics ?? []).map { c in
                    GuestGattDatabase.Characteristic(uuid: c.uuid.data, properties: UInt32(c.properties.rawValue),
                                                     descriptors: (c.descriptors ?? []).map(\.uuid.data))
                })
        }
        let layout = GuestGattDatabase.layout(model)
        link.characteristics.removeAll()
        link.descriptors.removeAll()
        link.characteristicIds.removeAll()
        for (si, s) in services.enumerated() {
            for (ci, c) in (s.characteristics ?? []).enumerated() {
                let cid = layout.characteristicIds[si][ci]
                link.characteristics[cid] = c
                link.characteristicIds[ObjectIdentifier(c)] = cid
                for (di, d) in (c.descriptors ?? []).enumerated() { link.descriptors[layout.descriptorIds[si][ci][di]] = d }
            }
        }
        let mtu = UInt32(min(max(link.peripheral.maximumWriteValueLength(for: .withoutResponse) + 3, 23), 517))
        if !link.reported { counts.connected += 1 }
        link.reported = true
        sink?.bluetoothConnected(link.id, database: layout.attributes, mtu: mtu)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: (any Error)?) {
        guard let link = link(of: peripheral), link.discovering else { return }
        if error != nil, !link.reported {
            drop(link, reason: .failed)
            return
        }
        explore(link)
        discovered(link)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverIncludedServicesFor service: CBService,
                    error: (any Error)?) {
        guard let link = link(of: peripheral), link.discovering else { return }
        explore(link)  // a secondary service it names
        discovered(link)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService,
                    error: (any Error)?) {
        guard let link = link(of: peripheral), link.discovering else { return }
        for c in service.characteristics ?? [] {
            link.pending += 1
            peripheral.discoverDescriptors(for: c)
        }
        discovered(link)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverDescriptorsFor characteristic: CBCharacteristic,
                    error: (any Error)?) {
        guard let link = link(of: peripheral), link.discovering else { return }
        discovered(link)
    }

    func peripheral(_ peripheral: CBPeripheral, didModifyServices invalidatedServices: [CBService]) {
        // read again, then pushed again (the runtime: a database change)
        guard let link = link(of: peripheral), link.connected else { return }
        discover(link)
    }

    // ---- GATT results ----

    private func answer(_ link: Link, _ table: ReferenceWritableKeyPath<Link, [ObjectIdentifier: [UInt64]]>,
                        _ object: AnyObject, _ error: Error?, _ value: Data = Data()) -> Bool {
        let key = ObjectIdentifier(object)
        guard var waiting = link[keyPath: table][key], !waiting.isEmpty else { return false }
        let request = waiting.removeFirst()
        link[keyPath: table][key] = waiting.isEmpty ? nil : waiting
        sink?.bluetoothResult(link.id, request: request, attError: GuestBluetoothErrors.attError(error),
                              value: error == nil ? value : Data())
        return true
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic,
                    error: (any Error)?) {
        guard let link = link(of: peripheral) else { return }
        if answer(link, \.reads, characteristic, error, characteristic.value ?? Data()) { return }
        // no read waits: a notification or an indication
        guard error == nil, let id = link.characteristicIds[ObjectIdentifier(characteristic)] else { return }
        counts.notifications += 1
        sink?.bluetoothNotification(link.id, attribute: id, value: characteristic.value ?? Data())
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor descriptor: CBDescriptor, error: (any Error)?) {
        guard let link = link(of: peripheral) else { return }
        _ = answer(link, \.reads, descriptor, error, GuestBluetoothErrors.descriptorValue(descriptor.value))
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic,
                    error: (any Error)?) {
        guard let link = link(of: peripheral) else { return }
        _ = answer(link, \.writes, characteristic, error)
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor descriptor: CBDescriptor, error: (any Error)?) {
        guard let link = link(of: peripheral) else { return }
        _ = answer(link, \.writes, descriptor, error)
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic,
                    error: (any Error)?) {
        guard let link = link(of: peripheral) else { return }
        _ = answer(link, \.notifies, characteristic, error)
    }

    func peripheralIsReady(toSendWriteWithoutResponse peripheral: CBPeripheral) {
        guard let link = link(of: peripheral) else { return }
        while !link.unanswered.isEmpty, peripheral.canSendWriteWithoutResponse {
            let (c, v) = link.unanswered.removeFirst()
            peripheral.writeValue(v, for: c, type: .withoutResponse)
        }
    }
}
