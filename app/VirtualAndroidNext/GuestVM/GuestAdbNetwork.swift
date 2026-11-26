// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network (README.md, Guest screen: the settings sheet's
// Developer section): the runtime's listener (van/vm.h,
// van_vm_adb_network_*; runtime/README.md, adb on the network) driven for
// the running guest. It listens on this device's Wi-Fi address (en0's
// IPv4) while the device's switch is on (AdbNetworkSettings, off by
// default), Android runs and the app is in the foreground (iOS suspends a
// background app, so it could not serve there: it stops, which disconnects
// every computer, and starts again on the return while the switch stays
// on); a new Wi-Fi address starts it again there. A computer the listener
// does not trust is a question (`request`, the approval prompt, answered
// by its id); a computer allowed always is remembered (`onRemember`, at
// most AdbNetworkSettings.maxComputers) once it proved its key, and the
// device's remembered computers are the listener's trusted keys (a change
// the runtime refuses stops the listener). The computers in
// (`connections`, each can be disconnected), the latest one that came in
// (`arrival`, the guest screen's banner) and an address refused for a
// minute after a Deny or no answer (`refusal`) are published. The
// listener is an AdbListening: libvan_vm's (VanAdbListener) in the app and
// the viewer, a test's in the model tests; without VanVM nothing listens.
import Foundation
import Network
#if canImport(VanVM)
import VanVM
#endif

/// A computer allowed always: its adb key (adbkey.pub's first word), its
/// name as it gave it ("user@host") and the key's fingerprint as Android
/// shows it (MD5)
struct AdbComputer: Codable, Equatable, Sendable, Identifiable {
    var key: String
    var name: String
    var fingerprint: String
    var added: Date

    var id: String { key }
}

/// One device's ADB over the network: off by default; the computers allowed
/// always, which the listener trusts
struct AdbNetworkSettings: Codable, Equatable, Sendable {
    /// The most computers remembered: the runtime's trusted keys at most
    /// (VAN_VM_ADB_NETWORK_MAX_TRUSTED)
    static let maxComputers = 64

    var enabled = false
    var computers: [AdbComputer] = []

    init(enabled: Bool = false, computers: [AdbComputer] = []) {
        self.enabled = enabled
        self.computers = Self.capped(computers)
    }

    /// Lenient: a value of the wrong type is its default, a broken computer
    /// is dropped alone; past maxComputers the newest are kept
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        enabled = (try? c.decodeIfPresent(Bool.self, forKey: .enabled)) ?? false
        let entries = (try? c.decodeIfPresent([Lenient<AdbComputer>].self, forKey: .computers)) ?? []
        computers = Self.capped(entries.compactMap(\.value))
    }

    /// The keys the listener trusts
    var trustedKeys: [String] { computers.map(\.key) }

    /// Remembers a computer (its key's entry replaced, else added); past
    /// maxComputers the one allowed longest ago is forgotten
    mutating func remember(_ computer: AdbComputer) {
        if let i = computers.firstIndex(where: { $0.key == computer.key }) {
            computers[i] = computer
        } else {
            computers.append(computer)
            computers = Self.capped(computers)
        }
    }

    /// Forgets a computer by its key; true when it was remembered
    @discardableResult
    mutating func forget(key: String) -> Bool {
        let before = computers.count
        computers.removeAll { $0.key == key }
        return computers.count != before
    }

    /// The newest maxComputers (by `added`), in their order
    private static func capped(_ list: [AdbComputer]) -> [AdbComputer] {
        guard list.count > maxComputers else { return list }
        let oldest = list.indices.sorted { (list[$0].added, $0) < (list[$1].added, $1) }
            .prefix(list.count - maxComputers)
        let drop = Set(oldest)
        return list.indices.filter { !drop.contains($0) }.map { list[$0] }
    }
}

/// A value decoded when it can be, nil otherwise
private struct Lenient<T: Decodable>: Decodable {
    let value: T?
    init(from decoder: Decoder) throws {
        value = try? T(from: decoder)
    }
}

/// Why the listener does not listen (the runtime's VAN_VM_ADB_NETWORK_E_*;
/// its own words go to the session log)
enum AdbListenFailure: Equatable, Sendable {
    /// every port of 5555-5585 is taken
    case ports
    /// the Wi-Fi's address is not this device's (any more)
    case address
    /// the remembered computers are more than the listener takes
    case tooManyComputers
    case other
}

