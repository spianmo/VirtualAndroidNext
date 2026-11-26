// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth LE bridge's bookkeeping (BluetoothBridge.swift; README.md,
// Host bridges: Bluetooth), pure so that the model tests drive it without
// a central manager: the guest's connections matched with Core
// Bluetooth's answers, the services of a peripheral's database with the
// secondary ones its includes name, and the peripherals the bridge holds.
import Foundation

/// The guest's connections as Core Bluetooth makes them: what the guest
/// wants of each peripheral (van_vm_host.bluetooth_connect) and what Core
/// Bluetooth was last asked of it, so that each answer is matched with
/// what it answers. A connect is answered by didConnect or
/// didFailToConnect, a cancel (cancelPeripheralConnection, of an attempt
/// or a link) by didDisconnect or didFailToConnect. The answer to a cancel
/// ends nothing the guest asked after it; a connect the guest asks while a
/// cancel is unanswered (the peripheral may still be disconnecting) is made
/// once that is answered. A cancel no answer follows (of a peripheral
/// already disconnected) or none came for a while is settled by the
/// bridge (`overdue`).
struct GuestBluetoothConnections: Sendable {
    /// What Core Bluetooth was last asked of a peripheral
    enum Asked: Equatable, Sendable {
        case connect
        /// answered by didConnect
        case connected
        /// a cancel, by its number
        case cancel(Int)
    }

    /// What to ask of Core Bluetooth now
    enum Action: Equatable, Sendable {
        case connect
        /// cancelPeripheralConnection, by its number (its overdue check's)
        case cancel(Int)
    }

    private(set) var wanted: Set<UInt64> = []
    private(set) var asked: [UInt64: Asked] = [:]
    /// The radio on (poweredOn): connects are made only then
    private(set) var powered = false
    private var cancels = 0

    /// The guest wants a connection to the peripheral (on) or no longer
    mutating func want(_ id: UInt64, _ on: Bool) -> Action? {
        if on {
            wanted.insert(id)
            return next(id)
        }
        wanted.remove(id)
        return cancel(id)
    }

    /// The bridge ends the guest's attempt or link itself (its database not
    /// read): no longer wanted, cancelled
    mutating func drop(_ id: UInt64) -> Action? {
        wanted.remove(id)
        return cancel(id)
    }

    /// didConnect: `link` when it answers the guest's connect; `then` a
    /// cancel when nothing asked for it (after a cancel: that cancel's
    /// answer follows)
    mutating func didConnect(_ id: UInt64) -> (link: Bool, then: Action?) {
        switch asked[id] {
        case .connect?:
            asked[id] = .connected
            return (true, nil)
        case nil:
            return (false, cancel(id, force: true))
        case .connected?, .cancel?:
            return (false, nil)
        }
    }

    /// didDisconnect or didFailToConnect: `ended` when it ends the guest's
    /// attempt or link (no longer wanted then); `then` the connect the
    /// guest asked while it was cancelled
    mutating func didEnd(_ id: UInt64) -> (ended: Bool, then: Action?) {
        switch asked.removeValue(forKey: id) {
        case .connect?, .connected?:
            wanted.remove(id)
            return (true, nil)
        case .cancel?:
            return (false, next(id))
        case nil:
            return (false, nil)
        }
    }

    /// A cancel settled without its answer (`settled`; else it still
    /// waits): over, and the connect the guest asked meanwhile
    mutating func overdue(_ id: UInt64, cancel number: Int, settled: Bool) -> Action? {
        guard settled, asked[id] == .cancel(number) else { return nil }
        asked[id] = nil
        return next(id)
    }

    /// The radio on: the peripherals to connect now; off (Core Bluetooth
    /// answers nothing it was asked): those whose attempt or link ended,
    /// nothing wanted or asked any more
    mutating func power(_ on: Bool) -> [UInt64] {
        powered = on
        if on {
            var connects: [UInt64] = []
            for id in wanted.sorted() where next(id) != nil { connects.append(id) }
            return connects
        }
        let ended = wanted.sorted()
        wanted.removeAll()
        asked.removeAll()
        return ended
    }

