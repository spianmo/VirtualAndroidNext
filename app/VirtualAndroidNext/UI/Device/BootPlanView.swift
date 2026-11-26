// SPDX-License-Identifier: GPL-2.0-or-later
//
// The boot plan of the Device tab's image (its Boot plan row): prepare
// (images library) writes the instance's boot inputs with the current
// settings and the screen reads boot.json back: the profile and tier, the
// SELinux mode as delivered, the display, the board devices, the kernel
// command line, the disks, the initrd, the transports, the debug ramdisk
// and the boot properties. Prepare is not offered while a guest runs (it
// writes the disks).
import SwiftUI

struct BootPlanView: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    let image: InstalledImage

    var body: some View {
        let state = model.bootPlanImage == image.id ? model.bootPlan : .none
        List {
            Section {
                // Not twice: a failed prepare with the conflict names it already
                // (LaunchOptionNotes.failure).
                if let conflict = LaunchOptionNotes.conflict(model.settings, apiMajor: image.apiMajor),
                   state.failureMessage?.contains(conflict) != true {
                    Label { Text(verbatim: conflict) } icon: { Image(systemName: "exclamationmark.triangle") }
                        .font(.footnote)
                        .foregroundStyle(Theme.warning)
                }
                switch state {
                case .none:
                    Button("Prepare boot plan") { Task { await model.prepareBootPlan(for: image) } }
                        .disabled(image.tier == 0 || model.profiles == nil || guest.isActive)
                        .accessibilityIdentifier("device.prepare")
                case .preparing(let f):
                    ProgressView(value: f) { Text("Preparing the boot inputs…") }
                case .failed(let message):
                    Text(verbatim: message).font(.footnote).foregroundStyle(Theme.danger)
                        .accessibilityIdentifier("device.prepareError")
                    Button("Try again") { Task { await model.prepareBootPlan(for: image) } }
                        .disabled(guest.isActive)
                case .ready:
                    Button("Prepare again") { Task { await model.prepareBootPlan(for: image) } }
                        .disabled(guest.isActive)
                        .accessibilityIdentifier("device.prepareAgain")
                }
            } footer: {
                Text("""
                    Prepare writes the initrd, the kernel command line and the disks (userdata, cache, \
                    metadata) with the device's settings and the boot options of Settings; Start prepares \
                    too. The device's data is kept.
                    """)
            }
            if case .ready(let plan, let json) = state {
                BootPlanSections(plan: plan, bootJSON: json, imageTag: image.tag,
                                 bootAnimationNote: LaunchOptionNotes.bootAnimation(settings: model.settings,
                                                                                    delivered: plan.bootAnimation))
            }
        }
        .navigationTitle("Boot plan")
        .navigationBarTitleDisplayMode(.inline)
    }
}

struct BootPlanSections: View {
    let plan: BootPlan
    let bootJSON: URL
    /// The installed image's primary tag.
    let imageTag: String
    /// Why the plan keeps a boot animation Settings turned off
    /// (LaunchOptionNotes.bootAnimation), nil when it does not.
    var bootAnimationNote: String?