/// What the Developer section's status line says
enum AdbNetworkStatus: Equatable, Sendable {
    /// the switch is off
    case off
    /// on, but this device has no Wi-Fi address (hotspot: only Personal
    /// Hotspot's network is up, which it does not listen on)
    case notOnWiFi(hotspot: Bool)
    /// on: waiting for Android to run (or for the app's return)
    case waiting
    /// listening: computers connect to address:port; `connected` are in
    case listening(address: String, port: Int, connected: Int)
    /// the listener could not start
    case failed(AdbListenFailure)

    /// The decision: the switch, the listener's error or address, else the
    /// Wi-Fi's address (none: not on Wi-Fi; one: waiting)
    static func make(enabled: Bool, wifiAddress: String?, hotspot: Bool = false,
                     listening: (address: String, port: Int)?, connected: Int,
                     error: AdbListenFailure?) -> AdbNetworkStatus {
        guard enabled else { return .off }
        if let error { return .failed(error) }
        if let listening { return .listening(address: listening.address, port: listening.port, connected: connected) }
        return wifiAddress == nil ? .notOnWiFi(hotspot: hotspot) : .waiting
    }
}

enum AdbNetworkAddress {
    /// The command a computer runs
    static func command(address: String, port: Int) -> String {
        "adb connect \(address):\(port)"
    }

    /// The Wi-Fi's IPv4 address among a device's interfaces: en0's, but
    /// not a link-local (169.254/16), loopback or unset one
    static func wifiIPv4(_ interfaces: [(name: String, address: String)]) -> String? {
        interfaces.first { $0.name == "en0" && usable($0.address) }?.address
    }

    /// Personal Hotspot's network is up: a bridge interface (iOS's
    /// bridge100) with a usable IPv4
    static func hotspot(_ interfaces: [(name: String, address: String)]) -> Bool {
        interfaces.contains { $0.name.hasPrefix("bridge") && usable($0.address) }
    }

    private static func usable(_ address: String) -> Bool {
        let parts = address.split(separator: ".", omittingEmptySubsequences: false).map { Int($0) }
        guard parts.count == 4, parts.allSatisfy({ $0.map { (0...255).contains($0) } ?? false }) else { return false }
        let p = parts.compactMap { $0 }
        if p[0] == 169 && p[1] == 254 { return false }
        return p[0] != 0 && p[0] != 127
    }

    /// This device's IPv4 addresses by interface (getifaddrs)
    static func interfaces() -> [(name: String, address: String)] {
        var list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0, let first = list else { return [] }
        defer { freeifaddrs(list) }
        var out: [(name: String, address: String)] = []
        var cursor: UnsafeMutablePointer<ifaddrs>? = first
        while let i = cursor {
            cursor = i.pointee.ifa_next
            guard let sa = i.pointee.ifa_addr, sa.pointee.sa_family == UInt8(AF_INET) else { continue }
            var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            guard getnameinfo(sa, socklen_t(sa.pointee.sa_len), &host, socklen_t(host.count), nil, 0,
                              NI_NUMERICHOST) == 0 else { continue }
            let address = String(decoding: host.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
            out.append((String(cString: i.pointee.ifa_name), address))
        }
        return out
    }

    /// The address of a "<IPv4>:<port>"
    static func host(of peer: String) -> String {
        peer.split(separator: ":").first.map(String.init) ?? peer
    }
}

/// A key's fingerprint for reading: "AB:CD:..." of 16 bytes as two lines
/// of 8, broken after a colon
enum AdbFingerprint {
    static func lines(_ fingerprint: String) -> String {
        let bytes = fingerprint.split(separator: ":")
        guard bytes.count > 8 else { return fingerprint }
        return bytes.prefix(8).joined(separator: ":") + ":\n" + bytes.dropFirst(8).joined(separator: ":")
    }
}

/// A computer's question: allow its key?
struct AdbKeyRequest: Identifiable, Equatable, Sendable {
    let id: UInt64
    /// base64, as adbkey.pub's first word
    let key: String
    /// "user@host" as the computer gave it (may be empty)
    let name: String
    /// MD5, as Android's prompt shows it
    let fingerprint: String
    /// "<IPv4>:<port>"
    let peer: String

