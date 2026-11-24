// SPDX-License-Identifier: GPL-2.0-or-later
//
// The virtual device: the installed image it boots, its profile tier,
// Start and Stop of the guest in this process (GuestSession; the running
// guest is GuestScreen) with its state, the host's peripherals the
// instance may offer (per-instance switches, taken at the next start) and
// what the running guest got, its keyboard (the iOS keyboard or the
// image's own, at once), and the boot plan prepared by the images
// library (display, board devices, pipe transports, kernel command line,
// initrd, disks, launch options). A build without the guest's frameworks
// says so and cannot start.
import SwiftUI

struct DeviceView: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    /// Shows the running guest (GuestScreen)
    var openGuest: () -> Void = {}
    @State private var confirmReset = false

    var body: some View {
        NavigationStack {
            List {
                if let image = model.vmImage {
                    imageSection(image)
                    guestSection(image)
                    peripheralsSection(image)
                    keyboardSection(image)
                    planSections(image)
                } else {
                    ContentUnavailableView("No image installed", systemImage: "iphone.slash",
                                           description: Text("Download an image from the Images tab first."))
                        .accessibilityIdentifier("device.noImage")
                    guestSection(nil)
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

    private func guestSection(_ image: InstalledImage?) -> some View {
        let hasGuest = GuestConfiguration.bundledRuntime() != nil
        return Section {
            if !hasGuest {
                Label("No guest in this build", systemImage: "cpu")
                    .font(.headline)
                    .foregroundStyle(.orange)
                    .accessibilityIdentifier("device.engineUnavailable")
                Text("This build does not contain the kernel, the A64 engine and the renderer that run Android "
                     + "(a build whose core has no guest for this SDK: app/scripts/build-core.sh --runtime).")
                    .font(.footnote)
                    .foregroundStyle(.secondary)
            } else {
                LabeledContent("State") {
                    Text(guest.detail).lineLimit(2).accessibilityIdentifier("device.guestState")
                }
                if let s = guest.bootSeconds {
                    LabeledContent("Boot", value: String(format: "%.0f s", s))
                }
            }
            if hasGuest, guest.isActive || guest.phase == .failed {
                Button {
                    openGuest()
                } label: {
                    Label("Show Android", systemImage: "rectangle.portrait.on.rectangle.portrait")
                }
                .accessibilityIdentifier("device.show")
            }
            if hasGuest, guest.isActive {
                Button(role: .destructive) {
                    guest.stop()
                } label: {
                    Label("Stop", systemImage: "stop.fill")
                }
                .disabled(guest.phase == .stopping)
                .accessibilityIdentifier("device.stop")
            } else {
                Button {
                    if let image {
                        model.startGuest(image, session: guest)
                        openGuest()
                    }
                } label: {
                    Label("Start", systemImage: "play.fill")
                }
                .disabled(!hasGuest || image == nil || image?.tier == 0 || model.profiles == nil
                          || bootPlanBusy(image))
                .accessibilityIdentifier("device.start")
            }
        } header: {
            Text("Android")
        } footer: {
            if hasGuest {
                Text("Start prepares the boot inputs with the launch options of Settings (the device's data "
                     + "is kept) and boots Android in this app. Keep the app in front while Android runs; Stop "
                     + "cuts its power, as pulling a plug.")
            }
        }
    }

    /// The instance's switches (README.md, Host bridges)
    private func peripheralsSection(_ image: InstalledImage) -> some View {
        Section {
            Toggle("Camera", isOn: peripheral(image, \.camera))
                .accessibilityIdentifier("device.peripheral.camera")
            Toggle("Microphone", isOn: peripheral(image, \.microphone))
                .accessibilityIdentifier("device.peripheral.microphone")
            Toggle("Location", isOn: peripheral(image, \.location))
                .accessibilityIdentifier("device.peripheral.location")
            Toggle("Network", isOn: peripheral(image, \.network))
                .accessibilityIdentifier("device.peripheral.network")
            if guest.isActive, let plan = guest.peripheralPlan {
                LabeledContent("This run") {
                    Text(plan.summary).font(.footnote).multilineTextAlignment(.trailing)
                }
                .accessibilityIdentifier("device.peripheral.plan")
                ForEach(plan.notes, id: \.self) { note in
                    Text(note).font(.footnote).foregroundStyle(.orange)
                }
            }
        } header: {
            Text("Host peripherals")
        } footer: {
            Text("Each change takes effect at the next start. Before the boot the app asks for the camera, the "
                 + "microphone and the location the switches allow; without them the guest shows its own test "
                 + "camera, records silence or gets no fix. The motion sensors and the battery always reach the "
                 + "guest; the network waits for the guest's Wi-Fi.")
        }
    }

    /// The instance's keyboard (README.md, Keyboard): at once, the running
    /// guest's too
    private func keyboardSection(_ image: InstalledImage) -> some View {
        let instance = image.dir.lastPathComponent
        return Section {
            GuestKeyboardPicker(selection: Binding(
                get: { model.keyboard(for: instance) ?? .ios },
                set: { model.setKeyboard($0, for: instance, session: guest) }))
                .accessibilityIdentifier("device.keyboard")
        } header: {
            Text("Keyboard")
        } footer: {
            Text("Chinese and other non-Latin input only through the iOS keyboard.")
        }
    }

    private func peripheral(_ image: InstalledImage,
                            _ key: WritableKeyPath<GuestPeripheralSwitches, Bool> & Sendable) -> Binding<Bool> {
        Binding(get: { model.peripherals(for: image)[keyPath: key] },
                set: { on in
                    var s = model.peripherals(for: image)
                    s[keyPath: key] = on
                    model.setPeripherals(s, for: image)
                })
    }

    private func bootPlanBusy(_ image: InstalledImage?) -> Bool {
        guard let image, model.bootPlanImage == image.id, case .preparing = model.bootPlan else { return false }
        return true
    }

    @ViewBuilder
    private func planSections(_ image: InstalledImage) -> some View {
        let state = model.bootPlanImage == image.id ? model.bootPlan : .none
        Section {
            // Not twice: a failed prepare with the conflict names it already
            // (LaunchOptionNotes.failure).
            if let conflict = LaunchOptionNotes.conflict(model.settings, apiMajor: image.apiMajor),
               state.failureMessage?.contains(conflict) != true {
                Label(conflict, systemImage: "exclamationmark.triangle")
                    .font(.footnote)
                    .foregroundStyle(.orange)
                    .accessibilityIdentifier("device.launchConflict")
            }
            switch state {
            case .none:
                Button("Prepare boot plan") { Task { await model.prepareBootPlan(for: image) } }
                    .disabled(image.tier == 0 || model.profiles == nil || guest.isActive)
                    .accessibilityIdentifier("device.prepare")
            case .preparing(let f):
                ProgressView(value: f) { Text("Preparing the boot inputs…") }
            case .failed(let message):
                Text(message).font(.footnote).foregroundStyle(.red)
                    .accessibilityIdentifier("device.prepareError")
                Button("Try again") { Task { await model.prepareBootPlan(for: image) } }
                    .disabled(guest.isActive)
            case .ready:
                // never under a running guest: prepare writes its disks
                Button("Prepare again") { Task { await model.prepareBootPlan(for: image) } }
                    .disabled(guest.isActive)
                Button("Reset device data…", role: .destructive) { confirmReset = true }
                    .disabled(guest.isActive)
            }
        } header: {
            Text("Boot plan")
        } footer: {
            Text("Prepare writes the initrd, the kernel command line and the disks (userdata, cache, metadata) "
                 + "with RAM \(model.settings.ramMiB == 0 ? "from the profile" : ByteFormat.mib(UInt64(model.settings.ramMiB))), "
                 + "userdata \(model.settings.userdataMiB == 0 ? "from the profile" : ByteFormat.mib(model.settings.userdataMiB)) "
                 + "and the launch options of Settings: \(Self.launchSummary(model.settings)).")
        }
        if case .ready(let plan, let json) = state {
            BootPlanSections(plan: plan, bootJSON: json, imageTag: image.tag)
        }
    }

    static func launchSummary(_ s: AppSettings) -> String {
        var parts = [s.display.title, s.bootAnimation ? "boot animation on" : "no boot animation"]
        if s.selinuxPermissive {
            parts.append("SELinux permissive (bring-up)")
        }
        if s.hwTimeoutMultiplier > 0 {
            parts.append("timeout multiplier \(s.hwTimeoutMultiplier)")
        }
        return parts.joined(separator: ", ")
    }
}

struct BootPlanSections: View {
    let plan: BootPlan
    let bootJSON: URL
    /// The installed image's primary tag.
    let imageTag: String

    var body: some View {
        let selinuxNote = LaunchOptionNotes.selinux(delivered: plan.selinux, imageTag: imageTag)
        Section("Device") {
            LabeledContent("Profile", value: "\(plan.profile) (tier \(plan.tier))")
            LabeledContent("RAM", value: ByteFormat.mib(UInt64(plan.ramMiB)))
            LabeledContent("Serial", value: plan.serial)
            // boot.json's `selinux` is the mode as delivered.
            LabeledContent("SELinux (delivered)") {
                HStack {
                    Text(plan.selinux)
                    if selinuxNote != nil {
                        Badge(text: "ignored", color: .secondary)
                    } else if plan.selinux == "permissive" {
                        Badge(text: "bring-up", color: .orange)
                    }
                }
            }
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier("device.selinux")
            if let selinuxNote {
                Text(selinuxNote)
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                    .accessibilityIdentifier("device.selinuxNote")
            }
            LabeledContent("Hardware", value: plan.deviceTree.hardware)
            LabeledContent("Boot properties", value: "\(plan.androidboot.count) via \(plan.propsDelivery)")
        }
        Section("Display") {
            LabeledContent("Size", value: "\(plan.display.width) × \(plan.display.height)")
                .accessibilityIdentifier("device.display")
            LabeledContent("Density", value: "\(plan.display.density) dpi")
            LabeledContent("Refresh", value: "\(plan.display.vsync) Hz")
            LabeledContent("Boot animation", value: plan.bootAnimation ? "on" : "off")
                .accessibilityIdentifier("device.bootAnimation")
        }
        Section("Board devices") {
            LabeledContent("Present") {
                Text(plan.devices.present.joined(separator: " ")).font(.caption.monospaced())
            }
            if !plan.devices.absent.isEmpty {
                LabeledContent("Absent") {
                    Text(plan.devices.absent.joined(separator: " ")).font(.caption.monospaced())
                }
            }
            LabeledContent("Touchscreens", value: "\(plan.devices.touchscreens)")
            if plan.devices.console {
                DisclosureGroup("\(plan.devices.consolePorts.count) console ports") {
                    ForEach(plan.devices.consolePorts) { port in
                        LabeledContent("Port \(port.id)", value: Self.describe(port))
                            .font(.caption.monospaced())
                    }
                }
            }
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
                LabeledContent("Overlay", value: initrd.overlaySize > 0 ? "\(initrd.overlaySize) bytes" : "none")
                LabeledContent("Bootconfig", value: initrd.bootconfigSize > 0 ? "\(initrd.bootconfigSize) bytes" : "none")
            }
        }
        Section("Transport") {
            LabeledContent("Graphics", value: "\(plan.transport.graphics) (/dev/\(plan.transport.pipeDevice))")
                .accessibilityIdentifier("device.transport.graphics")
            LabeledContent("Graphics services") {
                Text(plan.transport.graphicsServices.joined(separator: " ")).font(.caption.monospaced())
            }
            LabeledContent("Other services", value: Self.servicesDescription(plan.transport))
                .accessibilityIdentifier("device.transport.services")
            LabeledContent("Fallback", value: plan.transport.servicesFallback)
            LabeledContent("adb", value: plan.transport.adb == "vsock"
                           ? "vsock port \(plan.transport.adbPort)" : plan.transport.adb)
            if plan.transport.services == "vsock" || plan.transport.adb == "vsock" {
                LabeledContent("vsock CIDs", value: "guest \(plan.transport.vsockGuestCID), host \(plan.transport.vsockHostCID)")
                LabeledContent("Refused port", value: "\(plan.transport.vsockRefusedPort)")
            }
            LabeledContent("Binder", value: plan.transport.binder)
        }
        Section("Debug ramdisk") {
            LabeledContent("Timeout multiplier",
                           value: plan.hwTimeoutMultiplier > 0 ? "\(plan.hwTimeoutMultiplier)" : "not set")
                .accessibilityIdentifier("device.hwTimeoutMultiplier")
            if plan.debugProps.isEmpty {
                Text("None: the image's own properties apply.").font(.footnote).foregroundStyle(.secondary)
            } else {
                DisclosureGroup("\(plan.debugProps.count) adb_debug.prop lines") {
                    ForEach(plan.sortedDebugProps, id: \.key) { p in
                        Text("\(p.key)=\(p.value)").font(.caption2.monospaced())
                    }
                }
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

    static func describe(_ port: BootPlan.ConsolePort) -> String {
        switch (port.console, port.name.isEmpty) {
        case (true, true): return "console"
        case (true, false): return "console \(port.name)"
        case (false, _): return port.name.isEmpty ? "port" : port.name
        }
    }

    static func servicesDescription(_ t: BootPlan.Transport) -> String {
        t.services == "vsock" ? "vsock port \(t.vsockPipePort)" : "\(t.services) (/dev/\(t.pipeDevice))"
    }
}
