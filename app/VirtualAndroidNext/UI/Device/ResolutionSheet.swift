// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Resolution sheet of the Device tab: the display size and density
// Android is given (the setting `skin`), for every device at its next
// start. Which displays it offers, the choice of a skin and how a choice is
// stored are the three functions at the end (`skins`, `choice(for:)`,
// `store(_:)`).
import SwiftUI

struct ResolutionSheet: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.dismiss) private var dismiss
    @State private var skin: String?

    var body: some View {
        let selected = skin ?? model.settings.skin
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    Card {
                        ForEach(Array(skins.enumerated()), id: \.element) { i, skin in
                            if i > 0 { CardDivider() }
                            row(choice(for: skin), selected: skin == selected)
                        }
                    }
                    Footnote("""
                        The display size and density Android is given, for every device at its next start. \
                        720 × 1280 keeps frames small for the interpreter.
                        """)
                        .padding(.horizontal, Theme.rowPadding + 4)
                }
                .padding(16)
            }
            .background(Theme.background)
            .navigationTitle("Resolution")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel") { dismiss() }
                        .accessibilityIdentifier("resolution.cancel")
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") {
                        store(selected)
                        dismiss()
                    }
                    .disabled(selected == model.settings.skin)
                    .accessibilityIdentifier("resolution.save")
                }
            }
        }
        .tint(Theme.accentText)
        .presentationDetents([.medium, .large])
    }

    private func row(_ choice: DisplayChoice, selected: Bool) -> some View {
        Button {
            skin = choice.skin
        } label: {
            HStack(spacing: Theme.tileSpacing) {
                IconTile(systemImage: "rectangle.portrait", style: selected ? .accent : .neutral)
                VStack(alignment: .leading, spacing: 2) {
                    Text(verbatim: choice.dimensions).font(.body)
                    Group {
                        if choice.note.isEmpty {
                            Text("\(choice.density) dpi", comment: "Display density")
                        } else {
                            Text("\(choice.density) dpi · \(choice.note)", comment: "Display density and what it is for")
                        }
                    }
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
                }
                Spacer(minLength: 8)
                Image(systemName: "checkmark")
                    .font(.body.weight(.semibold))
                    .foregroundStyle(Theme.accentText)
                    .opacity(selected ? 1 : 0)
                    .accessibilityHidden(true)
            }
            .padding(.horizontal, Theme.rowPadding)
            .padding(.vertical, 10)
            .frame(minHeight: Theme.rowMinHeight)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityElement(children: .combine)
        .accessibilityAddTraits(selected ? [.isButton, .isSelected] : .isButton)
        .accessibilityIdentifier("resolution.\(choice.skin)")
    }

    // MARK: The display setting

    /// The skins the sheet offers
    private var skins: [String] { AppSettings.displayChoices.map(\.skin) }

    /// The display of one of `skins`
    private func choice(for skin: String) -> DisplayChoice {
        AppSettings.displayChoices.first { $0.skin == skin } ?? model.settings.display
    }

    /// Stores the user's choice
    private func store(_ skin: String) {
        model.settings.skin = skin
    }
}

extension DisplayChoice {
    /// "720 × 1280": the Device tab's Resolution row
    var dimensions: String { skin.replacingOccurrences(of: "x", with: " × ") }  // i18n-verbatim: a size
}