    /// The computer's address without its port
    var address: String { AdbNetworkAddress.host(of: peer) }
}

/// A computer that is in (relayed to Android's adbd)
struct AdbConnection: Identifiable, Equatable, Sendable {
    enum Entry: Equatable, Sendable {
        /// a remembered computer's key
        case trustedKey
        /// allowed for this connection
        case allowedOnce
        /// allowed always with this connection
        case allowedAlways
    }

    let id: UInt64
    /// "<IPv4>:<port>"
    let peer: String
    let fingerprint: String
    /// "user@host" as it asked with it; empty for a remembered computer's key
    let comment: String
    let entry: Entry

    var address: String { AdbNetworkAddress.host(of: peer) }
}

/// A computer that just came in (the guest screen's banner)
struct AdbArrival: Identifiable, Equatable, Sendable {
    let id: UInt64
    /// its name, or "" when it has none
    let name: String
    let address: String
}

/// An address the listener refuses for a while: after the user's Deny, or
/// a question left without an answer
struct AdbRefusal: Equatable, Sendable {
    let address: String
    let unanswered: Bool
    let until: Date
}

/// The user's answer (van_vm_adb_answer)
enum AdbAnswer: Sendable {
    case deny, allowOnce, allowAlways
}

/// How a question ended (van_vm_adb_request_end)
enum AdbRequestEnd: Int32, Sendable {
    case connected = 0, denied = 1, gone = 2, expired = 3
}

/// The listener's state: where it listens, and the computers in
struct AdbListenerInfo: Equatable, Sendable {
    var address: String
    var port: Int
    var connections: [AdbConnection]
}

/// A start or a change of the trusted keys the runtime refused
struct AdbListenError: Error, Equatable, Sendable {
    let failure: AdbListenFailure
    /// the runtime's words (the session log)
    let reason: String
}

/// The runtime's listener as GuestAdbNetwork drives it: its events come to
/// `events.owner` on the main actor
@MainActor
protocol AdbListening: AnyObject {
    func start(address: String, trustedKeys: [String], thisHost: Bool, events: AdbNetworkBox) -> AdbListenError?
    func stop()
    /// false: not the question in progress
    func answer(_ id: UInt64, _ answer: AdbAnswer) -> Bool
    func setTrusted(_ keys: [String]) -> AdbListenError?
    /// nil while it does not listen
    func info() -> AdbListenerInfo?
    func disconnect(_ id: UInt64) -> Bool
}

/// What the C callbacks reach (on the listener's thread, then the main queue)
final class AdbNetworkBox: @unchecked Sendable {
    weak var owner: GuestAdbNetwork?
}

@MainActor
final class GuestAdbNetwork: ObservableObject {
    /// How long the listener refuses an address after a Deny or no answer
    /// (van/vm.h: 60 s)
    static let refusalTime: TimeInterval = 60
    /// How long a computer that came in is `arrival`
    static let arrivalTime: TimeInterval = 5

    @Published private(set) var status: AdbNetworkStatus = .off
    /// The runtime's words (English) of the listener's failure in
    /// `status`, the detail line under the app's (nil without a failure)
    @Published private(set) var failureReason: String?
    /// The question shown (the approval prompt); nil when none
    @Published private(set) var request: AdbKeyRequest? {
        didSet {
            if (request == nil) != (oldValue == nil) { onQuestion?(request != nil) }
        }
    }
    /// The computers in now, in the order they came
    @Published private(set) var connections: [AdbConnection] = []
    /// The computer that came in last, for arrivalTime
    @Published private(set) var arrival: AdbArrival?
    /// An address refused after a Deny or no answer, until it may ask again
    @Published private(set) var refusal: AdbRefusal?
    /// The device's settings in use (the switch, the trusted computers)
    private(set) var settings = AdbNetworkSettings()
    /// A computer allowed always proved its key: the device remembers it
    var onRemember: ((AdbComputer) -> Void)?
    /// The listener's log lines (the session log)
    var onLog: ((String) -> Void)?
    /// A question came (true) or ended (false), `request` already set: the
    /// approval prompt is over whatever is on screen while it lasts
    var onQuestion: ((Bool) -> Void)?
    /// Computers at this host's own addresses too (Debug: -VANAdbThisHost)
    var allowThisHost = false
    /// This device's interfaces (a test's list)
    var interfaces: () -> [(name: String, address: String)] = AdbNetworkAddress.interfaces

