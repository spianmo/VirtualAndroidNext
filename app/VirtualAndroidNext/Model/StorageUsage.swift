// SPDX-License-Identifier: GPL-2.0-or-later
//
// Disk space the app uses, measured as allocated bytes (image and disk files
// are sparse), and the space left on the volume.
import Foundation

struct StorageUsage: Equatable, Sendable {
    /// Installed image directory path -> allocated bytes.
    var perImage: [String: UInt64] = [:]
    var instances: UInt64 = 0
    var downloads: UInt64 = 0
    var cache: UInt64 = 0
    /// Space available for important data; nil when unknown.
    var available: UInt64?

    var images: UInt64 { perImage.values.reduce(0, +) }
    var total: UInt64 { images + instances + downloads + cache }

    static func measure(paths: AppPaths, installed: [InstalledImage]) -> StorageUsage {
        var u = StorageUsage()
        for image in installed {
            u.perImage[image.dir.path] = allocatedSize(image.dir)
        }
        u.instances = allocatedSize(paths.instances)
        u.downloads = allocatedSize(paths.downloads)
        u.cache = allocatedSize(paths.cache)
        u.available = availableCapacity(paths.root)
        return u
    }

    static func allocatedSize(_ dir: URL) -> UInt64 {
        let keys: [URLResourceKey] = [.totalFileAllocatedSizeKey, .fileAllocatedSizeKey, .isRegularFileKey]
        guard let e = FileManager.default.enumerator(at: dir, includingPropertiesForKeys: keys) else { return 0 }
        var total: UInt64 = 0
        for case let url as URL in e {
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
