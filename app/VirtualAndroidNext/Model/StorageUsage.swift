// SPDX-License-Identifier: GPL-2.0-or-later
//
// Disk space the app uses, measured as allocated bytes (image and disk files
// are sparse), and the space left on the volume.
import Foundation

/// One virtual device's data on disk (its instance directory)
struct InstanceUsage: Equatable, Sendable {
    /// Allocated bytes of the instance directory without its snapshots
    var allocated: UInt64 = 0
    /// The bytes only its snapshots hold (a clone shares the rest with the
    /// device's files; a copy's allocated bytes where the system cannot
    /// tell)
    var snapshots: UInt64 = 0
    /// userdata.img's size (its file length) and the bytes allocated to
    /// it (what the guest wrote: the file is sparse); nil before the first
    /// prepare made it
    var userdataSize: UInt64?
    var userdataAllocated: UInt64?
    /// The images library's view of the disk: its pending grow, the
    /// largest size it may grow to now (StorageResize); nil when it cannot
    /// be read
    var userdata: Images.UserdataInfo?

    /// The part of the userdata disk in use, 0...1; nil without one
    var userdataFraction: Double? {
        guard let size = userdataSize, size > 0, let used = userdataAllocated else { return nil }
        return min(1, Double(used) / Double(size))
    }

    static func measure(_ dir: URL) -> InstanceUsage {
        var u = InstanceUsage()
        let snapshots = dir.appendingPathComponent("snapshots", isDirectory: true)
        u.allocated = StorageUsage.allocatedSize(dir, skipping: [snapshots])
        if let list = try? Snapshots.list(instance: dir) {
            for s in list {
                let usage = try? Snapshots.usage(instance: dir, id: s.id)
                u.snapshots += usage?.own ?? usage?.allocated ?? s.allocated
            }
        }
        let userdata = dir.appendingPathComponent("userdata.img")
        let keys: Set<URLResourceKey> = [.fileSizeKey, .totalFileAllocatedSizeKey, .fileAllocatedSizeKey]
        if let v = try? userdata.resourceValues(forKeys: keys), let size = v.fileSize {
            u.userdataSize = UInt64(size)
            u.userdataAllocated = UInt64(v.totalFileAllocatedSize ?? v.fileAllocatedSize ?? 0)
        }
        u.userdata = try? Images.userdataInfo(instance: dir)
        return u
    }
}

struct StorageUsage: Equatable, Sendable {
    /// Installed image directory path -> allocated bytes.
    var perImage: [String: UInt64] = [:]
    /// Instance directory name (the installed image's) -> its usage, for
    /// the instances of installed images that exist
    var perInstance: [String: InstanceUsage] = [:]
    var instances: UInt64 = 0
    var downloads: UInt64 = 0
    var cache: UInt64 = 0
    /// Space available for important data; nil when unknown.
    var available: UInt64?

    var images: UInt64 { perImage.values.reduce(0, +) }
    var total: UInt64 { images + instances + downloads + cache }

    static func measure(paths: AppPaths, installed: [InstalledImage]) -> StorageUsage {
        var u = StorageUsage()
        let fm = FileManager.default
        for image in installed {
            u.perImage[image.dir.path] = allocatedSize(image.dir)
            let instance = paths.instance(for: image)
            if fm.fileExists(atPath: instance.path) {
                u.perInstance[instance.lastPathComponent] = InstanceUsage.measure(instance)
            }
        }
        // the instances' snapshots counted by what only they hold (their
        // clones' shared blocks are the devices')
        let measured = u.perInstance.keys.map { paths.instances.appendingPathComponent($0, isDirectory: true) }
        u.instances = allocatedSize(paths.instances,
                                    skipping: measured.map { $0.appendingPathComponent("snapshots", isDirectory: true) })
            + u.perInstance.values.reduce(0) { $0 + $1.snapshots }
        u.downloads = allocatedSize(paths.downloads)
        u.cache = allocatedSize(paths.cache)
        u.available = availableCapacity(paths.root)
        return u
    }

    /// Allocated bytes of the files below `dir`, without the directories
    /// `skipping`
    static func allocatedSize(_ dir: URL, skipping: [URL] = []) -> UInt64 {
        let keys: [URLResourceKey] = [.totalFileAllocatedSizeKey, .fileAllocatedSizeKey, .isRegularFileKey]
        guard let e = FileManager.default.enumerator(at: dir, includingPropertiesForKeys: keys) else { return 0 }
        let skipped = Set(skipping.map { $0.standardizedFileURL.path })
        var total: UInt64 = 0
        for case let url as URL in e {
            if !skipped.isEmpty, skipped.contains(url.standardizedFileURL.path) {
                e.skipDescendants()
                continue
            }
            guard let v = try? url.resourceValues(forKeys: Set(keys)), v.isRegularFile == true else { continue }
            total += UInt64(v.totalFileAllocatedSize ?? v.fileAllocatedSize ?? 0)
        }
        return total
    }

    static func availableCapacity(_ url: URL) -> UInt64? {
        guard let v = try? url.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey]),
              let n = v.volumeAvailableCapacityForImportantUsage else {
            return nil
        }
        return UInt64(max(0, n))
    }

    /// A rough need for downloading and installing an archive: the archive
    /// plus its unpacked files (about three times the archive).
    static func spaceNeeded(for image: CatalogImage) -> UInt64 {
        image.size * 4
    }
}
