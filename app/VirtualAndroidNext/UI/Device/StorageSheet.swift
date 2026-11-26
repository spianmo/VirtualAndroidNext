// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Storage sheet of the Device tab: the device's storage (its userdata
// disk) grows. The chosen size big, a tick slider from the current size
// (the sizes below it hatched) up to the largest this iPhone's free space
// allows (StorageResize: at most 256 GiB), the disk's use, and the note
// that storage only grows and the larger size applies at the next start.
// Save grows the disk while Android is stopped (the sheet offers Stop);
// the runtime grows Android's filesystem at the next start. A grow that
// did not apply yet, or failed, is shown with the runtime's reason.
import SwiftUI

struct StorageSheet: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @Environment(\.dismiss) private var dismiss
    let image: InstalledImage
    @State private var index: Int?
    @State private var saving = false
    @State private var error: String?

    private var usage: InstanceUsage? { model.storage?.perInstance[image.dir.lastPathComponent] }
    private var info: Images.UserdataInfo? { usage?.userdata }

    private var steps: StorageResize.Steps? {
        guard let info, info.exists else { return nil }
        return StorageResize.steps(current: info.size, maximum: StorageResize.maximum(info))
    }

    private func chosen(_ steps: StorageResize.Steps) -> UInt64 {
        steps.sizes[min(steps.sizes.count - 1, max(steps.currentIndex, index ?? steps.currentIndex))]
    }

    private var changed: Bool {
        guard let steps else { return false }
        return chosen(steps) > steps.sizes[steps.currentIndex]
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    if let info, let steps {
                        Card {
                            sizeHeader(steps)
                            slider(steps)
                                .padding(.horizontal, Theme.rowPadding)
                            usageRow(info)
                        }
                        notes(info, steps)
                            .padding(.horizontal, Theme.rowPadding + 4)
                    } else {
                        Card {
                            ValueRow(systemImage: "internaldrive.fill", title: "Storage",
                                     value: Text("Made at the first start"))
                        }
                    }
                }
                .padding(16)
            }
            .background(Theme.background)
            .navigationTitle("Resize storage")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") { dismiss() }
                        .accessibilityIdentifier("storage.cancel")
                }
                ToolbarItem(placement: .confirmationAction) {
                    if saving {
                        ProgressView()
                    } else {
                        Button("Save") { save() }
                            .disabled(!changed || guest.isActive)
                            .accessibilityIdentifier("storage.save")
                    }
                }
            }
        }
        .tint(Theme.accentText)
        .presentationDetents([.medium, .large])
        .onAppear { model.refreshStorage() }
    }

    private func sizeHeader(_ steps: StorageResize.Steps) -> some View {
        let size = chosen(steps)
        let current = size == steps.sizes[steps.currentIndex]
        return VStack(spacing: 2) {
            Text(verbatim: ByteFormat.binaryBytes(size))
                .font(.system(size: 44, weight: .bold).monospacedDigit())
                .contentTransition(.numericText())
                .accessibilityIdentifier("storage.size")
            (current ? Text("Current size") : Text("New size"))
                .font(.subheadline)
                .foregroundStyle(.secondary)
        }
        .frame(maxWidth: .infinity)
        .padding(.top, 16)
        .padding(.bottom, 4)
        .accessibilityElement(children: .combine)
    }

    private func slider(_ steps: StorageResize.Steps) -> some View {
        TickSlider(index: Binding(get: { index ?? steps.currentIndex }, set: { index = $0 }),
                   ticks: steps.sizes.indices.map { TickSlider.Tick(label: steps.label($0)) },
                   minimumIndex: steps.currentIndex,
                   accessibilityLabel: Text("Storage size"),
                   valueText: { Text(verbatim: ByteFormat.binaryBytes(steps.sizes[$0])) })
            .disabled(guest.isActive || saving || steps.sizes.count < 2)
            .accessibilityIdentifier("storage.slider")
    }

    private func usageRow(_ info: Images.UserdataInfo) -> some View {
        let used = usage?.userdataAllocated ?? info.allocated
        return VStack(alignment: .leading, spacing: 0) {
            CardDivider()
            ValueRow(systemImage: "internaldrive.fill",
                     title: Text("\(ByteFormat.binaryBytes(used)) of \(ByteFormat.binaryBytes(info.size)) used",
                                 comment: "Device tab: the part of the userdata disk written, of its size"),
                     value: Text("Storage can only grow. The larger size applies at the next start."),
                     progress: usage?.userdataFraction ?? 0, valueIdentifier: "storage.usage")
        }
    }

    @ViewBuilder
    private func notes(_ info: Images.UserdataInfo, _ steps: StorageResize.Steps) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            switch StorageResize.state(info) {
            case .pending(let to):
                Footnote("The storage grows to \(ByteFormat.binaryBytes(to)) at the next start.")
                    .accessibilityIdentifier("storage.pending")
            case .retrying(let to, let why):
                VStack(alignment: .leading, spacing: 2) {
                    Footnote("Growing to \(ByteFormat.binaryBytes(to)) did not work at the last start; the next start tries again.",
                             color: Theme.warning)
                    Footnote(verbatim: why)
                }
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("storage.retrying")
            case .failed(let to, let why):
                VStack(alignment: .leading, spacing: 6) {
                    Footnote("Android's storage did not grow to \(ByteFormat.binaryBytes(to)).", color: Theme.destructive)
                    Footnote(verbatim: why)
                    CapsuleButton("Try again at the next start") { model.retryStorageGrow(image) }
                        .accessibilityIdentifier("storage.retry")
                }
                .accessibilityElement(children: .contain)
                .accessibilityIdentifier("storage.failed")
            case .fixed:
                Footnote("This Android version encrypts its whole storage, whose size cannot change.",
                         color: Theme.warning)
            case .none, .ready:
                EmptyView()
            }
            if guest.isActive {
                VStack(alignment: .leading, spacing: 6) {
                    Footnote("Android is running. Stop it to resize its storage.", color: Theme.warning)
                    CapsuleButton("Stop Android", role: .destructive) { guest.stop() }
                        .disabled(guest.phase == .stopping)
                        .accessibilityIdentifier("storage.stop")
                }
                .accessibilityElement(children: .contain)
            } else if steps.sizes.count - 1 == steps.currentIndex && !info.fixed {
                Footnote("""
                    This \(UIDevice.current.localizedModel) has too little free space to grow the storage: \
                    \(ByteFormat.binaryBytes(info.margin)) of it stays free.
                    """, color: Theme.warning)
                    .accessibilityIdentifier("storage.noSpace")
            } else if !info.fixed {
                Footnote("""
                    Up to \(ByteFormat.binaryBytes(StorageResize.maximum(info))): this \
                    \(UIDevice.current.localizedModel) has \(ByteFormat.binaryBytes(info.available)) free, of which \
                    \(ByteFormat.binaryBytes(info.margin)) stays free.
                    """)
            }
            if let error {
                Footnote(verbatim: error, color: Theme.destructive)
                    .accessibilityIdentifier("storage.error")
            }
        }
    }

    private func save() {
        guard let steps else { return }
        let size = chosen(steps)
        saving = true
        error = nil
        Task {
            defer { saving = false }
            do {
                try await model.growStorage(image, to: size)
                dismiss()
            } catch let e as ImagesError where e.isBusy {
                error = String(localized: "Android is running on this device: stop it first.",
                               comment: "Storage sheet: the disk is in use")
            } catch let e as ImagesError where e.isNoSpace {
                error = String(localized: "Not enough free space: \(e.message)",
                               comment: "Storage sheet; the images library's reason")
            } catch {
                self.error = String(localized: "Cannot resize the storage: \(error.localizedDescription)",
                                    comment: "Storage sheet; the images library's reason")
            }
        }
    }
}
