// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Virtual machine card: the installed image the device
// boots (another one chosen from a menu), Android's state, CPU and memory
// (the System sheet), the resolution (the Resolution sheet), the storage of
// the device's userdata (the Storage sheet grows it), its snapshots (the
// Snapshots sheet) and the boot plan's details (BootPlanView).
import SwiftUI

struct VirtualMachineCard: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    let image: InstalledImage
    let open: (DeviceSheet) -> Void

    var body: some View {
        let device = model.device(for: image)
        let usage = model.storage?.perInstance[image.dir.lastPathComponent]
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader("Virtual machine")
            Card {
                imageRow
                if GuestConfiguration.bundledRuntime() != nil {
                    CardDivider()
                    ValueRow(systemImage: "power", title: "Android", value: DeviceStatus.text(guest),
                             valueIdentifier: "device.guestState")
                }
                CardDivider()
                ValueRow(systemImage: "cpu", title: "CPU and memory", value: systemSummary(device),
                         valueIdentifier: "device.systemSummary") {
                    CapsuleButton("Edit") { open(.system) }
                        .accessibilityIdentifier("device.editSystem")
                }
                CardDivider()
                ValueRow(systemImage: "aspectratio", title: "Resolution", value: resolution,
                         valueIdentifier: "device.resolution") {
                    CapsuleButton("Change") { open(.resolution) }
                        .accessibilityIdentifier("device.changeResolution")
                }
                CardDivider()
                storageRow(usage)
                CardDivider()
                SnapshotsRow(image: image) { open(.snapshots) }
                CardDivider()
                NavigationLink(value: BootPlanRoute(image: image.id)) {
                    DisclosureRowLabel(systemImage: "list.bullet.rectangle", title: "Boot plan", value: planState)
                }
                .buttonStyle(.plain)
                .accessibilityIdentifier("device.details")
            }
            notes(device)
        }
    }

    private var imageRow: some View {
        ValueRow(systemImage: "square.stack.3d.up.fill", title: Text(verbatim: image.versionLabel),
                 value: Text("\(image.tag) · revision \(image.revision)", comment: "Device tab: the image's tag, revision"),
                 tile: image.tier > 0 ? .accent : .warning, valueIdentifier: "device.image") {
            if model.installed.count > 1 {
                Menu {
                    Picker(selection: Binding(
                        get: { image.dir.lastPathComponent },
                        set: { name in
                            if let i = model.installed.first(where: { $0.dir.lastPathComponent == name }) {
                                model.selectVMImage(i)
                            }
                        })) {
                        ForEach(model.installed) { i in
                            Text(verbatim: "\(i.versionLabel) · \(i.tag) r\(i.revision)").tag(i.dir.lastPathComponent)
                        }
                    } label: {
                        Text("Image")
                    }
                } label: {
                    Text("Change")
                }
                .buttonStyle(TintedCapsuleStyle())
                .disabled(guest.isActive)
                .accessibilityIdentifier("device.imagePicker")
            }
        }
    }

    /// The display's size; Fit this screen named
    private var resolution: Text {
        let size = model.settings.display.dimensions
        if model.settings.skin == AppSettings.fitSkin {
            return Text("\(size) · Fit this screen", comment: "Device tab: the fitted display's size")
        }
        return Text(verbatim: size)
    }

    private func systemSummary(_ device: DeviceSettings) -> Text {
        let resources = DeviceResources.current()
        let vcpus = resources.vcpus(device.vcpus)
        let ram = device.ramMiB > 0 ? UInt64(device.ramMiB) : model.profileDefault(image, "ram_mib").map { UInt64($0) }
        let memory = ram.map { ByteFormat.mib($0) } ?? String(localized: "the profile's RAM", comment: "RAM unknown")
        return DeviceStatus.vcpus(vcpus) + Text(verbatim: " · \(memory)")
    }

    @ViewBuilder
    private func storageRow(_ usage: InstanceUsage?) -> some View {
        if let usage, let size = usage.userdataSize, let used = usage.userdataAllocated {
            let state = StorageResize.state(usage.userdata)
            ValueRow(systemImage: "internaldrive.fill", title: "Storage",
                     value: storageValue(used: used, size: size, state: state),
                     progress: usage.userdataFraction ?? 0, valueIdentifier: "device.storage") {
                if StorageResize.offersResize(state) {
                    CapsuleButton("Resize") { open(.storage) }
                        .accessibilityIdentifier("device.resizeStorage")
                }
            }
        } else {
            let mib = model.settings.userdataMiB > 0 ? Int64(model.settings.userdataMiB)
                                                     : model.profileDefault(image, "userdata_mib")
            ValueRow(systemImage: "internaldrive.fill", title: "Storage",
                     value: mib.map { Text("\(ByteFormat.mib(UInt64($0))), made at the first start",
                                           comment: "Device tab: the size of a userdata disk not made yet") }
                         ?? Text("Made at the first start"),
                     valueIdentifier: "device.storage")
        }
    }

    /// The disk's use, and a grow that did not apply yet
    private func storageValue(used: UInt64, size: UInt64, state: StorageResize.State) -> Text {
        let use = ByteFormat.binaryBytes(used), total = ByteFormat.binaryBytes(size)
        switch state {
        case .pending, .retrying:
            return Text("\(use) of \(total) used · grows at the next start",
                        comment: "Device tab: the userdata disk's use; its filesystem grows at the next start")
        case .failed:
            return Text("\(use) of \(total) used · did not grow",
                        comment: "Device tab: the userdata disk's use; the runtime gave up growing it")
        case .none, .fixed, .noRoot, .ready:
            return Text("\(use) of \(total) used",
                        comment: "Device tab: the part of the userdata disk written, of its size")
        }
    }

    private var planState: Text {
        switch model.bootPlanImage == image.id ? model.bootPlan : .none {
        case .none: Text("Not prepared")
        case .preparing: Text("Preparing…")
        case .ready: Text("Prepared")
        case .failed: Text("Failed")
        }
    }

    @ViewBuilder
    private func notes(_ device: DeviceSettings) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            if image.tier == 0 {
                // the images library's reason (SupportReason)
                Footnote(Text("Not supported yet: \(image.localizedSupportReason)"), color: Theme.warning)
            }
            if let conflict = LaunchOptionNotes.conflict(model.settings, apiMajor: image.apiMajor) {
                Footnote(verbatim: conflict, color: Theme.warning)
                    .accessibilityIdentifier("device.launchConflict")
            }
            if guest.phase == .failed {
                // what went wrong (GuestFailure: the app's words, the
                // runtime's or the prepare's own under them) under the
                // app's own line
                VStack(alignment: .leading, spacing: 2) {
                    Footnote("Android failed. Show Android has the details and the log bundle.", color: Theme.destructive)
                    if let failure = guest.status.failure {
                        Footnote(verbatim: failure.title())
                        if let detail = failure.detail { Footnote(verbatim: detail) }
                    }
                }
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("device.failure")
            }
            if guest.isActive {
                Footnote("Changes apply at the next start.")
            }
        }
        .padding(.horizontal, Theme.rowPadding + 4)
    }
}

/// Android's state on the Device tab
@MainActor
enum DeviceStatus {
    /// "4 vCPUs" (plural variations in the catalog)
    static func vcpus(_ n: Int) -> Text {
        Text("\(n) vCPUs", comment: "A vCPU count")
    }

    static func text(_ guest: GuestSession) -> Text {
        switch guest.phase {
        case .stopped:
            // the kernel's exit status when it was not a power-off's
            if case .halted = guest.status { Text(verbatim: guest.status.text()) } else { Text("Stopped") }
        case .starting: Text("Starting…")
        case .booting(let run): run > 1 ? Text("Booting (run \(run))…") : Text("Booting…")
        case .running:
            if let s = guest.bootSeconds {
                Text("Running · booted in \(Int(s.rounded())) s", comment: "Android's state; seconds to boot")
            } else {
                Text("Running")
            }
        case .rebooting: Text("Rebooting…")
        case .stopping: Text("Stopping…")
        case .failed: Text("Failed")
        }
    }
}
