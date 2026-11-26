// SPDX-License-Identifier: GPL-2.0-or-later
//
// The transfers of the settings sheet's queue (README.md, Guest screen:
// the file browser; GuestTransfers.swift): the browser's floating bar has
// their button (the count of those not ended and the running one's
// progress; once all ended a check, or a warning when one failed), which
// lists them in a sheet of their own: In Progress (the running one with
// its progress, then the queued ones in their order) and Finished (done,
// failed with why, cancelled; the newest first), a cancel on each one that
// takes it, and Clear for the finished ones.
import SwiftUI

/// The floating bar's button of the transfers
struct GuestTransfersButton: View {
    @ObservedObject var transfers: GuestTransferQueue
    var action: () -> Void

    private var unfinished: Int { transfers.unfinished.count }
    private var failed: Bool {
        transfers.items.contains { if case .failed = $0.state { true } else { false } }
    }

    var body: some View {
        Button(action: action) {
            HStack(spacing: 6) {
                icon
                if unfinished > 0 {
                    Text(verbatim: "\(unfinished)")
                        .monospacedDigit()
                }
            }
            .font(.subheadline.weight(.semibold))
            .padding(.horizontal, 14)
            .frame(minHeight: Theme.minimumTarget)
        }
        .modifier(GlassCapsule())
        .accessibilityLabel(Text("Transfers"))
        .accessibilityValue(value)
        // while one is queued or runs, the identifier of the progress (the
        // UI tests wait for its end)
        .accessibilityIdentifier(unfinished > 0 ? "guest.files.progress" : "guest.files.transfers")
    }

    @ViewBuilder
    private var icon: some View {
        if unfinished > 0 {
            if let f = transfers.running?.progress.fraction {
                ZStack {
                    Circle().stroke(Color.secondary.opacity(0.3), lineWidth: 3)
                    Circle()
                        .trim(from: 0, to: f)
                        .stroke(Theme.accentText, style: StrokeStyle(lineWidth: 3, lineCap: .round))
                        .rotationEffect(.degrees(-90))
                }
                .frame(width: 18, height: 18)
            } else {
                ProgressView()
                    .controlSize(.small)
            }
        } else {
            Image(systemName: failed ? "exclamationmark.triangle.fill" : "checkmark.circle.fill")
                .foregroundStyle(failed ? Theme.warning : Color.green)
        }
    }

    private var value: Text {
        if unfinished > 0 {
            let count = Text("\(unfinished) in progress")
            guard let r = transfers.running else { return count }
            return count + Text(verbatim: ", ") + Text(verbatim: r.progress.name + ": " + GuestTransferText.status(r))
        }
        return failed ? Text("Some did not finish") : Text("All done")
    }
}

/// The transfers listed
struct GuestTransfersView: View {
    @ObservedObject var transfers: GuestTransferQueue
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            content
                .navigationTitle(Text("Transfers"))
                .navigationBarTitleDisplayMode(.inline)
                .toolbar {
                    ToolbarItem(placement: .topBarLeading) {
                        Button("Clear") { transfers.clearEnded() }
                            .disabled(!transfers.items.contains(where: \.ended))
                            .accessibilityIdentifier("guest.transfers.clear")
                    }
                    ToolbarItem(placement: .confirmationAction) {
                        Button {
                            dismiss()
                        } label: {
                            Image(systemName: "checkmark")
                        }
                        .accessibilityLabel(Text("Done"))
                        .accessibilityIdentifier("guest.transfers.done")
                    }
                }
        }
    }

    @ViewBuilder
    private var content: some View {
        let unfinished = transfers.unfinished
        let ended = Array(transfers.items.filter(\.ended).reversed())
        if transfers.items.isEmpty {
            ContentUnavailableView("No transfers", systemImage: "arrow.up.arrow.down")
                .accessibilityIdentifier("guest.transfers.empty")
        } else {
            List {
                if !unfinished.isEmpty {
                    Section {
                        ForEach(unfinished) { row($0) }
                    } header: {
                        Text("In Progress")
                    }
                }
                if !ended.isEmpty {
                    Section {
                        ForEach(ended) { row($0) }
                    } header: {
                        Text("Finished")
                    }
                }
            }
            .listStyle(.insetGrouped)
            .accessibilityIdentifier("guest.transfers.list")
        }
    }

    private func row(_ item: GuestTransferQueue.Item) -> some View {
        HStack(spacing: Theme.tileSpacing) {
            IconTile(systemImage: symbol(item.progress.kind), style: item.state == .running ? .accent : .neutral)
            VStack(alignment: .leading, spacing: 4) {
                Text(verbatim: item.progress.name)
                    .lineLimit(1)
                    .truncationMode(.middle)
                if item.state == .running {
                    if let f = item.progress.fraction {
                        ProgressView(value: f)
                    } else {
                        ProgressView(value: 0.5).hidden().overlay(alignment: .leading) {
                            ProgressView().controlSize(.small)
                        }
                    }
                }
                Text(verbatim: GuestTransferText.status(item))
                    .font(.footnote)
                    .foregroundStyle(failed(item) ? Theme.warning : Color.secondary)
                    .lineLimit(3)
                if case .failed(let e) = item.state, let detail = e.detail {
                    Text(verbatim: detail)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(3)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            if item.cancellable {
                Button {
                    transfers.cancel(item.id)
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .font(.title3)
                        .foregroundStyle(.secondary)
                        .frame(minWidth: Theme.minimumTarget, minHeight: Theme.minimumTarget)
                }
                .buttonStyle(.borderless)
                .accessibilityLabel(Text("Cancel “\(item.progress.name)”"))
                .accessibilityIdentifier("guest.transfers.cancel." + item.progress.name)
            }
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("guest.transfers.item." + item.progress.name)
    }

    private func failed(_ item: GuestTransferQueue.Item) -> Bool {
        if case .failed = item.state { return true }
        return false
    }

    private func symbol(_ kind: GuestTransfer.Kind) -> String {
        switch kind {
        case .importing: "square.and.arrow.down"
        case .exporting: "square.and.arrow.up"
        case .installing: "arrow.down.app"
        case .deleting: "trash"
        }
    }
}
