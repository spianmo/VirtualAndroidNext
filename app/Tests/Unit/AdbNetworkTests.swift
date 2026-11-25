// SPDX-License-Identifier: GPL-2.0-or-later
//
// ADB over the network, the app's side without a guest (README.md, Guest
// screen: the settings sheet's Developer section): a device's switch, off
// by default, and its computers allowed always, kept per device in
// settings.json (lenient: a broken computer dropped alone, a settings.json
// from before them), set, remembered and revoked through the model and
// saved at once; the Wi-Fi's address among a device's interfaces (en0's,
// not link-local) and the command a computer runs; the status line's
// decision; GuestAdbNetwork without VanVM (nothing listens, the status
// follows the switch, an answer without a question does nothing).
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
        // this host's interfaces as getifaddrs gives them: IPv4 only
        for i in AdbNetworkAddress.interfaces() {
            XCTAssertEqual(i.address.split(separator: ".").count, 4, i.address)
        }
    }

    func testStatus() {
        XCTAssertEqual(AdbNetworkStatus.make(enabled: false, wifiAddress: "192.0.2.1", listening: nil, connected: 0,
                                             error: nil), .off)
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: nil, listening: nil, connected: 0,
                                             error: nil), .notOnWiFi)
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: "192.0.2.1", listening: nil, connected: 0,
                                             error: nil), .waiting)
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: "192.0.2.1",
                                             listening: ("192.0.2.1", 5556), connected: 2, error: nil),
                       .listening(address: "192.0.2.1", port: 5556, connected: 2))
        XCTAssertEqual(AdbNetworkStatus.make(enabled: true, wifiAddress: "192.0.2.1", listening: nil, connected: 0,
                                             error: "cannot listen"), .failed("cannot listen"))
        XCTAssertEqual(AdbNetworkStatus.make(enabled: false, wifiAddress: nil, listening: nil, connected: 0,
                                             error: "stale"), .off, "off: no error shown")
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
        XCTAssertTrue([.waiting, .notOnWiFi].contains(n.status), "\(n.status)")
        n.answer(allow: true, always: true)
        XCTAssertNil(n.request)
        n.setForeground(false)
        n.setForeground(true)
        n.use(AdbNetworkSettings(enabled: false))
        XCTAssertEqual(n.status, .off)
    }
}
