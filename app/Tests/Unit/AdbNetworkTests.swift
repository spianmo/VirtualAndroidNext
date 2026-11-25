// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network, the app's side without a guest (README.md, Guest
// screen: the settings sheet's Developer section): a device's switch, off
// by default, and its computers allowed always, kept per device in
// settings.json (lenient: a broken computer dropped alone, a settings.json
// from before them), set, remembered and revoked through the model and
// saved at once, at most 64 (the oldest forgotten); the Wi-Fi's address
// among a device's interfaces (en0's, not link-local), Personal Hotspot's
// network and the command a computer runs; the status line's decision;
// GuestAdbNetwork without VanVM (nothing listens, the status follows the
// switch, an answer without a question does nothing) and with a fake
// listener: an answer goes to the question the prompt showed only; a Deny
// and an expired question name the refused address; a failed start shows
// its kind until the listener is no longer wanted; trusted keys the
// listener refuses stop it (fail closed); only a computer that came in
// after Always allow is remembered; the computers in, their names, the
// arrival and a disconnect; an open question counts as over the guest
// screen for Face ID automatically.
import XCTest

@MainActor
final class AdbNetworkTests: XCTestCase {
    private let key = String(repeating: "QUFB", count: 175)  // 700 base64 characters, as adbkey.pub's
    private let key2 = String(repeating: "QkJC", count: 175)

    private func computer(_ key: String, _ name: String = "tester@test-host") -> AdbComputer {
        AdbComputer(key: key, name: name, fingerprint: "07:53:32:69:91:DD:72:77:23:FF:8E:03:B7:ED:E8:86",
                    added: Date(timeIntervalSince1970: 1_800_000_000))
    }

    func testOffByDefaultAndKeptPerDevice() throws {
        XCTAssertFalse(DeviceSettings().adbNetwork.enabled)
        XCTAssertEqual(DeviceSettings().adbNetwork.computers, [])
        var s = AppSettings()
        var d = DeviceSettings(vcpus: 2)
        d.adbNetwork = AdbNetworkSettings(enabled: true, computers: [computer(key)])
        s.devices["a"] = d
        XCTAssertTrue(s.device("a").adbNetwork.enabled)
        XCTAssertFalse(s.device("b").adbNetwork.enabled, "another device: off")
        let data = try JSONEncoder().encode(s)
        XCTAssertEqual(try JSONDecoder().decode(AppSettings.self, from: data), s)
        XCTAssertEqual(s.device("a").adbNetwork.trustedKeys, [key])
    }

    /// Lenient decoding: a value of the wrong type is its default, a broken
    /// computer is dropped alone, a device entry from before the switch
    /// keeps its other settings
    func testLenientDecoding() throws {
        let json = Data("""
            {"devices": {
              "a": {"vcpus": 3, "adbNetwork": {"enabled": true, "computers": [
                {"key": "\(key)", "name": "one@host", "fingerprint": "AA", "added": 0},
                {"key": 5},
                {"key": "\(key2)", "name": "two@host", "fingerprint": "BB", "added": 1}]}},
              "b": {"adbNetwork": {"enabled": "yes", "computers": 7}},
              "c": {"ramMiB": 4096}
            }}
            """.utf8)
        let s = try JSONDecoder().decode(AppSettings.self, from: json)
        let a = s.device("a").adbNetwork
        XCTAssertTrue(a.enabled)
        XCTAssertEqual(a.computers.map(\.name), ["one@host", "two@host"], "the broken computer alone dropped")
        XCTAssertEqual(s.device("a").vcpus, 3)
        XCTAssertEqual(s.device("b").adbNetwork, AdbNetworkSettings(), "wrong types: the defaults")
        XCTAssertEqual(s.device("c").adbNetwork, AdbNetworkSettings(), "from before the switch: off")
        XCTAssertEqual(s.device("c").ramMiB, 4096)
    }

    func testRememberAndForget() {
        var a = AdbNetworkSettings()
        a.remember(computer(key, "first@host"))
        a.remember(computer(key2))
        a.remember(computer(key, "renamed@host"))
        XCTAssertEqual(a.computers.map(\.name), ["renamed@host", "tester@test-host"], "a key once, replaced")
        XCTAssertTrue(a.forget(key: key))
        XCTAssertFalse(a.forget(key: key))
        XCTAssertEqual(a.trustedKeys, [key2])
    }