    private var listener: AdbListening?
    private var running = false
    private var foreground = true
    private var wifi: String?
    private var hotspot = false
    private var listening: (address: String, port: Int)?
    private var error: AdbListenFailure?
    // the questions asked, by id (an expired one's address)
    private var questions: [UInt64: AdbKeyRequest] = [:]
    // answered "always", remembered once the computer proved the key
    private var always: [UInt64: AdbKeyRequest] = [:]
    private let box = AdbNetworkBox()
    private var monitor: NWPathMonitor?
    private var refusalEnd: Task<Void, Never>?
    private var arrivalEnd: Task<Void, Never>?

    init() {
        box.owner = self
    }

    /// The process's guest; nil before it is freed (its listener stops first)
    func attach(_ vm: VMHandle?) {
#if canImport(VanVM)
        attach(listener: vm.map { VanAdbListener(vm: $0) })
#else
        _ = vm
        attach(listener: nil)
#endif
    }

    /// The listener (a test's); nil: none
    func attach(listener new: AdbListening?) {
        if listener !== new { stopListening() }
        listener = new
        reconcile()
    }

    /// The running device's settings (its switch, its computers)
    func use(_ new: AdbNetworkSettings) {
        let trustedChanged = new.trustedKeys != settings.trustedKeys
        settings = new
        if trustedChanged, listening != nil { setTrusted() }
        reconcile()
    }

    /// Android runs (its boot completed)
    func setRunning(_ on: Bool) {
        guard on != running else { return }
        running = on
        reconcile()
    }

    /// The app is in the foreground (false: the background)
    func setForeground(_ on: Bool) {
        guard on != foreground else { return }
        foreground = on
        reconcile()
    }

    /// The user's answer to the question `id` (the one the prompt showed;
    /// another, or none, is left as it is)
    func answer(id: UInt64, allow: Bool, always alwaysAllow: Bool) {
        guard let r = request, r.id == id else { return }
        request = nil
        guard let listener else { return }
        let a: AdbAnswer = !allow ? .deny : alwaysAllow ? .allowAlways : .allowOnce
        if a == .allowAlways { always[r.id] = r }
        if !listener.answer(r.id, a) {
            always[r.id] = nil
            onLog?("adb network: the answer to \(r.address) came too late")
        } else if a == .deny {
            refuse(r.address, unanswered: false)
        }
    }

    /// Ends a computer's connection (one allowed always or remembered gets
    /// in again when it reconnects: Revoke forgets it)
    func disconnect(_ connection: AdbConnection) {
        _ = listener?.disconnect(connection.id)
    }

    /// A connection's name: the one it asked with, else its remembered
    /// computer's (by fingerprint), else ""
    func name(of c: AdbConnection) -> String {
        if !c.comment.isEmpty { return c.comment }
        return settings.computers.first { $0.fingerprint == c.fingerprint }?.name ?? ""
    }

    // ---- the listener's events (main actor) ----

    func listenerAsked(_ r: AdbKeyRequest) {
        guard listening != nil else { return }
        questions[r.id] = r
        request = r
    }

    func listenerEnded(_ id: UInt64, _ end: AdbRequestEnd?) {
        let asked = questions.removeValue(forKey: id)
        if request?.id == id { request = nil }
        if end == .expired, let asked { refuse(asked.address, unanswered: true) }
        guard let r = always.removeValue(forKey: id) else { return }
        if end == .connected {
            onRemember?(AdbComputer(key: r.key, name: r.name, fingerprint: r.fingerprint, added: Date()))
        }
    }

    /// Connections came or went
    func listenerChanged() {
        guard let i = listener?.info() else {
            listening = nil
            connections = []
            refreshStatus()
            return
        }
        listening = (i.address, i.port)
        let before = Set(connections.map(\.id))
        if let new = i.connections.last(where: { !before.contains($0.id) }) {
            arrival = AdbArrival(id: new.id, name: name(of: new), address: new.address)
            arrivalEnd?.cancel()
            arrivalEnd = Task { [weak self] in
                try? await Task.sleep(for: .seconds(Self.arrivalTime))
                guard !Task.isCancelled else { return }
                self?.arrival = nil
            }
        }
        if i.connections != connections { connections = i.connections }
        refreshStatus()
    }

