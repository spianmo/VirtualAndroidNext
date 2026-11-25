// SPDX-License-Identifier: GPL-2.0-or-later
//
// boot.json, the boot inputs `prepare` writes for the runtime (format 2; keys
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

    /// What the host renderer reports as the framebuffer.
    struct Display: Decodable, Equatable, Sendable {
        var width: Int
        var height: Int
        /// dpi
        var density: Int
        /// Hz
        var vsync: Int
    }

    /// One virtio-serial port of the console device; the id is its position.
    struct ConsolePort: Decodable, Equatable, Sendable, Identifiable {
        var id: Int
        /// Empty: no port name.
        var name: String
        /// An hvc console rather than a generic port.
        var console: Bool
    }

    /// The ranchu board's device switches; the five disks are always present.
    struct Devices: Decodable, Equatable, Sendable {
        var rng: Bool
        var net: Bool
        var battery: Bool
        var sync: Bool
        var rtc: Bool
        var pipe: Bool
        var addressSpace: Bool
        var vsock: Bool
        var console: Bool
        var keyboard: Bool
        var goldfishEvents: Bool
        var touchscreens: Int
        var consolePorts: [ConsolePort]

        enum CodingKeys: String, CodingKey {
            case rng, net, battery, sync, rtc, pipe, vsock, console, keyboard, touchscreens
            case addressSpace = "address_space"
            case goldfishEvents = "goldfish_events"
            case consolePorts = "console_ports"
        }

        /// (boot.json key, present) of every switch, in the contract's order.
        var switches: [(name: String, present: Bool)] {
            [("rng", rng), ("net", net), ("battery", battery), ("sync", sync), ("rtc", rtc), ("pipe", pipe),
             ("address_space", addressSpace), ("vsock", vsock), ("console", console), ("keyboard", keyboard),
             ("goldfish_events", goldfishEvents)]
        }

        var present: [String] { switches.filter(\.present).map(\.name) }
        var absent: [String] { switches.filter { !$0.present }.map(\.name) }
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

    /// Pipe services by class: the graphics services reach the host only
    /// through the goldfish pipe device, every other service through
    /// `services` and, when that fails, `servicesFallback`.
    struct Transport: Decodable, Equatable, Sendable {
        /// The guest's misc device: goldfish_pipe or goldfish_pipe_dprctd.
        var pipeDevice: String
        var graphics: String
        var graphicsServices: [String]
        /// vsock or goldfish_pipe
        var services: String
        /// goldfish_pipe or none
        var servicesFallback: String
        var adb: String
        var binder: String
        var vsockGuestCID: Int
        var vsockHostCID: Int
        var vsockPipePort: Int
        var vsockRefusedPort: Int
        var adbPort: Int

        enum CodingKeys: String, CodingKey {
            case graphics, services, adb, binder
            case pipeDevice = "pipe_device"
            case graphicsServices = "graphics_services"
            case servicesFallback = "services_fallback"
            case vsockGuestCID = "vsock_guest_cid"
            case vsockHostCID = "vsock_host_cid"
            case vsockPipePort = "vsock_pipe_port"
            case vsockRefusedPort = "vsock_refused_port"
            case adbPort = "adb_port"
        }
    }

    static let supportedFormat = 2

    var format: Int
    var profile: String
    var tier: Int
    var apiLevel: String
    var android: String
    var image: Image
    var serial: String
    var ramMiB: Int
    var display: Display
    var devices: Devices
    var kernelCmdline: String
    var initrd: Initrd?
    var propsDelivery: String
    var androidboot: [String: String]
    var qemudProps: [String: String]
    var disks: [Disk]
    var deviceTree: DeviceTree
    var transport: Transport
    var kernelFeatures: [String]
    /// enforcing or permissive, as delivered to the guest.
    var selinux: String
    var bootAnimation: Bool
    /// ro.hw_timeout_multiplier of the debug ramdisk; 0: not set.
    var hwTimeoutMultiplier: Int
    /// adb_debug.prop of the debug ramdisk; empty: no debug ramdisk.
    var debugProps: [String: String]

    enum CodingKeys: String, CodingKey {
        case format, profile, tier, android, image, serial, display, devices, initrd, androidboot, disks
        case transport, selinux
        case apiLevel = "api_level"
        case ramMiB = "ram_mib"
        case kernelCmdline = "kernel_cmdline"
        case propsDelivery = "props_delivery"
        case qemudProps = "qemud_props"
        case deviceTree = "device_tree"
        case kernelFeatures = "kernel_features"
        case bootAnimation = "boot_animation"
        case hwTimeoutMultiplier = "hw_timeout_multiplier"
        case debugProps = "debug_props"
    }

    struct FormatError: LocalizedError {
        var format: Int
        var errorDescription: String? {
            String(localized: "boot.json format \(format) is not supported (expected \(BootPlan.supportedFormat))",
                   comment: "Boot plan error; the file's format and the one read")
        }
    }

    private struct Header: Decodable {
        var format: Int
    }

    /// Reads boot.json of the supported format; another format fails with
    /// FormatError before its keys are looked at.
    static func decode(_ data: Data) throws -> BootPlan {
        let decoder = JSONDecoder()
        let format = try decoder.decode(Header.self, from: data).format
        guard format == supportedFormat else { throw FormatError(format: format) }
        return try decoder.decode(BootPlan.self, from: data)
    }

    static func load(_ url: URL) throws -> BootPlan {
        try decode(Data(contentsOf: url))
    }

    /// androidboot.* properties in key order.
    var sortedAndroidboot: [(key: String, value: String)] {
        androidboot.sorted { $0.key < $1.key }
    }

    /// adb_debug.prop lines in key order.
    var sortedDebugProps: [(key: String, value: String)] {
        debugProps.sorted { $0.key < $1.key }
    }
}