    /// At most maxComputers (the runtime's 64 trusted keys): the one allowed
    /// longest ago goes, at a remember and when decoded
    func testRememberedAtMost64() throws {
        var a = AdbNetworkSettings()
        for i in 0..<AdbNetworkSettings.maxComputers {
            a.remember(AdbComputer(key: "k\(i)", name: "n\(i)", fingerprint: "F",
                                   added: Date(timeIntervalSince1970: TimeInterval(1000 + i))))
        }
        XCTAssertEqual(a.computers.count, 64)
        a.remember(AdbComputer(key: "new", name: "new", fingerprint: "F", added: Date(timeIntervalSince1970: 5000)))
        XCTAssertEqual(a.computers.count, 64)
        XCTAssertFalse(a.trustedKeys.contains("k0"), "the oldest forgotten")
        XCTAssertEqual(a.trustedKeys.last, "new")
        var many = a
        many.computers.append(AdbComputer(key: "old", name: "old", fingerprint: "F", added: Date(timeIntervalSince1970: 1)))
        let decoded = try JSONDecoder().decode(AdbNetworkSettings.self, from: JSONEncoder().encode(many))
        XCTAssertEqual(decoded.computers.count, 64)
        XCTAssertFalse(decoded.trustedKeys.contains("old"))
    }