    // ---- the listener ----

    /// Listens while wanted, on the Wi-Fi's address now
    private func reconcile() {
        watchNetwork(settings.enabled)
        if settings.enabled { readNetwork() }
        let want = settings.enabled && running && foreground && listener != nil && wifi != nil
        if !want {
            stopListening()
            // a failure belongs to its attempt: the next start tries again
            error = nil
            failureReason = nil
        } else if listening?.address != wifi {
            stopListening()
            startListening()
        }
        if !settings.enabled { clearRefusal() }
        refreshStatus()
    }

    private func refreshStatus() {
        let s = AdbNetworkStatus.make(enabled: settings.enabled, wifiAddress: wifi, hotspot: hotspot,
                                      listening: listening, connected: connections.count, error: error)
        if s != status { status = s }
    }

    private func readNetwork() {
        let list = interfaces()
        wifi = AdbNetworkAddress.wifiIPv4(list)
        hotspot = AdbNetworkAddress.hotspot(list)
    }

    /// The Wi-Fi's address followed (NWPathMonitor) while the switch is on
    private func watchNetwork(_ on: Bool) {
        if on, monitor == nil {
            let m = NWPathMonitor()
            let box = self.box
            m.pathUpdateHandler = { _ in
                DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.networkChanged() } }
            }
            m.start(queue: DispatchQueue(label: "adb network path"))
            monitor = m
        } else if !on, let m = monitor {
            m.cancel()
            monitor = nil
        }
    }

    private func networkChanged() {
        let before = (wifi, hotspot)
        readNetwork()
        guard before != (wifi, hotspot) else { return }
        if before.0 != wifi { onLog?("adb network: the Wi-Fi's address is \(wifi ?? "none") now") }
        reconcile()
    }

    private func startListening() {
        guard let listener, let address = wifi else { return }
        if let e = listener.start(address: address, trustedKeys: settings.trustedKeys, thisHost: allowThisHost,
                                  events: box) {
            error = e.failure
            failureReason = e.reason
            onLog?("adb network: \(e.reason)")
            listening = nil
            return
        }
        error = nil
        failureReason = nil
        listenerChanged()
    }

    private func stopListening() {
        if listening != nil { listener?.stop() }
        listening = nil
        if !connections.isEmpty { connections = [] }
        request = nil
        questions = [:]
        always = [:]
    }

    /// The trusted keys to the listener; one it refuses stops it (fail
    /// closed: a revoked key must not stay trusted)
    private func setTrusted() {
        guard let listener, let e = listener.setTrusted(settings.trustedKeys) else { return }
        onLog?("adb network: the trusted keys: \(e.reason); stopped")
        stopListening()
        error = e.failure
        failureReason = e.reason
    }

    private func refuse(_ address: String, unanswered: Bool) {
        refusal = AdbRefusal(address: address, unanswered: unanswered,
                             until: Date().addingTimeInterval(Self.refusalTime))
        refusalEnd?.cancel()
        refusalEnd = Task { [weak self] in
            try? await Task.sleep(for: .seconds(Self.refusalTime))
            guard !Task.isCancelled else { return }
            self?.refusal = nil
        }
    }

    private func clearRefusal() {
        refusalEnd?.cancel()
        refusalEnd = nil
        if refusal != nil { refusal = nil }
    }
}

#if canImport(VanVM)
/// libvan_vm's listener of the process's guest
@MainActor
final class VanAdbListener: AdbListening {
    private let vm: VMHandle

    init(vm: VMHandle) {
        self.vm = vm
    }

