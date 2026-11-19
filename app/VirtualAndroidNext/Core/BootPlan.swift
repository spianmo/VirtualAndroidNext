// SPDX-License-Identifier: GPL-2.0-or-later
//
// boot.json, the boot inputs `prepare` writes for the runtime (format 1; keys
// and types in images/README.md, "boot.json"). The app only displays it.
import Foundation

struct BootPlan: Decodable, Equatable, Sendable {
    struct Image: Decodable, Equatable, Sendable {
        var dir: String
        var package: String
        var revision: Int
        var storeID: String
        var license: String

        enum CodingKeys: String, CodingKey {
            case dir, package, revision, license
            case storeID = "store_id"
        }
    }

    struct Initrd: Decodable, Equatable, Sendable {
        var path: String
        var size: UInt64
        var ramdiskSize: UInt64
        var overlayOffset: UInt64
        var overlaySize: UInt64
        var bootconfigOffset: UInt64
        var bootconfigSize: UInt64

        enum CodingKeys: String, CodingKey {
            case path, size
            case ramdiskSize = "ramdisk_size"
            case overlayOffset = "overlay_offset"
            case overlaySize = "overlay_size"
            case bootconfigOffset = "bootconfig_offset"
            case bootconfigSize = "bootconfig_size"
        }
    }

    struct Disk: Decodable, Equatable, Sendable, Identifiable {
        var id: String { slot }
        var slot: String
        var role: String
        var path: String
        var readOnly: Bool
        var mmio: UInt64

        enum CodingKeys: String, CodingKey {
            case slot, role, path, mmio
            case readOnly = "read_only"
        }
    }

    struct DeviceTree: Decodable, Equatable, Sendable {
        var hardware: String
        var fstab: [String: String]
    }

    struct Transport: Decodable, Equatable, Sendable {
        var pipe: String
        var pipeDevice: String
        var adb: String
        var binder: String
        var vsockGuestCID: Int
        var vsockHostCID: Int
        var vsockPipePort: Int
        var vsockRefusedPort: Int
        var adbPort: Int

        enum CodingKeys: String, CodingKey {
            case pipe, adb, binder
            case pipeDevice = "pipe_device"
            case vsockGuestCID = "vsock_guest_cid"
            case vsockHostCID = "vsock_host_cid"
            case vsockPipePort = "vsock_pipe_port"
            case vsockRefusedPort = "vsock_refused_port"
            case adbPort = "adb_port"
        }
    }

    static let supportedFormat = 1

    var format: Int
    var profile: String
    var tier: Int
    var apiLevel: String
    var android: String
    var image: Image
    var serial: String
    var ramMiB: Int
    var kernelCmdline: String
    var initrd: Initrd?
    var propsDelivery: String
    var androidboot: [String: String]
    var qemudProps: [String: String]
    var disks: [Disk]
    var deviceTree: DeviceTree
    var transport: Transport
    var kernelFeatures: [String]
    var selinux: String

    enum CodingKeys: String, CodingKey {
        case format, profile, tier, android, image, serial, initrd, androidboot, disks, transport, selinux
        case apiLevel = "api_level"
        case ramMiB = "ram_mib"
        case kernelCmdline = "kernel_cmdline"
        case propsDelivery = "props_delivery"
        case qemudProps = "qemud_props"
        case deviceTree = "device_tree"
        case kernelFeatures = "kernel_features"
    }

    struct FormatError: LocalizedError {
        var format: Int
        var errorDescription: String? {
            "boot.json format \(format) is not supported (expected \(BootPlan.supportedFormat))"
        }
    }

    static func load(_ url: URL) throws -> BootPlan {
        let plan = try JSONDecoder().decode(BootPlan.self, from: Data(contentsOf: url))
        guard plan.format == supportedFormat else { throw FormatError(format: plan.format) }
        return plan
    }

    /// androidboot.* properties in key order.
    var sortedAndroidboot: [(key: String, value: String)] {
        androidboot.sorted { $0.key < $1.key }
    }
}
