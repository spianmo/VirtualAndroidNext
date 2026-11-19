// SPDX-License-Identifier: GPL-2.0-or-later
//
// The virtual device: the installed image it boots, its profile tier, the
// boot plan prepared by the images library (kernel command line, initrd,
// disks) and the engine status. This build cannot boot: the kernel and the
// A64 engine are not part of the app yet.
import SwiftUI

struct DeviceView: View {
    @EnvironmentObject private var model: AppModel
    @State private var confirmReset = false

    var body: some View {
        NavigationStack {
            List {
                if let image = model.vmImage {
                    imageSection(image)
                    engineSection
                    planSections(image)
                } else {
                    ContentUnavailableView("No image installed", systemImage: "iphone.slash",
                                           description: Text("Download an image from the Images tab first."))
                        .accessibilityIdentifier("device.noImage")
                    engineSection
                }
            }
            .navigationTitle("Virtual device")
            .confirmationDialog("Reset the device data?", isPresented: $confirmReset, titleVisibility: .visible) {
                Button("Reset userdata, cache and metadata", role: .destructive) {
                    if let image = model.vmImage {
                        Task { await model.prepareBootPlan(for: image, resetData: true) }
                    }
                }
            } message: {
                Text("The next boot starts like a new device.")
            }
        }
    }

    private func imageSection(_ image: InstalledImage) -> some View {
        Section("Image") {
            if model.installed.count > 1 {
                Picker("Image", selection: Binding(
                    get: { image.dir.lastPathComponent },
                    set: { name in
                        if let i = model.installed.first(where: { $0.dir.lastPathComponent == name }) {
                            model.selectVMImage(i)
                        }
                    })) {
                    ForEach(model.installed) { i in
                        Text("API \(i.apiLevel) \(i.tag) r\(i.revision)").tag(i.dir.lastPathComponent)
                    }
                }
            }
            LabeledContent("Android", value: "\(image.android.isEmpty ? "?" : image.android) (API \(image.apiLevel))")
            LabeledContent("Package", value: "\(image.tag) · r\(image.revision)")
            LabeledContent("Profile") {
                HStack {
                    Text(image.profileID.isEmpty ? "none" : image.profileID).font(.body.monospaced())
                    SupportBadge(tier: image.tier)
                }
            }
            if image.tier == 0 {
                Text(image.supportReason).font(.footnote).foregroundStyle(.orange)
            }
        }
    }

    private var engineSection: some View {
        Section("Engine") {
            Label("Engine not available yet", systemImage: "cpu")
                .font(.headline)
                .foregroundStyle(.orange)
                .accessibilityIdentifier("device.engineUnavailable")
            Text("This build contains the image library only. The User-Mode Linux kernel and the A64 userspace "
                 + "engine that run Android are still in development, so the device cannot boot yet. The boot "
                 + "plan below is what they will be given.")
                .font(.footnote)
                .foregroundStyle(.secondary)
            Button {
            } label: {
                Label("Start", systemImage: "play.fill")
            }
            .disabled(true)
            .accessibilityIdentifier("device.start")
        }
    }

    @ViewBuilder
    private func planSections(_ image: InstalledImage) -> some View {
        let state = model.bootPlanImage == image.id ? model.bootPlan : .none
        Section {
            switch state {
            case .none:
                Button("Prepare boot plan") { Task { await model.prepareBootPlan(for: image) } }
                    .disabled(image.tier == 0 || model.profiles == nil)
                    .accessibilityIdentifier("device.prepare")
            case .preparing(let f):
                ProgressView(value: f) { Text("Preparing the boot inputs…") }
            case .failed(let message):
                Text(message).font(.footnote).foregroundStyle(.red)
                    .accessibilityIdentifier("device.prepareError")
                Button("Try again") { Task { await model.prepareBootPlan(for: image) } }
            case .ready:
                Button("Prepare again") { Task { await model.prepareBootPlan(for: image) } }
                Button("Reset device data…", role: .destructive) { confirmReset = true }
            }
        } header: {
            Text("Boot plan")
        } footer: {
            Text("Prepare writes the initrd, the kernel command line and the disks (userdata, cache, metadata) "
                 + "with RAM \(model.settings.ramMiB == 0 ? "from the profile" : ByteFormat.mib(UInt64(model.settings.ramMiB))) "
                 + "and userdata \(model.settings.userdataMiB == 0 ? "from the profile" : ByteFormat.mib(model.settings.userdataMiB)).")
        }
        if case .ready(let plan, let json) = state {
            BootPlanSections(plan: plan, bootJSON: json)
        }
    }
}

struct BootPlanSections: View {
    let plan: BootPlan
    let bootJSON: URL

    var body: some View {
        Section("Device") {
            LabeledContent("Profile", value: "\(plan.profile) (tier \(plan.tier))")
            LabeledContent("RAM", value: ByteFormat.mib(UInt64(plan.ramMiB)))
            LabeledContent("Serial", value: plan.serial)
            LabeledContent("SELinux", value: plan.selinux)
            LabeledContent("Hardware", value: plan.deviceTree.hardware)
            LabeledContent("Boot properties", value: "\(plan.androidboot.count) via \(plan.propsDelivery)")
        }
        Section("Kernel command line") {
            Text(plan.kernelCmdline)
                .font(.caption.monospaced())
                .textSelection(.enabled)
                .accessibilityIdentifier("device.cmdline")
            LabeledContent("Length", value: "\(plan.kernelCmdline.utf8.count) bytes")
        }
        Section("Disks") {
            ForEach(plan.disks) { disk in
                VStack(alignment: .leading, spacing: 2) {
                    HStack {
                        Text("\(disk.slot)  \(disk.role)").font(.body.monospaced())
                        Spacer()
                        Badge(text: disk.readOnly ? "read-only" : "read-write",
                              color: disk.readOnly ? .secondary : .blue)
                    }
                    Text("\(URL(fileURLWithPath: disk.path).lastPathComponent) · virtio-mmio 0x"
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
                LabeledContent("Total", value: ByteFormat.string(initrd.size))
                LabeledContent("Stock ramdisk", value: ByteFormat.string(initrd.ramdiskSize))
                LabeledContent("Modules overlay", value: initrd.overlaySize > 0 ? "\(initrd.overlaySize) bytes" : "none")
                LabeledContent("Bootconfig", value: initrd.bootconfigSize > 0 ? "\(initrd.bootconfigSize) bytes" : "none")
            }
        }
        Section("Transport") {
            LabeledContent("Pipe", value: "\(plan.transport.pipe) (\(plan.transport.pipeDevice))")
            LabeledContent("adb", value: plan.transport.adb)
            LabeledContent("Binder", value: plan.transport.binder)
            if plan.transport.pipe == "vsock" {
                LabeledContent("vsock pipe port", value: "\(plan.transport.vsockPipePort)")
            }
        }
        Section("Boot properties") {
            DisclosureGroup("\(plan.androidboot.count) androidboot properties") {
                ForEach(plan.sortedAndroidboot, id: \.key) { p in
                    VStack(alignment: .leading) {
                        Text(p.key).font(.caption.monospaced())
                        Text(p.value).font(.caption2.monospaced()).foregroundStyle(.secondary)
                    }
                }
            }
            DisclosureGroup("\(plan.kernelFeatures.count) kernel features") {
                Text(plan.kernelFeatures.joined(separator: " ")).font(.caption2.monospaced())
            }
            LabeledContent("boot.json") {
                Text(bootJSON.path).font(.caption2.monospaced()).textSelection(.enabled)
            }
        }
    }
}
