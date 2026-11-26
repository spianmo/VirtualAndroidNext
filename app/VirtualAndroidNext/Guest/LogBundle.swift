// SPDX-License-Identifier: GPL-2.0-or-later
//
// A shareable log bundle of a guest: its logs (console.log, logcat.log,
// runtime.log, kernel.log, the runtime's vanrt.conf, the session's
// session.log and the last readback screen.png), the instance's
// boot.json and versions.txt (the application, the system, the renderer,
// the image) in one zip archive. The zip is the coordinated read of a
// directory "for uploading" (NSFileCoordinator), which works on iOS and
// macOS alike. Foundation only.
import Foundation

enum LogBundle {
    /// The files a bundle takes from the log directory, when they exist
    static let logFiles = ["console.log", "logcat.log", "runtime.log", "kernel.log", "vanrt.conf", "command.txt",
                           "session.log", "snapshots.log", "screen.png"]

    struct Versions: Sendable {
        var app: String
        var system: String
        var renderer: String
        var image: String
        var extra: [(String, String)] = []

        var text: String {
            var lines = ["app: \(app)", "system: \(system)", "renderer: \(renderer)", "image: \(image)"]
            lines += extra.map { "\($0.0): \($0.1)" }
            return lines.joined(separator: "\n") + "\n"
        }

        /// The running application's and system's
        static func current(renderer: String, image: String) -> Versions {
            let info = Bundle.main.infoDictionary ?? [:]
            let version = info["CFBundleShortVersionString"] as? String ?? "?"
            let build = info["CFBundleVersion"] as? String ?? "?"
            let name = info["CFBundleName"] as? String ?? ProcessInfo.processInfo.processName
            let os = ProcessInfo.processInfo.operatingSystemVersionString
            return Versions(app: "\(name) \(version) (\(build))", system: os, renderer: renderer, image: image)
        }
    }

    /// Writes the bundle to `destination` (replaced if it exists): the
    /// files under a directory named `name`. Returns the files it took.
    @discardableResult
    static func write(logs: URL, bootJSON: URL?, versions: Versions, name: String,
                      to destination: URL) throws -> [String] {
        let fm = FileManager.default
        let staging = fm.temporaryDirectory.appendingPathComponent("logbundle-\(UUID().uuidString)", isDirectory: true)
        let root = staging.appendingPathComponent(name, isDirectory: true)
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: staging) }
        var taken: [String] = []
        for file in logFiles {
            let src = logs.appendingPathComponent(file)
            if fm.fileExists(atPath: src.path) {
                try fm.copyItem(at: src, to: root.appendingPathComponent(file))
                taken.append(file)
            }
        }
        if let boot = bootJSON, fm.fileExists(atPath: boot.path) {
            try fm.copyItem(at: boot, to: root.appendingPathComponent("boot.json"))
            taken.append("boot.json")
        }
        try Data(versions.text.utf8).write(to: root.appendingPathComponent("versions.txt"))
        taken.append("versions.txt")

        var coordinationError: NSError?
        var copyError: Error?
        NSFileCoordinator().coordinate(readingItemAt: root, options: .forUploading, error: &coordinationError) { zip in
            do {
                if fm.fileExists(atPath: destination.path) { try fm.removeItem(at: destination) }
                try fm.copyItem(at: zip, to: destination)
            } catch {
                copyError = error
            }
        }
        if let e = coordinationError { throw e }
        if let e = copyError { throw e }
        return taken
    }
}
