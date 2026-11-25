// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network (README.md, Guest screen: the settings sheet's
// Developer section): the runtime's listener (van/vm.h,
// van_vm_adb_network_*; runtime/README.md, adb on the network) driven for
// the running guest. It listens on this device's Wi-Fi address (en0's
// IPv4) while the device's switch is on (AdbNetworkSettings, off by
// default), Android runs and the app is in the foreground (iOS suspends a
// background app, so it could not serve there: it stops, and starts again
// on the return while the switch stays on); a new Wi-Fi address starts it
// again there. A computer the listener does not trust is a question
// (`request`, the approval prompt); a computer allowed always is
// remembered (`onRemember`) once it proved its key, and the device's
// remembered computers are the listener's trusted keys. Shared by the iOS
// app and the viewer; without VanVM nothing listens.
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
    var enabled = false
    var computers: [AdbComputer] = []

    init(enabled: Bool = false, computers: [AdbComputer] = []) {
        self.enabled = enabled
        self.computers = computers
    }

    /// Lenient: a value of the wrong type is its default, a broken computer
    /// is dropped alone
    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        enabled = (try? c.decodeIfPresent(Bool.self, forKey: .enabled)) ?? false
        let entries = (try? c.decodeIfPresent([Lenient<AdbComputer>].self, forKey: .computers)) ?? []
        computers = entries.compactMap(\.value)
    }

    /// The keys the listener trusts
    var trustedKeys: [String] { computers.map(\.key) }

    /// Remembers a computer (its key's entry replaced, else added)
    mutating func remember(_ computer: AdbComputer) {
        if let i = computers.firstIndex(where: { $0.key == computer.key }) {
            computers[i] = computer
        } else {
            computers.append(computer)
        }
    }

    /// Forgets a computer by its key; true when it was remembered
    @discardableResult
    mutating func forget(key: String) -> Bool {
        let before = computers.count
        computers.removeAll { $0.key == key }
        return computers.count != before
    }
}

/// A value decoded when it can be, nil otherwise
private struct Lenient<T: Decodable>: Decodable {
    let value: T?
    init(from decoder: Decoder) throws {
        value = try? T(from: decoder)
    }
}

/// What the Developer section's status line says
enum AdbNetworkStatus: Equatable, Sendable {
    /// the switch is off
    case off
    /// on, but this device has no Wi-Fi address
    case notOnWiFi
    /// on: waiting for Android to run (or for the app's return)
    case waiting
    /// listening: computers connect to address:port; `connected` are in
    case listening(address: String, port: Int, connected: Int)
    /// the listener could not start (the runtime's reason)
    case failed(String)

    /// The decision: the switch, the listener's error or address, else the
    /// Wi-Fi's address (none: not on Wi-Fi; one: waiting)
    static func make(enabled: Bool, wifiAddress: String?, listening: (address: String, port: Int)?,
                     connected: Int, error: String?) -> AdbNetworkStatus {
        guard enabled else { return .off }
        if let error { return .failed(error) }
        if let listening { return .listening(address: listening.address, port: listening.port, connected: connected) }
        return wifiAddress == nil ? .notOnWiFi : .waiting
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

    /// The Wi-Fi's IPv4 address of this device now
    static func currentWiFi() -> String? { wifiIPv4(interfaces()) }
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
    var address: String { peer.split(separator: ":").first.map(String.init) ?? peer }
}

/// Where the approval prompt is shown: over the topmost of these that is up
enum AdbPromptLayer: Int, Comparable, Sendable {
    case tabs = 0, guestScreen = 1, guestSettings = 2

    static func < (a: Self, b: Self) -> Bool { a.rawValue < b.rawValue }
}

/// What the C callbacks reach (on the listener's thread, then the main queue)
final class AdbNetworkBox: @unchecked Sendable {
    weak var owner: GuestAdbNetwork?
}

@MainActor
final class GuestAdbNetwork: ObservableObject {
    @Published private(set) var status: AdbNetworkStatus = .off
    /// The question shown (the approval prompt); nil when none
    @Published private(set) var request: AdbKeyRequest?
    /// The device's settings in use (the switch, the trusted computers)
    private(set) var settings = AdbNetworkSettings()
    /// A computer allowed always proved its key: the device remembers it
    var onRemember: ((AdbComputer) -> Void)?
    /// The listener's log lines (the session log)
    var onLog: ((String) -> Void)?
    /// Computers at this host's own addresses too (Debug: -VANAdbThisHost)
    var allowThisHost = false
    /// The topmost view that shows the prompt (AdbPromptLayer)
    @Published private(set) var promptLayer: AdbPromptLayer = .tabs
    private var layers: Set<AdbPromptLayer> = [.tabs]

    private var vm: VMHandle?
    private var running = false
    private var foreground = true
    private var wifi: String?
    private var listening: (address: String, port: Int)?
    private var error: String?
    private var connected = 0
    // answered "always", remembered once the computer proved the key
    private var always: [UInt64: AdbKeyRequest] = [:]
    private let box = AdbNetworkBox()
    private var monitor: NWPathMonitor?

    init() {
        box.owner = self
    }