    /// The model sets, remembers and revokes a device's settings and saves
    /// them at once
    func testModelPersistsEachChange() throws {
        let dir = try Fixtures.scratch(self, "adb")
        let root = dir.appendingPathComponent("data", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let paths = AppPaths.rooted(at: root)
        let model = AppModel(paths: paths, profilesDirectory: Fixtures.profilesDirectory,
                             launchOptions: LaunchOptions(dataRoot: root, repositoryOverride: Fixtures.repository))
        let instance = "android-37.0_default_arm64-v8a-r6"
        XCTAssertFalse(model.adbNetwork(for: instance).enabled)
        model.setAdbNetworkEnabled(true, for: instance)
        model.rememberAdbComputer(computer(key), for: instance)
        model.rememberAdbComputer(computer(key2, "other@host"), for: instance)
        var saved = AppSettings.load(from: paths.settingsFile)
        XCTAssertTrue(saved.device(instance).adbNetwork.enabled)
        XCTAssertEqual(saved.device(instance).adbNetwork.computers.map(\.key), [key, key2])
        model.revokeAdbComputer(key: key, for: instance)
        model.setAdbNetworkEnabled(false, for: instance)
        saved = AppSettings.load(from: paths.settingsFile)
        XCTAssertFalse(saved.device(instance).adbNetwork.enabled)
        XCTAssertEqual(saved.device(instance).adbNetwork.computers.map(\.name), ["other@host"],
                       "revoked; the switch off keeps the rest")
        XCTAssertFalse(model.adbNetwork(for: "another").enabled)
    }

    func testWiFiAddressAndCommand() {
        XCTAssertEqual(AdbNetworkAddress.wifiIPv4([("lo0", "127.0.0.1"), ("en0", "192.0.2.17"), ("en1", "198.51.100.4")]),
                       "192.0.2.17")
        XCTAssertNil(AdbNetworkAddress.wifiIPv4([("en0", "169.254.10.2")]), "link-local: no Wi-Fi network")
        XCTAssertNil(AdbNetworkAddress.wifiIPv4([("pdp_ip0", "198.51.100.9"), ("utun3", "203.0.113.5")]),
                     "cellular and VPN: not the Wi-Fi")
        XCTAssertEqual(AdbNetworkAddress.wifiIPv4([("en0", "169.254.1.1"), ("en0", "192.0.2.3")]), "192.0.2.3")
        XCTAssertNil(AdbNetworkAddress.wifiIPv4([("en0", "0.0.0.0"), ("en0", "300.1.1.1"), ("en0", "1.2.3")]))
        XCTAssertEqual(AdbNetworkAddress.command(address: "192.0.2.17", port: 5555), "adb connect 192.0.2.17:5555")
        XCTAssertTrue(AdbNetworkAddress.hotspot([("en0", "169.254.3.3"), ("bridge100", "198.51.100.1")]))
        XCTAssertFalse(AdbNetworkAddress.hotspot([("en0", "192.0.2.3"), ("bridge100", "169.254.2.2")]))
        XCTAssertEqual(AdbNetworkAddress.host(of: "192.0.2.5:50123"), "192.0.2.5")
        XCTAssertEqual(AdbFingerprint.lines("07:53:32:69:91:DD:72:77:23:FF:8E:03:B7:ED:E8:86"),
                       "07:53:32:69:91:DD:72:77:\n23:FF:8E:03:B7:ED:E8:86", "two lines of 8 bytes")
        XCTAssertEqual(AdbFingerprint.lines("AA:BB"), "AA:BB")
        // this host's interfaces as getifaddrs gives them: IPv4 only
        for i in AdbNetworkAddress.interfaces() {
            XCTAssertEqual(i.address.split(separator: ".").count, 4, i.address)
        }
    }

    func testStatus() {
        XCTAssertEqual(AdbNetworkStatus.make(enabled: false, wifiAddress: "192.0.2.1", listening: nil, connected: 0,
                                             error: nil), .off)
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: nil, listening: nil, connected: 0,
                                             error: nil), .notOnWiFi(hotspot: false))
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: nil, hotspot: true, listening: nil,
                                             connected: 0, error: nil), .notOnWiFi(hotspot: true))
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: "192.0.2.1", listening: nil, connected: 0,
                                             error: nil), .waiting)
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: "192.0.2.1",
                                             listening: ("192.0.2.1", 5556), connected: 2, error: nil),
                       .listening(address: "192.0.2.1", port: 5556, connected: 2))
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: "192.0.2.1", listening: nil, connected: 0,
                                             error: .ports), .failed(.ports))
        XCTAssertEqual(AdbNetworkStatus.make(enabled: false, wifiAddress: nil, listening: nil, connected: 0,
                                             error: .other), .off, "off: no error shown")
    }

    func testKeyRequestAddress() {
        let r = AdbKeyRequest(id: 1, key: key, name: "", fingerprint: "AA", peer: "192.0.2.5:50123")
        XCTAssertEqual(r.address, "192.0.2.5")
    }

    /// Without VanVM nothing listens: the status follows the switch and the
    /// Wi-Fi, a question never comes, an answer does nothing
    func testListenerWithoutAGuest() {
        let n = GuestAdbNetwork()
        XCTAssertEqual(n.status, .off)
        n.use(AdbNetworkSettings(enabled: true, computers: [computer(key)]))
        n.setRunning(true)
        let expected: [AdbNetworkStatus] = [.waiting, .notOnWiFi(hotspot: false), .notOnWiFi(hotspot: true)]
        XCTAssertTrue(expected.contains(n.status), "\(n.status)")
        n.answer(id: 1, allow: true, always: true)
        XCTAssertNil(n.request)
        n.setForeground(false)
        n.setForeground(true)
        n.use(AdbNetworkSettings(enabled: false))
        XCTAssertEqual(n.status, .off)
    }

    // ---- with a fake listener ----

    private func listening(_ fake: FakeListener, computers: [AdbComputer] = []) -> GuestAdbNetwork {
        let n = GuestAdbNetwork()
        n.interfaces = { [("en0", "192.0.2.10")] }
        n.attach(listener: fake)
        n.use(AdbNetworkSettings(enabled: true, computers: computers))
        n.setRunning(true)
        return n
    }

    private func request(_ id: UInt64, _ peer: String = "192.0.2.50:40000", name: String = "tester@test-host")
        -> AdbKeyRequest {
        AdbKeyRequest(id: id, key: key2, name: name, fingerprint: "AA:BB", peer: peer)
    }

    func testListensOnTheWiFi() {
        let fake = FakeListener()
        let n = listening(fake, computers: [computer(key)])
        XCTAssertEqual(fake.started, ["192.0.2.10"])
        XCTAssertEqual(fake.trusted, [key])
        XCTAssertEqual(n.status, .listening(address: "192.0.2.10", port: 5555, connected: 0))
        n.setForeground(false)
        XCTAssertEqual(fake.stops, 1, "the background stops it")
        XCTAssertEqual(n.status, .waiting)
        n.setForeground(true)
        XCTAssertEqual(fake.started.count, 2, "listens again on the return")
    }

    /// Allow and Deny answer the question the prompt showed: a tap that
    /// lands after another question replaced it does nothing
    func testAnswerTakesOnlyTheShownQuestion() {
        let fake = FakeListener()
        let n = listening(fake)
        n.listenerAsked(request(1))
        n.listenerEnded(1, .gone)
        n.listenerAsked(request(2, "192.0.2.51:40001", name: "other@host"))
        n.answer(id: 1, allow: true, always: true)
        XCTAssertTrue(fake.answers.isEmpty, "the stale tap answers nothing")
        XCTAssertEqual(n.request?.id, 2, "the new question stays")
        n.answer(id: 2, allow: true, always: false)
        XCTAssertEqual(fake.answers.map(\.0), [2])
        XCTAssertEqual(fake.answers.map(\.1), [.allowOnce])
        XCTAssertNil(n.request)
    }

    /// A Deny names the refused address for the minute; so does a question
    /// left without an answer; the switch off clears it
    func testRefusalAfterDenyAndExpiry() {
        let fake = FakeListener()
        let n = listening(fake)
        n.listenerAsked(request(1))
        n.answer(id: 1, allow: false, always: false)
        XCTAssertEqual(fake.answers.map(\.1), [.deny])
        XCTAssertEqual(n.refusal?.address, "192.0.2.50")
        XCTAssertEqual(n.refusal?.unanswered, false)
        XCTAssertGreaterThan(n.refusal?.until.timeIntervalSinceNow ?? 0, 50)
        n.listenerEnded(1, .denied)
        n.listenerAsked(request(2, "192.0.2.60:1234"))
        n.listenerEnded(2, .expired)
        XCTAssertNil(n.request)
        XCTAssertEqual(n.refusal?.address, "192.0.2.60")
        XCTAssertEqual(n.refusal?.unanswered, true)
        n.use(AdbNetworkSettings(enabled: false))
        XCTAssertNil(n.refusal)
    }

    /// A failed start shows its kind; once the listener is not wanted
    /// (Android stopped, the background) the status no longer does
    func testFailedStartIsNotKept() {
        let fake = FakeListener()
        fake.startError = AdbListenError(failure: .ports, reason: "cannot listen on 192.0.2.10 port 5555..5585")
        var log: [String] = []
        let n = GuestAdbNetwork()
        n.onLog = { log.append($0) }
        n.interfaces = { [("en0", "192.0.2.10")] }
        n.attach(listener: fake)
        n.use(AdbNetworkSettings(enabled: true))
        n.setRunning(true)
        XCTAssertEqual(n.status, .failed(.ports))
        XCTAssertTrue(log.contains { $0.contains("5555..5585") }, "the runtime's words in the log")
        n.setRunning(false)
        XCTAssertEqual(n.status, .waiting, "Android stopped: the old failure is not shown")
        fake.startError = nil
        n.setRunning(true)
        XCTAssertEqual(n.status, .listening(address: "192.0.2.10", port: 5555, connected: 0))
    }

    /// Trusted keys the listener refuses stop it (every computer
    /// disconnected: a revoked one must not stay trusted); its start with
    /// them is refused as well, as the runtime's is
    func testRefusedTrustedKeysStopTheListener() {
        let fake = FakeListener()
        let n = listening(fake, computers: [computer(key), computer(key2)])
        let refused = AdbListenError(failure: .tooManyComputers, reason: "more than 64 trusted keys")
        fake.trustError = refused
        fake.startError = refused
        n.use(AdbNetworkSettings(enabled: true, computers: [computer(key2)]))
        XCTAssertEqual(fake.stops, 1, "stopped")
        XCTAssertEqual(fake.started.count, 1, "not listening again with keys it refuses")
        XCTAssertEqual(n.status, .failed(.tooManyComputers))
        XCTAssertEqual(n.connections, [])
    }

    /// Always allow remembers the computer once it came in, not when it went
    func testRememberedOnlyOnceIn() {
        let fake = FakeListener()
        let n = listening(fake)
        var remembered: [AdbComputer] = []
        n.onRemember = { remembered.append($0) }
        n.listenerAsked(request(1))
        n.answer(id: 1, allow: true, always: true)
        n.listenerEnded(1, .gone)
        XCTAssertTrue(remembered.isEmpty, "it did not prove its key")
        n.listenerAsked(request(2))
        n.answer(id: 2, allow: true, always: true)
        n.listenerEnded(2, .connected)
        XCTAssertEqual(remembered.map(\.key), [key2])
        XCTAssertEqual(remembered.first?.name, "tester@test-host")
    }

    /// The computers in: listed with their names, the newest one the
    /// arrival; a disconnect goes to the listener
    func testConnectionsArrivalAndDisconnect() {
        let fake = FakeListener()
        let remembered = AdbComputer(key: key, name: "known@host", fingerprint: "11:22", added: Date())
        let n = listening(fake, computers: [remembered])
        let a = AdbConnection(id: 7, peer: "192.0.2.70:5000", fingerprint: "11:22", comment: "", entry: .trustedKey)
        fake.connections = [a]
        n.listenerChanged()
        XCTAssertEqual(n.connections, [a])
        XCTAssertEqual(n.name(of: a), "known@host", "a trusted key: its remembered computer's name")
        XCTAssertEqual(n.arrival, AdbArrival(id: 7, name: "known@host", address: "192.0.2.70"))
        XCTAssertEqual(n.status, .listening(address: "192.0.2.10", port: 5555, connected: 1))
        let b = AdbConnection(id: 8, peer: "192.0.2.71:5001", fingerprint: "33:44", comment: "once@host",
                              entry: .allowedOnce)
        fake.connections = [a, b]
        n.listenerChanged()
        XCTAssertEqual(n.arrival?.id, 8)
        XCTAssertEqual(n.name(of: b), "once@host")
        n.disconnect(b)
        XCTAssertEqual(fake.disconnects, [8])
        n.setForeground(false)
        XCTAssertEqual(n.connections, [], "the background disconnects every computer")
    }

    /// The approval prompt is presented over the guest screen without the
    /// screen knowing: while a question is open the session tells Face ID
    /// automatically that something is over the screen (a guest's request
    /// brings up no Face ID over the card), whatever the screen reports
    /// meanwhile, and the screen counts as uncovered once the question ended
    func testAQuestionCoversTheGuestScreenForFaceID() {
        continueAfterFailure = false
        let session = GuestSession()
        let n = session.adbNetwork
        n.interfaces = { [("en0", "192.0.2.10")] }
        n.attach(listener: FakeListener())
        n.use(AdbNetworkSettings(enabled: true))
        n.setRunning(true)
        let fingerprint = session.bridges.fingerprint
        session.guestScreen(shown: true, phase: .active)
        XCTAssertTrue(fingerprint.machine.screen, "the guest screen is up with nothing over it")
        n.listenerAsked(request(1))
        XCTAssertFalse(fingerprint.machine.screen, "the approval prompt is over it")
        session.guestScreen(shown: true, phase: .active)
        XCTAssertFalse(fingerprint.machine.screen, "the screen's own report leaves the question over it")
        fingerprint.begin(enabled: true)
        fingerprint.handle(GuestFingerprintRequest.authenticate.rawValue)
        XCTAssertNil(fingerprint.machine.prompting, "no Face ID over the question")
        // ended before the screen is uncovered: no prompt in the test
        fingerprint.end()
        n.answer(id: 1, allow: false, always: false)
        XCTAssertTrue(fingerprint.machine.screen, "answered: nothing over the screen")
        n.listenerAsked(request(2, "192.0.2.51:40001"))
        XCTAssertFalse(fingerprint.machine.screen)
        n.listenerEnded(2, .expired)
        XCTAssertTrue(fingerprint.machine.screen, "a question that ended unanswered uncovers it too")
        session.guestScreen(shown: false, phase: .active)
        n.listenerAsked(request(3, "192.0.2.52:40002"))
        n.listenerEnded(3, .gone)
        XCTAssertFalse(fingerprint.machine.screen, "the guest screen closed stays closed")
    }
}

/// A listener of the test's: it records what it was asked
@MainActor
private final class FakeListener: AdbListening {
    var started: [String] = []
    var trusted: [String] = []
    var stops = 0
    var answers: [(UInt64, AdbAnswer)] = []
    var disconnects: [UInt64] = []
    var connections: [AdbConnection] = []
    var startError: AdbListenError?
    var trustError: AdbListenError?
    private var running = false

    func start(address: String, trustedKeys: [String], thisHost: Bool, events: AdbNetworkBox) -> AdbListenError? {
        if let startError { return startError }
        started.append(address)
        trusted = trustedKeys
        running = true
        return nil
    }

    func stop() {
        stops += 1
        running = false
    }

    func answer(_ id: UInt64, _ answer: AdbAnswer) -> Bool {
        answers.append((id, answer))
        return true
    }

    func setTrusted(_ keys: [String]) -> AdbListenError? {
        if let trustError { return trustError }
        trusted = keys
        return nil
    }

    func info() -> AdbListenerInfo? {
        running ? AdbListenerInfo(address: started.last ?? "", port: 5555, connections: connections) : nil
    }

    func disconnect(_ id: UInt64) -> Bool {
        disconnects.append(id)
        return true
    }
}
