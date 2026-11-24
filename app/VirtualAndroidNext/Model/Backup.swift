// SPDX-License-Identifier: GPL-2.0-or-later
//
// What iCloud and computer backups of the host device take of the app's
// data: an instance directory when its device includes it (the Device
// tab's Backup card), never the image store (it can be downloaded again)
// nor the guest's logs. The flag is the file system's backup exclusion
// (URLResourceValues.isExcludedFromBackup), which covers a directory's
// whole tree.
import Foundation

enum BackupExclusion {
    /// Sets the exclusion of one item that exists.
    static func set(_ url: URL, excluded: Bool) throws {
        var values = URLResourceValues()
        values.isExcludedFromBackup = excluded
        var u = url
        try u.setResourceValues(values)
    }

    /// Marks every instance directory below `paths.instances` as its
    /// device's settings say (excluded unless the device includes it), and
    /// the store and the logs excluded. Instances that do not exist yet get
    /// theirs when they are made (AppModel applies this after a prepare).
    static func apply(paths: AppPaths, settings: AppSettings) {
        try? set(paths.store, excluded: true)
        try? set(paths.logs, excluded: true)
        let fm = FileManager.default
        guard let names = try? fm.contentsOfDirectory(atPath: paths.instances.path) else { return }
        for name in names {
            let dir = paths.instances.appendingPathComponent(name, isDirectory: true)
            var isDir: ObjCBool = false
            guard fm.fileExists(atPath: dir.path, isDirectory: &isDir), isDir.boolValue else { continue }
            try? set(dir, excluded: !settings.device(name).includeInBackup)
        }
    }
}
