// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Snapshots sheet of the Device tab (the Virtual machine card's
// Snapshots row): take a snapshot of the device's storage (named, the date
// by default; Android, when it runs, is stopped first, a power cut as Stop
// is, which the question says), the list of snapshots (name, date, size; a
// clone's size with what only it holds), and per snapshot Restore
// (confirmed: the device's current storage is replaced), Rename and Delete
// (confirmed). One operation at a time, with its progress; a failure in
// plain words (DeviceSnapshots). The footnotes say what a snapshot holds
// (not the running state), the space the snapshots hold and the free space
// (a warning when little is left: the device's changes of shared blocks
// need new space), that snapshots follow the device's Backup switch, stay
// at Erase and go with the image. The Snapshots row warns of little free
// space too.
import SwiftUI

struct SnapshotsSheet: View {
    @EnvironmentObject private var model: AppModel
    @EnvironmentObject private var guest: GuestSession
    @Environment(\.dismiss) private var dismiss
    let image: InstalledImage

    @State private var askName = false
    @State private var newName = ""
    @State private var restoring: DeviceSnapshot?
    @State private var deleting: DeviceSnapshot?
    @State private var renaming: DeviceSnapshot?
    @State private var renameText = ""

    private var snapshots: DeviceSnapshots { model.snapshots }
    private var listing: DeviceSnapshots.Listing? { snapshots.listing(for: image) }
    /// Android runs this device
    private var running: Bool {
        guest.isActive && guest.configuration?.image == image.dir.lastPathComponent
    }
    private var busy: Bool { snapshots.running != nil }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    Card {
                        takeRow
                        if let r = snapshots.running, r.instance == image.dir.lastPathComponent,
                           r.kind == .taking || r.kind == .restoring {
                            CardDivider()
                            progressRow(r)
                        }
                    }
                    list
                    notes
                        .padding(.horizontal, Theme.rowPadding + 4)
                }
                .padding(16)
            }
            .background(Theme.background)
            .navigationTitle("Snapshots")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                        .disabled(busy)
                        .accessibilityIdentifier("snapshots.done")
                }
            }
        }
        .tint(Theme.accentText)
        .presentationDetents([.medium, .large])
        .interactiveDismissDisabled(busy)
        .task { await snapshots.reload(image) }
        // take: the name (the date by default)
        .alert("Take a snapshot", isPresented: $askName) {
            TextField("Name", text: $newName)
                .accessibilityIdentifier("snapshots.take.name")
            Button("Take snapshot") {
                let name = newName
                Task { await snapshots.take(image, name: name, session: guest) }
            }
            .accessibilityIdentifier("snapshots.take.confirm")
            Button("Cancel", role: .cancel) {}
        } message: {
            if running {
                Text("Android is stopped first, as Stop does: its power is cut, as pulling a phone's battery would. What apps have not saved yet is lost, from the device and from the snapshot. To keep it, power Android off from its own power menu first (Hold the power key).")
            } else {
                Text("The snapshot holds the device's storage, its apps and data, as they are now.")
            }
        }
        // restore: the device's storage is replaced
        .confirmationDialog("Restore this snapshot?", isPresented: Binding(
            get: { restoring != nil }, set: { if !$0 { restoring = nil } }), titleVisibility: .visible,
                            presenting: restoring) { s in
            Button("Restore", role: .destructive) {
                Task { await snapshots.restore(image, id: s.id, session: guest) }
            }
            .accessibilityIdentifier("snapshots.restore.confirm")
            Button("Cancel", role: .cancel) {}
        } message: { s in
            if running {
                Text("The device's current storage is replaced by “\(s.name)”: its apps and data as they are now are lost. Android is stopped first. Take a snapshot first to keep them.",
                     comment: "Snapshots: restore while Android runs; the snapshot's name")
            } else {
                Text("The device's current storage is replaced by “\(s.name)”: its apps and data as they are now are lost. Take a snapshot first to keep them.",
                     comment: "Snapshots: restore; the snapshot's name")
            }
        }
        // delete
        .confirmationDialog("Delete this snapshot?", isPresented: Binding(
            get: { deleting != nil }, set: { if !$0 { deleting = nil } }), titleVisibility: .visible,
                            presenting: deleting) { s in
            Button("Delete snapshot", role: .destructive) {
                Task { await snapshots.delete(image, id: s.id) }
            }
            .accessibilityIdentifier("snapshots.delete.confirm")
            Button("Cancel", role: .cancel) {}
        } message: { s in
            Text("“\(s.name)” is deleted. The device's current storage stays as it is.",
                 comment: "Snapshots: delete; the snapshot's name")
        }
        // rename
        .alert("Rename snapshot", isPresented: Binding(
            get: { renaming != nil }, set: { if !$0 { renaming = nil } }), presenting: renaming) { s in
            TextField("Name", text: $renameText)
                .accessibilityIdentifier("snapshots.rename.name")
            Button("Rename") {
                let name = renameText
                Task { await snapshots.rename(image, id: s.id, to: name) }
            }
            .disabled(renameText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
            .accessibilityIdentifier("snapshots.rename.confirm")
            Button("Cancel", role: .cancel) {}
        }
        // a failure in plain words
        .alert(snapshots.problem?.title ?? "", isPresented: Binding(
            get: { snapshots.problem != nil }, set: { if !$0 { model.snapshots.problem = nil } })) {
            Button("OK", role: .cancel) {}
        } message: {
            Text(verbatim: snapshots.problem?.message ?? "")
        }
    }

    private var takeRow: some View {
        ValueRow(systemImage: "camera.viewfinder", title: "Take snapshot",
                 value: running ? Text("Android is stopped first") : Text("Of the device's storage as it is now"),
                 valueIdentifier: "snapshots.takeState") {
            CapsuleButton("Take") {
                newName = DeviceSnapshots.defaultName()
                askName = true
            }
            .disabled(busy)
            .accessibilityIdentifier("snapshots.take")
        }
    }

    private func progressRow(_ r: DeviceSnapshots.Running) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            (r.kind == .taking ? Text("Taking the snapshot…") : Text("Restoring the snapshot…"))
                .font(.subheadline)
                .foregroundStyle(.secondary)
            ProgressView(value: r.fraction)
                .accessibilityIdentifier("snapshots.progress")
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 10)
    }

    @ViewBuilder
    private var list: some View {
        if let listing, !listing.snapshots.isEmpty {
            SectionHeader("Snapshots of this device")
            Card {
                ForEach(Array(listing.snapshots.enumerated()), id: \.element.id) { i, s in
                    if i > 0 { CardDivider() }
                    row(s, index: i, own: listing.own[s.id])
                }
            }
        } else if let error = listing?.error {
            Footnote(Text("The snapshots cannot be read: \(error)", comment: "Snapshots; the library's message"),
                     color: Theme.destructive)
                .padding(.horizontal, Theme.rowPadding + 4)
        } else if listing != nil {
            Card {
                ValueRow(systemImage: "clock.arrow.circlepath", title: "No snapshots",
                         value: Text("Take one before you try something you may want to undo."),
                         valueIdentifier: "snapshots.none")
            }
        }
    }

    private func row(_ s: DeviceSnapshot, index: Int, own: UInt64?) -> some View {
        let date = s.created.formatted(date: .abbreviated, time: .shortened)
        let size = DeviceSnapshots.sizeText(s, own: own)
        return ValueRow(systemImage: "clock.arrow.circlepath", title: Text(verbatim: s.name),
                        value: Text(verbatim: "\(date)\n\(size)"),
                        valueIdentifier: "snapshots.row.\(index)") {
            Menu {
                Button {
                    restoring = s
                } label: {
                    Label("Restore…", systemImage: "arrow.uturn.backward")
                }
                .accessibilityIdentifier("snapshots.restore")
                Button {
                    renameText = s.name
                    renaming = s
                } label: {
                    Label("Rename…", systemImage: "pencil")
                }
                .accessibilityIdentifier("snapshots.rename")
                Button(role: .destructive) {
                    deleting = s
                } label: {
                    Label("Delete…", systemImage: "trash")
                }
                .accessibilityIdentifier("snapshots.delete")
            } label: {
                Text("Edit")
            }
            .buttonStyle(TintedCapsuleStyle())
            .disabled(busy)
            .accessibilityIdentifier("snapshots.menu.\(index)")
        }
    }

    private var notes: some View {
        VStack(alignment: .leading, spacing: 6) {
            Footnote("""
                A snapshot holds the device's storage, its apps and data, as Android left it when it stopped. \
                Restored, Android starts from it as after a stop; what was running, open apps and memory, is not kept.
                """)
            if listing?.cloning ?? true {
                Footnote("""
                    A snapshot shares its space with the device: it takes room only as the device changes afterwards. \
                    Its size is what it holds; its own part is what deleting it frees.
                    """)
            }
            if let listing, listing.sharesBlocks, let free = listing.available {
                let held = ByteFormat.string(listing.pinned), freeText = ByteFormat.string(free)
                if DeviceSnapshots.lowSpace(listing) {
                    Footnote(Text("Only \(freeText) are free, and the snapshots hold \(held) of their own. What the device changes after a snapshot needs new space: once the storage is full, Android's writes fail and its data can be damaged. Delete a snapshot or other data.",
                                  comment: "Snapshots: little free space; the free bytes, the snapshots' own bytes"),
                             color: Theme.destructive)
                        .accessibilityIdentifier("snapshots.lowSpace")
                } else {
                    Footnote(Text("The snapshots hold \(held) of their own; \(freeText) are free. What the device changes after a snapshot needs new space: once the storage is full, Android's writes fail.",
                                  comment: "Snapshots: the snapshots' own bytes, the free bytes"))
                }
            }
            Footnote("""
                Snapshots are kept with the device's data: Back up device data includes them, Erase device keeps them, \
                and deleting the Android image deletes them.
                """)
        }
    }
}

/// The Virtual machine card's Snapshots row: none, or how many and the
/// newest one's date, and a warning when little free space is left
/// (DeviceSnapshots.lowSpace); Manage opens the Snapshots sheet
struct SnapshotsRow: View {
    @EnvironmentObject private var model: AppModel
    let image: InstalledImage
    let manage: () -> Void

    var body: some View {
        let listing = model.snapshots.listing(for: image)
        let summary = Text(verbatim: DeviceSnapshots.summary(listing))
        ValueRow(systemImage: "clock.arrow.circlepath", title: "Snapshots",
                 value: DeviceSnapshots.lowSpace(listing)
                     ? summary + Text(verbatim: "\n")
                         + Text("Little free space: Android's writes can fail").foregroundStyle(Theme.destructive)
                     : summary,
                 valueIdentifier: "device.snapshots") {
            CapsuleButton("Manage") { manage() }
                .accessibilityIdentifier("device.manageSnapshots")
        }
        .task(id: image.id) { model.snapshots.refresh(image) }
    }
}