    /// The run ended: nothing wanted; the cancels to make
    mutating func stopAll() -> [(id: UInt64, action: Action)] {
        wanted.removeAll()
        var cancels: [(id: UInt64, action: Action)] = []
        for id in asked.keys.sorted() {
            if let a = cancel(id) { cancels.append((id, a)) }
        }
        return cancels
    }

    private mutating func next(_ id: UInt64) -> Action? {
        guard powered, wanted.contains(id), asked[id] == nil else { return nil }
        asked[id] = .connect
        return .connect
    }

    private mutating func cancel(_ id: UInt64, force: Bool = false) -> Action? {
        switch asked[id] {
        case .connect?, .connected?:
            break
        case .cancel?, nil:
            guard force else { return nil }
        }
        cancels += 1
        asked[id] = .cancel(cancels)
        return .cancel(cancels)
    }
}

/// The services of a peripheral's database in the bridge's order
/// (GuestGattDatabase.layout): the primary ones Core Bluetooth discovered
/// (discoverServices finds only those), then each included service that is
/// none of them, a secondary service, in the order first included; an
/// include names a listed service by object, else the first primary one of
/// its UUID (Core Bluetooth may give an included primary service an object
/// of its own); an include of the GAP or GATT service (Core Bluetooth hides
/// them, the runtime stands for them) is left out. At most `limit`
/// services in all.
enum GuestGattServices {
    struct Entry<Service: AnyObject> {
        var service: Service
        var primary: Bool
        /// The indices of the services it includes
        var includes: [Int]
    }

    static let limit = 512
    static let hidden: Set<Data> = [Data([0x18, 0x00]), Data([0x18, 0x01])]

    static func gather<Service: AnyObject>(_ primaries: [Service], uuid: (Service) -> Data,
                                           includes: (Service) -> [Service]) -> [Entry<Service>] {
        var out: [Entry<Service>] = []
        var index: [ObjectIdentifier: Int] = [:]
        for s in primaries.prefix(limit) where index[ObjectIdentifier(s)] == nil {
            index[ObjectIdentifier(s)] = out.count
            out.append(Entry(service: s, primary: true, includes: []))
        }
        let primaryCount = out.count
        var i = 0
        while i < out.count {
            var named: [Int] = []
            for inc in includes(out[i].service) {
                if let at = index[ObjectIdentifier(inc)] {
                    named.append(at)
                    continue
                }
                let u = uuid(inc)
                if hidden.contains(u) { continue }
                if let at = out.prefix(primaryCount).firstIndex(where: { uuid($0.service) == u }) {
                    index[ObjectIdentifier(inc)] = at
                    named.append(at)
                    continue
                }
                guard out.count < limit else { continue }
                index[ObjectIdentifier(inc)] = out.count
                named.append(out.count)
                out.append(Entry(service: inc, primary: false, includes: []))
            }
            out[i].includes = named
            i += 1
        }
        return out
    }
}

/// The Core Bluetooth peripherals the bridge holds, by id: each one seen in
/// the last `keep` seconds or still in use (linked, wanted or asked); the
/// others are let go, looked for at most once every `every` seconds. Their
/// ids stay (BluetoothBridge's identifiers): one seen again, or retrieved
/// by its identifier for a connect, is the same peripheral to the guest.
struct GuestBluetoothRecent<Object> {
    static var keep: TimeInterval { 300 }
    static var every: TimeInterval { 30 }

    private(set) var objects: [UInt64: Object] = [:]
    private var seen: [UInt64: TimeInterval] = [:]
    private var swept: TimeInterval?

    subscript(id: UInt64) -> Object? { objects[id] }
    var count: Int { objects.count }

    /// Seen (or retrieved) at `now` (a monotonic clock's seconds); then,
    /// at most once every `every`, those not seen in `keep` and not in use
    /// are let go
    mutating func saw(_ id: UInt64, _ object: Object, at now: TimeInterval, inUse: (UInt64) -> Bool) {
        objects[id] = object
        seen[id] = now
        if let swept, now - swept < Self.every { return }
        swept = now
        for (old, t) in seen where now - t > Self.keep && !inUse(old) {
            objects[old] = nil
            seen[old] = nil
        }
    }
}
