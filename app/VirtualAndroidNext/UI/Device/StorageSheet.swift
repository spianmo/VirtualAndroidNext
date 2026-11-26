// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Storage sheet of the Device tab: the device's storage (its userdata
// disk) grows. The chosen size big, a tick slider from the current size
// (the sizes below it hatched) up to the largest this iPhone's free space
// allows (StorageResize: at most 256 GiB), the disk's use, and the note
// that storage only grows and the larger size applies at the next start.
// Save grows the disk while Android is stopped (the sheet offers Stop;
// StorageResize.refusal decides); the runtime grows Android's filesystem
// at the next start. A grow that did not apply yet, or failed, is shown
// with the runtime's reason in the app's language, and can be cancelled
// (the disk back to what Android can have used, the copy from before it
// deleted) or, after the runtime gave up, tried again. A refusal because a
// snapshot of the device is taken or restored says so.
import SwiftUI

struct StorageSheet: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @Environment(\.dismiss) private var dismiss
    let image: InstalledImage
    @State private var index: Int?
    @State private var saving = false
    @State private var error: String?

    /// The last run could not stop: it holds the disk until the app quits
    private var stuck: Bool { guest.phase == .failed }

    private var usage: InstanceUsage? { model.storage?.perInstance[image.dir.lastPathComponent] }
    private var info: Images.UserdataInfo? { usage?.userdata }

    private var steps: StorageResize.Steps? {
        guard let info, info.exists else { return nil }
        return StorageResize.steps(current: info.size, maximum: StorageResize.maximum(info))
    }

    private func chosen(_ steps: StorageResize.Steps) -> UInt64 {
        steps.sizes[min(steps.sizes.count - 1, max(steps.currentIndex, index ?? steps.currentIndex))]
    }

    /// Save grows the disk to the chosen size (the model's refusal)
    private var savable: Bool {
        guard let steps else { return false }
        return StorageResize.refusal(info, size: chosen(steps), guestActive: guest.isActive) == nil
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
                            .disabled(!savable)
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
            case .pending(let to) where guest.isActive, .retrying(let to, _) where guest.isActive:
                Footnote("Android's storage grows to \(ByteFormat.binaryBytes(to)) once Android has started.")
                    .accessibilityIdentifier("storage.growing")
            case .pending(let to):
                Footnote("The storage grows to \(ByteFormat.binaryBytes(to)) at the next start.")
                    .accessibilityIdentifier("storage.pending")
                pendingActions(info, retry: false)
            case .retrying(let to, let why):
                VStack(alignment: .leading, spacing: 2) {
                    Footnote("Growing to \(ByteFormat.binaryBytes(to)) did not work at the last start; the next start tries again.",
                             color: Theme.warning)
                    Footnote(verbatim: why.text)
                }
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("storage.retrying")
                pendingActions(info, retry: false)
            case .failed(let to, let why):
                VStack(alignment: .leading, spacing: 2) {
                    Footnote("Android's storage did not grow to \(ByteFormat.binaryBytes(to)).", color: Theme.destructive)
                    Footnote(verbatim: why.text)
                }
                .accessibilityElement(children: .combine)
                .accessibilityIdentifier("storage.failed")
                pendingActions(info, retry: true)
            case .fixed:
                Footnote("This Android version encrypts its whole storage, whose size cannot change.",
                         color: Theme.warning)
            case .noRoot:
                Footnote(verbatim: StorageResize.Why.noSu.text, color: Theme.warning)
                    .accessibilityIdentifier("storage.noRoot")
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
            } else if info.fixed || info.noRoot {
                EmptyView()
            } else if steps.sizes.count - 1 == steps.currentIndex {
                Footnote("""
                    This \(UIDevice.current.localizedModel) has too little free space to grow the storage: \
                    \(ByteFormat.binaryBytes(info.margin)) of it stays free.
                    """, color: Theme.warning)
                    .accessibilityIdentifier("storage.noSpace")
            } else {
                Footnote("""
                    Up to \(ByteFormat.binaryBytes(StorageResize.maximum(info))): this \
                    \(UIDevice.current.localizedModel) has \(ByteFormat.binaryBytes(info.available)) free, of which \
                    \(ByteFormat.binaryBytes(info.margin)) stays free even once Android has filled its storage.
                    """)
            }
            if let error {
                Footnote(verbatim: error, color: Theme.destructive)
                    .accessibilityIdentifier("storage.error")
            }
        }
    }

    /// A pending grow: the copy from before it, Cancel and (after the
    /// runtime gave up) Try again, while Android is stopped
    @ViewBuilder
    private func pendingActions(_ info: Images.UserdataInfo, retry: Bool) -> some View {
        if info.grow?.backup == true {
            Footnote("""
                A copy of the storage from before the resize is kept until the resize applies or is cancelled; \
                it takes more space on this \(UIDevice.current.localizedModel) as Android changes its data.
                """)
        }
        HStack(spacing: 8) {
            if retry {
                CapsuleButton("Try again at the next start") { act(.retry) }
                    .disabled(guest.isActive || saving)
                    .accessibilityIdentifier("storage.retry")
            }
            CapsuleButton("Cancel the resize", role: .destructive) { act(.cancel) }
                .disabled(guest.isActive || saving)
                .accessibilityIdentifier("storage.cancelGrow")
        }
    }

    private func save() {
        guard let steps else { return }
        let size = chosen(steps)
        saving = true
        error = nil
        let snapshotting = snapshotBusy
        Task {
            defer { saving = false }
            do {
                try await model.growStorage(image, to: size)
                dismiss()
            } catch {
                self.error = StorageResize.message(for: error, action: .grow, stuck: stuck,
                                                   snapshotting: snapshotting || snapshotBusy)
            }
        }
    }

    /// Try again or cancel; a failure in the sheet's error line
    private func act(_ action: StorageResize.Action) {
        saving = true
        error = nil
        index = nil
        let snapshotting = snapshotBusy
        Task {
            defer { saving = false }
            do {
                switch action {
                case .retry: try await model.retryStorageGrow(image)
                case .cancel: try await model.cancelStorageGrow(image)
                case .grow: break
                }
            } catch {
                self.error = StorageResize.message(for: error, action: action, stuck: stuck,
                                                   snapshotting: snapshotting || snapshotBusy)
            }
        }
    }

    /// A snapshot of the device is taken or restored (it holds the
    /// instance's lock, so the library refuses as busy; a rename or a
    /// delete does not)
    private var snapshotBusy: Bool { model.snapshots.holdsInstanceLock(image) }
}