    /// The process's guest; nil before it is freed (its listener stops first)
    func attach(_ vm: VMHandle?) {
        if vm == nil { stopListening() }
        self.vm = vm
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

    /// A view that shows the prompt came up, or went
    func layerAppeared(_ layer: AdbPromptLayer) {
        layers.insert(layer)
        promptLayer = layers.max() ?? .tabs
    }

    func layerDisappeared(_ layer: AdbPromptLayer) {
        if layer != .tabs { layers.remove(layer) }
        promptLayer = layers.max() ?? .tabs
    }

    /// The user's answer to the question shown
    func answer(allow: Bool, always alwaysAllow: Bool) {
        guard let r = request else { return }
        request = nil
#if canImport(VanVM)
        guard let vm else { return }
        let a = !allow ? VAN_VM_ADB_DENY : alwaysAllow ? VAN_VM_ADB_ALLOW_ALWAYS : VAN_VM_ADB_ALLOW_ONCE
        if allow && alwaysAllow { always[r.id] = r }
        if van_vm_adb_network_answer(vm.pointer, r.id, Int32(a.rawValue)) != 0 {
            always[r.id] = nil
            onLog?("adb network: the answer to \(r.peer) came too late")
        }
#endif
    }

    // ---- the listener ----

    /// Listens while wanted, on the Wi-Fi's address now
    private func reconcile() {
        watchNetwork(settings.enabled)
        if settings.enabled { wifi = AdbNetworkAddress.currentWiFi() }
        let want = settings.enabled && running && foreground && vm != nil && wifi != nil
        if !want {
            stopListening()
            if !settings.enabled { error = nil }
        } else if listening?.address != wifi {
            stopListening()
            startListening()
        }
        refreshStatus()
    }

    private func refreshStatus() {
        let s = AdbNetworkStatus.make(enabled: settings.enabled, wifiAddress: wifi, listening: listening,
                                      connected: connected, error: error)
        if s != status { status = s }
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
        let now = AdbNetworkAddress.currentWiFi()
        guard now != wifi else { return }
        onLog?("adb network: the Wi-Fi's address is \(now ?? "none") now")
        wifi = now
        reconcile()
    }

    private func startListening() {
#if canImport(VanVM)
        guard let vm, let address = wifi else { return }
        var o = van_vm_adb_network()
        o.size = UInt64(MemoryLayout<van_vm_adb_network>.size)
        o.version = VAN_VM_ADB_NETWORK_VERSION
        o.flags = allowThisHost ? VAN_VM_ADB_NETWORK_THIS_HOST : 0
        o.opaque = Unmanaged.passUnretained(box).toOpaque()
        o.key_request = { opaque, r in
            guard let opaque, let r else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            let request = AdbKeyRequest(id: r.pointee.id, key: String(cString: r.pointee.key),
                                        name: String(cString: r.pointee.comment),
                                        fingerprint: String(cString: r.pointee.fingerprint_md5),
                                        peer: String(cString: r.pointee.peer))
            DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.asked(request) } }
        }
        o.request_ended = { opaque, id, end in
            guard let opaque else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.ended(id, end) } }
        }
        o.changed = { opaque in
            guard let opaque else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.refreshInfo() } }
        }
        o.log = { opaque, line in
            guard let opaque, let line else { return }
            let box = Unmanaged<AdbNetworkBox>.fromOpaque(opaque).takeUnretainedValue()
            let text = String(cString: line)
            DispatchQueue.main.async { MainActor.assumeIsolated { box.owner?.onLog?(text) } }
        }
        var err = [CChar](repeating: 0, count: 512)
        let rc = Self.withCStrings(settings.trustedKeys) { keys in
            address.withCString { a in
                o.address = a
                o.trusted_keys = keys
                return van_vm_adb_network_start(vm.pointer, &o, &err, err.count)
            }
        }
        if rc != 0 {
            error = String(decoding: err.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
            onLog?("adb network: \(error ?? "")")
            listening = nil
            return
        }
        error = nil
        refreshInfo()
#endif
    }

    private func stopListening() {
#if canImport(VanVM)
        if listening != nil, let vm { van_vm_adb_network_stop(vm.pointer) }
#endif
        listening = nil
        connected = 0
        request = nil
        always = [:]
    }

    private func setTrusted() {
#if canImport(VanVM)
        guard let vm else { return }
        var err = [CChar](repeating: 0, count: 512)
        let rc = Self.withCStrings(settings.trustedKeys) { van_vm_adb_network_set_trusted(vm.pointer, $0, &err, err.count) }
        if rc != 0 {
            onLog?("adb network: the trusted keys: "
                + String(decoding: err.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self))
        }
#endif
    }

    private func refreshInfo() {
#if canImport(VanVM)
        guard let vm else { return }
        var i = van_vm_adb_network_info()
        i.size = UInt64(MemoryLayout<van_vm_adb_network_info>.size)
        guard van_vm_adb_network_get_info(vm.pointer, &i) == 0 else { return }
        if i.listening != 0 {
            let address = withUnsafeBytes(of: i.address) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) }
            listening = (address, Int(i.port))
            connected = Int(i.connections)
        } else {
            listening = nil
            connected = 0
        }
        refreshStatus()
#endif
    }

    private func asked(_ r: AdbKeyRequest) {
        guard listening != nil else { return }
        request = r
    }

    private func ended(_ id: UInt64, _ end: Int32) {
        if request?.id == id { request = nil }
        guard let r = always.removeValue(forKey: id) else { return }
#if canImport(VanVM)
        if end == Int32(VAN_VM_ADB_REQUEST_CONNECTED.rawValue) {
            onRemember?(AdbComputer(key: r.key, name: r.name, fingerprint: r.fingerprint, added: Date()))
        }
#else
        _ = (r, end)
#endif
    }

    /// strings as a NULL-terminated array of C strings during body
    private static func withCStrings<R>(_ strings: [String],
                                        _ body: (UnsafePointer<UnsafePointer<CChar>?>) -> R) -> R {
        let copies = strings.map { strdup($0) }
        defer { copies.forEach { free($0) } }
        var pointers: [UnsafePointer<CChar>?] = copies.map { $0.map { UnsafePointer($0) } }
        pointers.append(nil)
        return pointers.withUnsafeBufferPointer { body($0.baseAddress!) }
    }
}
