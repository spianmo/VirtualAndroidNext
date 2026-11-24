// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test inputs, all synthetic: the SDK repository of images/fixtures (Google's
// schema, our own content), the images profiles, and an image archive made
// by images/tests/pylib/synthimage.py (bundled by the test target).
import Foundation
import XCTest

final class FixtureMarker {}

enum Fixtures {
    static var bundle: Bundle { Bundle(for: FixtureMarker.self) }

    /// images/fixtures/repository as a file:// repository base.
    static var repository: URL {
        bundle.url(forResource: "repository", withExtension: nil)!
    }

    static var profilesDirectory: URL {
        bundle.url(forResource: "profiles", withExtension: nil)!
    }

    static var syntheticArchive: URL {
        bundle.url(forResource: "synthetic-api37", withExtension: "zip")!
    }

    static let defaultPath = "system-images;android-37.0;default;arm64-v8a"

    static func profiles() throws -> ProfileSet {
        try ProfileSet(directory: profilesDirectory)
    }

    /// The item's own backup exclusion, as BackupExclusion.set left it (the
    /// attribute URLResourceValues.isExcludedFromBackup writes); nil when
    /// the item does not exist. Not the resource value itself: on macOS it
    /// also reports Time Machine's exclusion of the location, and the
    /// temporary directory is excluded.
    static func backupExcluded(_ url: URL) -> Bool? {
        guard FileManager.default.fileExists(atPath: url.path) else { return nil }
        return getxattr(url.path, "com.apple.metadata:com_apple_backup_excludeItem", nil, 0, 0, 0) >= 0
    }

    /// A fresh directory, removed when the test ends.
    static func scratch(_ test: XCTestCase, _ name: String = "scratch") throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("van-app-tests", isDirectory: true)
            .appendingPathComponent("\(name)-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        test.addTeardownBlock {
            try? FileManager.default.removeItem(at: dir)
        }
        return dir
    }

    /// A repository with one package, Android 17 default r6, whose archive is
    /// the synthetic image, published with its SHA-1 (or `sha1Override`).
    static func syntheticRepository(in dir: URL, sha1Override: String? = nil) throws -> URL {
        let repo = dir.appendingPathComponent("repository", isDirectory: true)
        let sysimg = repo.appendingPathComponent("sys-img/android", isDirectory: true)
        try FileManager.default.createDirectory(at: sysimg, withIntermediateDirectories: true)
        let archive = try Data(contentsOf: syntheticArchive)
        try archive.write(to: sysimg.appendingPathComponent("arm64-v8a-37.0_r06.zip"))
        let sha1 = sha1Override ?? Images.sha1Hex(archive)
        let list = """
            <?xml version='1.0' encoding='utf-8'?>
            <common:site-list xmlns:sdk="http://schemas.android.com/sdk/android/addons-list/7" \
            xmlns:common="http://schemas.android.com/repository/android/sites-common/1" \
            xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">
              <site xsi:type="sdk:sysImgSiteType">
                <displayName>Android System Images</displayName>
                <url>sys-img/android/sys-img2-5.xml</url>
              </site>
            </common:site-list>
            """
        let index = """
            <?xml version='1.0' encoding='utf-8'?>
            <sys-img:sdk-sys-img xmlns:sys-img="http://schemas.android.com/sdk/android/repo/sys-img2/05" \
            xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">
              <license id="android-sdk-license" type="text">Synthetic licence for the app tests.</license>
              <channel id="channel-0">stable</channel>
              <remotePackage path="\(defaultPath)">
                <type-details xsi:type="sys-img:sysImgDetailsType">
                  <api-level>37.0</api-level>
                  <extension-level>22</extension-level>
                  <base-extension>true</base-extension>
                  <tag><id>default</id><display>Default Android System Image</display></tag>
                  <abi>arm64-v8a</abi>
                  <abis>arm64-v8a</abis>
                </type-details>
                <revision><major>6</major></revision>
                <display-name>ARM 64 v8a System Image</display-name>
                <uses-license ref="android-sdk-license"/>
                <channelRef ref="channel-0"/>
                <archives>
                  <archive>
                    <complete>
                      <size>\(archive.count)</size>
                      <checksum type="sha1">\(sha1)</checksum>
                      <url>arm64-v8a-37.0_r06.zip</url>
                    </complete>
                  </archive>
                </archives>
              </remotePackage>
            </sys-img:sdk-sys-img>
            """
        try Data(list.utf8).write(to: repo.appendingPathComponent("addons_list-7.xml"))
        try Data(index.utf8).write(to: sysimg.appendingPathComponent("sys-img2-5.xml"))
        return repo
    }

    /// The files below the downloads directory of `model`, sorted.
    @MainActor
    static func downloadFiles(_ model: AppModel) throws -> [String] {
        try FileManager.default.contentsOfDirectory(atPath: model.paths.downloads.path).sorted()
    }

    /// Polls `condition` on the main actor until it holds or `timeout` passes.
    @MainActor
    static func wait(timeout: TimeInterval, _ what: String, _ condition: () -> Bool) async throws {
        let deadline = Date().addingTimeInterval(timeout)
        while !condition() {
            if Date() > deadline {
                XCTFail("timed out after \(timeout) s waiting for \(what)")
                throw CancellationError()
            }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
    }
}

/// A TCP port on 127.0.0.1 that completes connections and never answers: an
/// https repository that hangs until the request times out.
final class SilentListener {
    let port: UInt16
    private let fd: Int32

    init() throws {
        let s = socket(AF_INET, SOCK_STREAM, 0)
        guard s >= 0 else { throw POSIXError(.EMFILE) }
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = 0
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        let bound = withUnsafeMutablePointer(to: &addr) { a in
            a.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                bind(s, sa, len) == 0 && listen(s, 16) == 0 && getsockname(s, sa, &len) == 0
            }
        }
        guard bound else {
            close(s)
            throw POSIXError(.EADDRNOTAVAIL)
        }
        fd = s
        port = UInt16(bigEndian: addr.sin_port)
    }

    deinit {
        close(fd)
    }

    var url: String { "https://127.0.0.1:\(port)/" }
}