    var body: some View {
        let selinuxNote = LaunchOptionNotes.selinux(delivered: plan.selinux, imageTag: imageTag)
        Section("Device") {
            LabeledContent("Profile") {
                Text("\(plan.profile) (tier \(plan.tier))", comment: "Boot plan: profile and its tier")
            }
            LabeledContent("RAM") { Text(verbatim: ByteFormat.mib(UInt64(plan.ramMiB))) }
            LabeledContent("Serial") { Text(verbatim: plan.serial) }
            // boot.json's `selinux` is the mode as delivered.
            LabeledContent("SELinux (delivered)") {
                HStack {
                    Text(verbatim: plan.selinux)
                    if selinuxNote != nil {
                        Badge("ignored", color: .secondary)
                    } else if plan.selinux == "permissive" {
                        Badge("bring-up", color: Theme.warning)
                    }
                }
            }
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier("device.selinux")
            if let selinuxNote {
                Text(verbatim: selinuxNote)
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                    .accessibilityIdentifier("device.selinuxNote")
            }
            LabeledContent("Hardware") { Text(verbatim: plan.deviceTree.hardware) }
            LabeledContent("Boot properties") {
                Text("\(plan.androidboot.count) via \(plan.propsDelivery)", comment: "Boot plan: count and delivery")
            }
        }
        Section("Display") {
            LabeledContent("Size") { Text(verbatim: "\(plan.display.width) × \(plan.display.height)") }
                .accessibilityIdentifier("device.display")
            LabeledContent("Density") { Text("\(plan.display.density) dpi", comment: "Display density") }
            LabeledContent("Refresh") { Text("\(plan.display.vsync) Hz", comment: "Display refresh rate") }
            LabeledContent("Boot animation") { plan.bootAnimation ? Text("On") : Text("Off") }
                .accessibilityIdentifier("device.bootAnimation")
            if let bootAnimationNote {
                Text(verbatim: bootAnimationNote)
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                    .accessibilityIdentifier("device.bootAnimationNote")
            }
        }
        Section("Board devices") {
            LabeledContent("Present") {
                Text(verbatim: plan.devices.present.joined(separator: " ")).font(.caption.monospaced())
            }
            if !plan.devices.absent.isEmpty {
                LabeledContent("Absent") {
                    Text(verbatim: plan.devices.absent.joined(separator: " ")).font(.caption.monospaced())
                }
            }
            LabeledContent("Touchscreens") { Text(verbatim: "\(plan.devices.touchscreens)") }
            if plan.devices.console {
                DisclosureGroup {
                    ForEach(plan.devices.consolePorts) { port in
                        LabeledContent {
                            Text(verbatim: Self.describe(port))
                        } label: {
                            Text("Port \(port.id)", comment: "Boot plan: a console port's number")
                        }
                        .font(.caption.monospaced())
                    }
                } label: {
                    Text("\(plan.devices.consolePorts.count) console ports", comment: "Boot plan: a count")
                }
            }
        }
        Section("Kernel command line") {
            Text(verbatim: plan.kernelCmdline)
                .font(.caption.monospaced())
                .textSelection(.enabled)
                .accessibilityIdentifier("device.cmdline")
            LabeledContent("Length") {
                Text("\(plan.kernelCmdline.utf8.count) bytes", comment: "Boot plan: a length in bytes")
            }
        }
        Section("Disks") {
            ForEach(plan.disks) { disk in
                VStack(alignment: .leading, spacing: 2) {
                    HStack {
                        Text(verbatim: "\(disk.slot)  \(disk.role)").font(.body.monospaced())
                        Spacer()
                        if disk.readOnly {
                            Badge("read-only", color: .secondary)
                        } else {
                            Badge("read-write", color: .blue)
                        }
                    }
                    // i18n-verbatim: the next line is technical
                    Text(verbatim: "\(URL(fileURLWithPath: disk.path).lastPathComponent) · virtio-mmio 0x"  // i18n-verbatim
                         + String(disk.mmio, radix: 16))
                        .font(.caption.monospaced())
                        .foregroundStyle(.secondary)
                }
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("device.disk.\(disk.slot)")
            }
        }
        if let initrd = plan.initrd {
            Section("Initrd") {
                LabeledContent("Total") { Text(verbatim: ByteFormat.string(initrd.size)) }
                LabeledContent("Stock ramdisk") { Text(verbatim: ByteFormat.string(initrd.ramdiskSize)) }
                LabeledContent("Overlay") { bytesOrNone(initrd.overlaySize) }
                LabeledContent("Bootconfig") { bytesOrNone(initrd.bootconfigSize) }
            }
        }
        Section("Transport") {
            LabeledContent("Graphics") {
                Text(verbatim: "\(plan.transport.graphics) (/dev/\(plan.transport.pipeDevice))")
            }
            .accessibilityIdentifier("device.transport.graphics")
            LabeledContent("Graphics services") {
                Text(verbatim: plan.transport.graphicsServices.joined(separator: " ")).font(.caption.monospaced())
            }
            LabeledContent("Other services") { Text(verbatim: Self.servicesDescription(plan.transport)) }
                .accessibilityIdentifier("device.transport.services")
            LabeledContent("Fallback") { Text(verbatim: plan.transport.servicesFallback) }
            LabeledContent("adb") {
                if plan.transport.adb == "vsock" {
                    Text("vsock port \(plan.transport.adbPort)", comment: "Boot plan: a vsock port")
                } else {
                    Text(verbatim: plan.transport.adb)
                }
            }
            if plan.transport.services == "vsock" || plan.transport.adb == "vsock" {
                LabeledContent("vsock CIDs") {
                    Text("guest \(plan.transport.vsockGuestCID), host \(plan.transport.vsockHostCID)",
                         comment: "Boot plan: the guest's and the host's vsock CIDs")
                }
                LabeledContent("Refused port") { Text(verbatim: "\(plan.transport.vsockRefusedPort)") }
            }
            LabeledContent("Binder") { Text(verbatim: plan.transport.binder) }
        }
        Section("Debug ramdisk") {
            LabeledContent("Timeout multiplier") {
                if plan.hwTimeoutMultiplier > 0 {
                    Text(verbatim: "\(plan.hwTimeoutMultiplier)")
                } else {
                    Text("not set")
                }
            }
            .accessibilityIdentifier("device.hwTimeoutMultiplier")
            if plan.debugProps.isEmpty {
                Text("None: the image's own properties apply.").font(.footnote).foregroundStyle(.secondary)
            } else {
                DisclosureGroup {
                    ForEach(plan.sortedDebugProps, id: \.key) { p in
                        Text(verbatim: "\(p.key)=\(p.value)").font(.caption2.monospaced())
                    }
                } label: {
                    Text("\(plan.debugProps.count) adb_debug.prop lines", comment: "Boot plan: a count")
                }
            }
        }
        Section("Boot properties") {
            DisclosureGroup {
                ForEach(plan.sortedAndroidboot, id: \.key) { p in
                    VStack(alignment: .leading) {
                        Text(verbatim: p.key).font(.caption.monospaced())
                        Text(verbatim: p.value).font(.caption2.monospaced()).foregroundStyle(.secondary)
                    }
                }
            } label: {
                Text("\(plan.androidboot.count) androidboot properties", comment: "Boot plan: a count")
            }
            DisclosureGroup {
                Text(verbatim: plan.kernelFeatures.joined(separator: " ")).font(.caption2.monospaced())
            } label: {
                Text("\(plan.kernelFeatures.count) kernel features", comment: "Boot plan: a count")
            }
            LabeledContent("boot.json") {
                Text(verbatim: bootJSON.path).font(.caption2.monospaced()).textSelection(.enabled)
            }
        }
    }

    private func bytesOrNone(_ n: UInt64) -> Text {
        n > 0 ? Text("\(n) bytes", comment: "Boot plan: a length in bytes") : Text("none")
    }

    /// A console port: the kernel's console or a port, by its name (the
    /// device's, data) when it has one
    static func describe(_ port: BootPlan.ConsolePort) -> String {
        switch (port.console, port.name.isEmpty) {
        case (true, true):
            return String(localized: "console", comment: "Boot plan: the console port of the kernel's console")
        case (true, false):
            return String(localized: "console \(port.name)",
                          comment: "Boot plan: the console port of the kernel's console; the port's name")
        case (false, _):
            return port.name.isEmpty ? String(localized: "port", comment: "Boot plan: a console port without a name")
                : port.name
        }
    }

    static func servicesDescription(_ t: BootPlan.Transport) -> String {
        // the transport's own terms
        t.services == "vsock" ? "vsock port \(t.vsockPipePort)" : "\(t.services) (/dev/\(t.pipeDevice))"  // i18n-verbatim
    }
}
