// SPDX-License-Identifier: GPL-2.0-or-later
//
// The System sheet of the Device tab: the device's vCPUs (1 to the host's
// cores, at most 8; the runtime's default) and guest RAM (2 to 8 GiB in
// 512 MiB steps, the profile's default among them), each a tick slider; RAM
// sizes that fit the memory the app may use now with little to spare are
// orange, those the runtime would lower or refuse red (DeviceResources;
// not marked while Android runs, which holds that memory); the notes give
// sizes in the slider's GiB. Save stores them in the device's settings;
// they apply at the next start.
import SwiftUI

struct SystemSheet: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @Environment(\.dismiss) private var dismiss
    @Environment(\.dynamicTypeSize) private var typeSize
    let image: InstalledImage
    private let measured = DeviceResources.current()
    @State private var vcpus: UInt32 = 0
    @State private var ramMiB: UInt32 = 0
    @State private var initial: DeviceSettings?

    private var host: String { UIDevice.current.localizedModel }

    /// The image's own RAM (the profile's default), what 0 gives
    private var defaultRam: UInt64 {
        model.profileDefault(image, "ram_mib").map { UInt64(max(0, $0)) } ?? 4096
    }

    /// The slider's sizes: the steps, the image's default and the device's
    /// own size among them
    private var ramChoices: [UInt64] {
        let own = initial.map { UInt64($0.ramMiB) }.flatMap { $0 > 0 ? $0 : nil }
        return Array(Set(DeviceResources.ramSteps + [defaultRam] + (own.map { [$0] } ?? []))).sorted()
    }

    /// The host's resources; while Android runs the memory it holds is not
    /// available, so sizes are not marked then
    private var resources: DeviceResources {
        guest.isActive ? DeviceResources(cores: measured.cores, availableMiB: nil) : measured
    }

    /// A guest RAM size: "4 GiB", "2.5 GiB"; a size off the 512 MiB steps in MiB
    private static func size(_ mib: UInt64) -> String {
        mib % 512 == 0 ? ByteFormat.binaryBytes(mib << 20) : ByteFormat.mib(mib)
    }

    private var shownRam: UInt64 { ramMiB == 0 ? defaultRam : UInt64(ramMiB) }

    private var shownVcpus: Int {
        let r = resources.vcpuRange
        return min(r.upperBound, max(r.lowerBound, resources.vcpus(vcpus)))
    }

    private var changed: Bool {
        guard let initial else { return false }
        return initial.vcpus != vcpus || initial.ramMiB != ramMiB
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    Card {
                        processor
                        CardDivider()
                        memory
                    }
                    notes
                        .padding(.horizontal, Theme.rowPadding + 4)
                }
                .padding(16)
            }
            .background(Theme.background)
            .navigationTitle("System")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") { dismiss() }
                        .accessibilityIdentifier("system.cancel")
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") {
                        var d = model.device(for: image)
                        d.vcpus = vcpus
                        d.ramMiB = ramMiB
                        model.setDevice(d, for: image)
                        dismiss()
                    }
                    .disabled(!changed)
                    .accessibilityIdentifier("system.save")
                }
            }
        }
        .tint(Theme.accentText)
        .presentationDetents([.medium, .large])
        .onAppear {
            guard initial == nil else { return }
            let d = model.device(for: image)
            initial = d
            vcpus = d.vcpus
            ramMiB = d.ramMiB
        }
    }

    private var processor: some View {
        let lower = resources.vcpuRange.lowerBound
        return VStack(alignment: .leading, spacing: 8) {
            header(systemImage: "cpu", title: "Processor", value: DeviceStatus.vcpus(shownVcpus),
                   isDefault: vcpus == 0, identifier: "system.vcpus.value")
            TickSlider(index: Binding(get: { shownVcpus - lower }, set: { vcpus = UInt32(lower + $0) }),
                       ticks: resources.vcpuRange.map { TickSlider.Tick(label: "\($0)") },
                       accessibilityLabel: Text("Processor"),
                       valueText: { DeviceStatus.vcpus(lower + $0) })
                .accessibilityIdentifier("system.vcpus")
            noteLayout {
                Footnote("Cores of this \(host): \(resources.cores). Default: \(resources.defaultVcpus).",
                         color: .secondary)
                if vcpus != 0 {
                    CapsuleButton("Use the default") { vcpus = 0 }
                        .accessibilityIdentifier("system.vcpus.default")
                }
            }
        }
        .padding(Theme.rowPadding)
    }

    private var memory: some View {
        let choices = ramChoices
        let index = choices.firstIndex(of: shownRam) ?? 0
        return VStack(alignment: .leading, spacing: 8) {
            header(systemImage: "memorychip", title: "Memory", value: Text(verbatim: Self.size(shownRam)),
                   isDefault: ramMiB == 0, identifier: "system.memory.value")
            // whole GiB labelled (bare numbers: the unit is in the value)
            TickSlider(index: Binding(get: { index }, set: { ramMiB = UInt32(choices[$0]) }),
                       ticks: choices.map {
                           TickSlider.Tick(label: $0 % 1024 == 0 ? "\($0 / 1024)" : nil, level: level($0))
                       },
                       accessibilityLabel: Text("Memory"),
                       valueText: { Text(verbatim: Self.size(choices[$0])) })
                .accessibilityIdentifier("system.memory")
            noteLayout {
                memoryNote
                if ramMiB != 0 {
                    CapsuleButton("Use the default") { ramMiB = 0 }
                        .accessibilityIdentifier("system.memory.default")
                }
            }
        }
        .padding(Theme.rowPadding)
    }

    private func level(_ mib: UInt64) -> TickSlider.Level {
        switch resources.memoryLevel(mib) {
        case .normal: .normal
        case .warning: .warning
        case .danger: .danger
        }
    }

    @ViewBuilder
    private var memoryNote: some View {
        let fitted = resources.fittedRam(shownRam)
        switch resources.memoryLevel(shownRam) {
        case .danger where fitted == 0:
            Footnote("This \(host) leaves the app too little memory to start Android now.", color: Theme.danger)
                .accessibilityIdentifier("system.memory.note")
        case .danger:
            Footnote("More than the runtime can give now: Android would start with \(ByteFormat.gibibytes(mib: fitted)).",
                     color: Theme.danger)
                .accessibilityIdentifier("system.memory.note")
        case .warning:
            Footnote("""
                Close to the most the runtime gives now: a busy Android can bring the app near the memory \
                limit of iOS, which then ends it.
                """, color: Theme.warning)
                .accessibilityIdentifier("system.memory.note")
        case .normal:
            Footnote("The image's default: \(Self.size(defaultRam)).")
        }
    }

    private var notes: some View {
        VStack(alignment: .leading, spacing: 6) {
            if guest.isActive {
                Footnote("Android is running and holds its memory, so the sizes are not marked now.")
            } else if let available = resources.availableMiB, let most = resources.mostMiB {
                if most > 0 {
                    Footnote("""
                        This \(host) leaves the app about \(ByteFormat.gibibytes(mib: available)) now. The runtime \
                        keeps \(ByteFormat.gibibytes(mib: DeviceResources.runtimeMarginMiB)) of it for the renderer, \
                        the engine and the host, so Android starts with at most \(ByteFormat.gibibytes(mib: most)).
                        """)
                } else {
                    Footnote("""
                        This \(host) leaves the app about \(ByteFormat.gibibytes(mib: available)) now: Android \
                        needs \(ByteFormat.gibibytes(mib: DeviceResources.runtimeMinimumMiB)) and the runtime \
                        \(ByteFormat.gibibytes(mib: DeviceResources.runtimeMarginMiB)) beside it.
                        """)
                }
            } else {
                Footnote("iOS sets the app no memory limit here (the Simulator): every size fits.")
            }
            Footnote("Changes apply at the next start.")
        }
    }

    /// A note and its action side by side; at accessibility text sizes
    /// the action under the note
    private var noteLayout: AnyLayout {
        typeSize.isAccessibilitySize ? AnyLayout(VStackLayout(alignment: .leading, spacing: 8))
                                     : AnyLayout(HStackLayout(alignment: .center))
    }

    /// The tile, the title and the value in a line; at accessibility text
    /// sizes the value under them
    private func header(systemImage: String, title: LocalizedStringKey, value: Text, isDefault: Bool,
                        identifier: String) -> some View {
        let stacked = typeSize.isAccessibilitySize
        let layout = stacked ? AnyLayout(VStackLayout(alignment: .leading, spacing: 6))
                             : AnyLayout(HStackLayout(spacing: Theme.tileSpacing))
        return layout {
            HStack(spacing: Theme.tileSpacing) {
                IconTile(systemImage: systemImage)
                Text(title).font(.body)
            }
            if !stacked { Spacer(minLength: 8) }
            HStack(spacing: Theme.tileSpacing) {
                if isDefault {
                    Badge("Default", color: Theme.accentText)
                }
                value
                    .font(.title3.weight(.semibold).monospacedDigit())
            }
        }
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier(identifier)
    }
}