    func start(address: String, trustedKeys: [String], thisHost: Bool, events: AdbNetworkBox) -> AdbListenError? {
        var o = van_vm_adb_network()
        o.size = UInt64(MemoryLayout<van_vm_adb_network>.size)
        o.version = VAN_VM_ADB_NETWORK_VERSION
        o.flags = thisHost ? VAN_VM_ADB_NETWORK_THIS_HOST : 0
        o.opaque = Unmanaged.passUnretained(events).toOpaque()
        o.key_request = { opaque, r in
            guard let opaque, let r else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            let request = AdbKeyRequest(id: r.pointee.id, key: String(cString: r.pointee.key),
                                        name: String(cString: r.pointee.comment),
                                        fingerprint: String(cString: r.pointee.fingerprint_md5),
                                        peer: String(cString: r.pointee.peer))
            DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.listenerAsked(request) } }
        }
        o.request_ended = { opaque, id, end in
            guard let opaque else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            DispatchQueue.main.async {
                MainActor.assumeIsolated { box.owner?.listenerEnded(id, AdbRequestEnd(rawValue: end)) }
            }
        }
        o.changed = { opaque in
            guard let opaque else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.listenerChanged() } }
        }
        o.log = { opaque, line in
            guard let opaque, let line else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            let text = String(cString: line)
            DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.onLog?(text) } }
        }
        var err = [CChar](repeating: 0, count: 512)
        let rc = withCStrings(trustedKeys) { keys in
            address.withCString { a in
                o.address = a
                o.trusted_keys = keys
                return van_vm_adb_network_start(vm.pointer, &o, &err, err.count)
            }
        }
        return rc == 0 ? nil : AdbListenError(failure: Self.failure(rc), reason: text(err))
    }

    func stop() {
        van_vm_adb_network_stop(vm.pointer)
    }

    func answer(_ id: UInt64, _ answer: AdbAnswer) -> Bool {
        let a = switch answer {
        case .deny: VAN_VM_ADB_DENY
        case .allowOnce: VAN_VM_ADB_ALLOW_ONCE
        case .allowAlways: VAN_VM_ADB_ALLOW_ALWAYS
        }
        return van_vm_adb_network_answer(vm.pointer, id, Int32(a.rawValue)) == 0
    }

    func setTrusted(_ keys: [String]) -> AdbListenError? {
        var err = [CChar](repeating: 0, count: 512)
        let rc = withCStrings(keys) { van_vm_adb_network_set_trusted(vm.pointer, $0, &err, err.count) }
        return rc == 0 ? nil : AdbListenError(failure: Self.failure(rc), reason: text(err))
    }

    func info() -> AdbListenerInfo? {
        var i = van_vm_adb_network_info()
        i.size = UInt64(MemoryLayout<van_vm_adb_network_info>.size)
        guard van_vm_adb_network_get_info(vm.pointer, &i) == 0, i.listening != 0 else { return nil }
        let address = withUnsafeBytes(of: i.address) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
        var entries = [van_vm_adb_connection](repeating: van_vm_adb_connection(), count: 16)
        let n = van_vm_adb_network_connections(vm.pointer, &entries, UInt32(entries.count),
                                               MemoryLayout<van_vm_adb_connection>.stride)
        let connections = entries.prefix(max(0, min(Int(n), entries.count))).map { e in
            AdbConnection(id: e.id, peer: Self.string(e.peer), fingerprint: Self.string(e.fingerprint_md5),
                          comment: Self.string(e.comment),
                          entry: e.entry == Int32(VAN_VM_ADB_ENTRY_ALLOWED_ONCE.rawValue) ? .allowedOnce
                              : e.entry == Int32(VAN_VM_ADB_ENTRY_ALLOWED_ALWAYS.rawValue) ? .allowedAlways
                              : .trustedKey)
        }
        return AdbListenerInfo(address: address, port: Int(i.port), connections: connections)
    }

    func disconnect(_ id: UInt64) -> Bool {
        van_vm_adb_network_disconnect(vm.pointer, id) == 0
    }

    private static func failure(_ rc: Int32) -> AdbListenFailure {
        switch rc {
        case VAN_VM_ADB_NETWORK_E_PORTS: .ports
        case VAN_VM_ADB_NETWORK_E_ADDRESS: .address
        case VAN_VM_ADB_NETWORK_E_KEYS: .tooManyComputers
        default: .other
        }
    }

    private static func string<T>(_ chars: T) -> String {
        withUnsafeBytes(of: chars) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
    }

    private func text(_ chars: [CChar]) -> String {
        String(decoding: chars.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
    }

    /// strings as a NULL-terminated array of C strings during body
    private func withCStrings<R>(_ strings: [String], _ body: (UnsafePointer<UnsafePointer<CChar>?>) -> R) -> R {
        let copies = strings.map { strdup($0) }
        defer { copies.forEach { free($0) } }
        var pointers: [UnsafePointer<CChar>?] = copies.map { $0.map { UnsafePointer($0) } }
        pointers.append(nil)
        return pointers.withUnsafeBufferPointer { body($0.baseAddress!) }
    }
}
#endif
