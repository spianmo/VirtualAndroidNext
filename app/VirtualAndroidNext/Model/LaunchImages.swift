// SPDX-License-Identifier: GPL-2.0-or-later
//
// The image launch arguments of Debug builds, for on-device checks of an
// image the user does not have: -VANInstallImage <package path> installs
// the catalog's image of that path through the library's own path (its
// licence, whose text's SHA-1 -VANLicenseSHA1 must name, as vanimg's
// --accept-license; the download, verification and install of the
// Images tab's Download) and makes it the Device tab's image, so that
// -VANAutoStart boots it; -VANDeleteImage <package path> deletes every
// installed image of that path with its device (AppModel.delete, as the
// Images tab's Delete). Both need -VANDataRoot and act on that root alone:
// without it they are refused (a line of the log), so that a launch never
// deletes or replaces the user's own devices. Each step is a line of
// <logs>/launch-images.log; every wait is bounded.
import Foundation

extension AppModel {
    /// How long the install may take: the catalog, the download and the
    /// install of an image of a few GiB
    nonisolated static let launchInstallLimit: TimeInterval = 3 * 3600

    /// The deletion of -VANDeleteImage, then the install of
    /// -VANInstallImage, once the store is listed, only with -VANDataRoot
    /// (refused without it); true when an install ended with its image the
    /// Device tab's (the auto start may boot it)
    func runLaunchImages() async -> Bool {
        let o = arguments
        guard o.hasLaunchImages else { return false }
        guard o.dataRoot != nil else {
            launchImagesLog("-VANDeleteImage/-VANInstallImage need -VANDataRoot: nothing deleted or installed")  // i18n-verbatim: the log
            return false
        }
        if let path = o.deleteImage {
            let doomed = installed.filter { $0.packagePath == path }
            launchImagesLog("delete \(path): \(doomed.count) installed")  // i18n-verbatim: the log
            for image in doomed {
                delete(image)
                launchImagesLog("deleted \(image.dir.lastPathComponent) and its device: "  // i18n-verbatim: the log
                                + (FileManager.default.fileExists(atPath: image.dir.path) ? "still there" : "gone"))  // i18n-verbatim: the log
            }
        }
        guard let path = o.installImage else { return false }
        let deadline = Date().addingTimeInterval(Self.launchInstallLimit)
        while catalogState != .loaded, Date() < deadline {
            if case .failed(let why) = catalogState {
                launchImagesLog("install \(path): the catalog failed: \(why)")  // i18n-verbatim: the log
                return false
            }
            try? await Task.sleep(for: .seconds(1))
        }
        guard let image = snapshot?.image(path: path) else {
            launchImagesLog("install \(path): not in the catalog")  // i18n-verbatim: the log
            return false
        }
        if let done = installedImage(for: image) {
            launchImagesLog("install \(path): already installed as \(done.dir.lastPathComponent)")  // i18n-verbatim: the log
            selectVMImage(done)
            return true
        }
        guard image.supported else {
            launchImagesLog("install \(path): not supported: \(image.supportReason)")  // i18n-verbatim: the log
            return false
        }
        guard let text = licenseText(for: image) else {
            launchImagesLog("install \(path): no licence text for \(image.licenseID)")  // i18n-verbatim: the log
            return false
        }
        let sha = Images.sha1Hex(text)
        guard let accepted = o.licenseSHA1, accepted.lowercased() == sha else {
            launchImagesLog("install \(path): licence \(image.licenseID) (text SHA-1 \(sha)) not accepted "  // i18n-verbatim: the log
                            + "by -VANLicenseSHA1")  // i18n-verbatim: the log
            return false
        }
        launchImagesLog("install \(path) r\(image.revision): licence \(image.licenseID) accepted, download")  // i18n-verbatim: the log
        acceptLicenseAndDownload(image, licenseText: text)
        var last = ""
        while Date() < deadline {
            if let done = installedImage(for: image) {
                launchImagesLog("install \(path): installed as \(done.dir.lastPathComponent), the Device tab's image")  // i18n-verbatim: the log
                selectVMImage(done)
                return true
            }
            let phase = downloads.jobs[image.id]?.phase
            if case .failed(let message, _) = phase {
                launchImagesLog("install \(path): failed: \(message)")  // i18n-verbatim: the log
                return false
            }
            let now = phase.map(Self.phaseName) ?? "waiting"
            if now != last {
                launchImagesLog("install \(path): \(now)")
                last = now
            }
            try? await Task.sleep(for: .seconds(2))
        }
        launchImagesLog("install \(path): not installed within \(Int(Self.launchInstallLimit)) s")  // i18n-verbatim: the log
        return false
    }

    nonisolated private static func phaseName(_ phase: DownloadPhase) -> String {
        switch phase {
        case .downloading: "downloading"
        case .paused: "paused"
        case .verifying: "verifying"
        case .installing: "installing"
        case .failed: "failed"
        }
    }

    /// A line of <logs>/launch-images.log, with the time
    func launchImagesLog(_ line: String) {
        let fm = FileManager.default
        try? fm.createDirectory(at: paths.logs, withIntermediateDirectories: true)
        let file = paths.logs.appendingPathComponent("launch-images.log")
        let stamp = ISO8601DateFormatter().string(from: Date())
        let data = Data("\(stamp) \(line)\n".utf8)
        if let h = try? FileHandle(forWritingTo: file) {
            defer { try? h.close() }
            _ = try? h.seekToEnd()
            try? h.write(contentsOf: data)
        } else {
            try? data.write(to: file)
        }
    }
}
