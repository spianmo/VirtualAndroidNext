// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the settings sheet presents from its root for its Apps section and
// the file browser (README.md, Guest screen: Apps and the file browser):
// the document picker and the share sheet. A presentation hung on a row of
// the sheet's Form ends when the Form reloads that row (the statistics',
// once a second), so the rows and the browser ask the root
// (guestSheetPresentations). It holds the sheet's queue of transfers
// (GuestTransfers.swift: the browser's imports, exports and folder
// deletes, the installs of both sections), which ends with the sheet; while
// a transfer is queued or runs (busy) a swipe does not close the sheet,
// and its Done and the browser's Done ask first, as closing ends them.
import Combine
import SwiftUI
import UniformTypeIdentifiers

/// A document picker for one of the sheet's sections, and what the picked
/// files are for
struct GuestPickRequest: Identifiable {
    let id = UUID()
    let types: [UTType]
    var multiple = false
    let picked: ([URL]) -> Void
}

/// Files for the share sheet; `ended` runs once it closed (the exported
/// copies removed)
struct GuestShareRequest: Identifiable {
    let id = UUID()
    let urls: [URL]
    var ended: () -> Void = {}
}

@MainActor
final class GuestSheetPresenter: ObservableObject {
    @Published var picker: GuestPickRequest?
    @Published var shared: GuestShareRequest? {
        didSet { if let shared { showing = shared } }
    }
    /// A transfer is queued or runs
    @Published private(set) var busy = false
    /// What leaving does once the user said so (leave(_:))
    @Published var pendingLeave: (() -> Void)?
    /// The sheet's transfers (the browser's and the Apps section's)
    let transfers = GuestTransferQueue()
    private var showing: GuestShareRequest?
    private var watch: AnyCancellable?

    init() {
        watch = transfers.$items
            .map { items in items.contains { !$0.ended } }
            .removeDuplicates()
            .sink { [weak self] busy in
                MainActor.assumeIsolated { self?.busy = busy }
            }
    }

    /// Closes the sheet (`action`): at once, or once the user confirmed it
    /// while a transfer is queued or runs
    func leave(_ action: @escaping () -> Void) {
        if busy { pendingLeave = action } else { action() }
    }

    fileprivate func shareEnded() {
        showing?.ended()
        showing = nil
    }
}

extension View {
    /// The sheet root's presentations for its sections (GuestSheetPresenter)
    func guestSheetPresentations(_ presenter: GuestSheetPresenter) -> some View {
        modifier(GuestSheetPresentations(presenter: presenter))
    }
}

private struct GuestSheetPresentations: ViewModifier {
    @ObservedObject var presenter: GuestSheetPresenter

    func body(content: Content) -> some View {
        content
            .interactiveDismissDisabled(presenter.busy)
            .sheet(item: $presenter.picker) { request in
                GuestDocumentPicker(types: request.types, multiple: request.multiple, picked: request.picked)
                    .ignoresSafeArea()
            }
            .sheet(item: $presenter.shared, onDismiss: { presenter.shareEnded() }) { request in
                ActivityView(items: request.urls)
            }
            .confirmationDialog(Text("Stop the transfers?"),
                                isPresented: Binding(get: { presenter.pendingLeave != nil },
                                                     set: { if !$0 { presenter.pendingLeave = nil } }),
                                titleVisibility: .visible) {
                Button("Stop", role: .destructive) {
                    let action = presenter.pendingLeave
                    presenter.pendingLeave = nil
                    action?()
                }
                .accessibilityIdentifier("guest.files.leave.confirm")
            } message: {
                Text("Closing ends the transfers in progress and the queued ones. An install Android has already begun may still finish there.")
            }
    }
}
