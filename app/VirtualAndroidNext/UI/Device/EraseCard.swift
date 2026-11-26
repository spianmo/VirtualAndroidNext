// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Erase card: the device's data made anew (prepare with
// reset_data: userdata, cache and metadata; the serial number stays, the
// image stays installed, and so do the device's snapshots, which the
// confirmation says when there are any), after a confirmation; not while
// Android runs.
import SwiftUI

/// The Device tab's destructive card: the device's data made anew (its
/// userdata, cache and metadata; the image stays installed)
struct EraseCard: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    let image: InstalledImage
    @State private var confirm = false

    var body: some View {
        let usage = model.storage?.perInstance[image.dir.lastPathComponent]
        let preparing: Bool = {
            if model.bootPlanImage == image.id, case .preparing = model.bootPlan { return true }
            return false
        }()
        Card {
            Button {
                confirm = true
            } label: {
                ValueRow(systemImage: "trash.fill", title: "Erase device…",
                         tile: .destructive) {
                    if let usage {
                        Text(verbatim: ByteFormat.binaryBytes(usage.allocated))
                            .font(.body)
                            .foregroundStyle(.secondary)
                    }
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .disabled(guest.isActive || preparing || usage == nil || model.snapshots.isBusy(image))
            .accessibilityIdentifier("device.erase")
        }
        .confirmationDialog("Erase this device?", isPresented: $confirm, titleVisibility: .visible) {
            Button("Erase device", role: .destructive) {
                Task { await model.erase(image) }
            }
            .accessibilityIdentifier("device.erase.confirm")
            Button("Cancel", role: .cancel) {}
                .accessibilityIdentifier("device.erase.cancel")
        } message: {
            if let count = model.snapshots.listing(for: image)?.snapshots.count, count > 0 {
                Text("Its apps and data are deleted, and Android starts as a new device. The image stays installed, and so do the device's \(count) snapshots: restore one to bring its apps and data back.",
                     comment: "Erase device; the count of the device's snapshots, which stay")
            } else {
                Text("Its apps and data are deleted, and Android starts as a new device. The image stays installed.")
            }
        }
    }
}
