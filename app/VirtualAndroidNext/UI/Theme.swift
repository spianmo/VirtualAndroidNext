// SPDX-License-Identifier: GPL-2.0-or-later
//
// The app's look in one place: the accent in two shades (the asset
// catalog's AccentColor, a fill behind white text, and AccentText, text and
// symbols in the accent, which the root view makes every control's tint;
// a prominent button sets the fill shade itself), the warning and danger
// colours (Warning, Danger: readable as text), the grouped backgrounds, and
// the sizes of the shared components (Components.swift).
import SwiftUI

enum Theme {
    /// The accent as a fill behind white text and symbols (the Start
    /// button, icon tiles, the slider's thumb): indigo violet, #5146D9 in
    /// light mode and #6A5AE0 in dark mode (white on it 6.5:1 and 5.1:1).
    /// The asset by name: Color.accentColor follows the environment's tint,
    /// which the root view sets to accentText
    static let accent = Color("AccentColor")
    /// The accent as text and symbols, and every control's tint (RootView):
    /// #5146D9 in light mode, the lighter #B4ADFF in dark mode, which reads
    /// on dark cards and sheets (6.9:1 on #2C2C2E, 5.2:1 on its capsule)
    static let accentText = Color("AccentText")
    static let destructive = Color.red
    /// A choice that risks something (the memory slider's orange range, its
    /// note), and the warning tiles and status icons: an orange that reads
    /// as small text, #B5500A in light mode (5.1:1 on a white card) and the
    /// system's #FF9230 in dark mode (6.2:1 on #2C2C2E)
    static let warning = Color("Warning")
    /// A choice that will not be honoured as given (the red range, its
    /// note): #C9261F in light mode (5.5:1 on white), #FF6961 in dark mode
    /// (4.9:1 on #2C2C2E)
    static let danger = Color("Danger")

    /// Behind cards, and the cards themselves
    static let background = Color(uiColor: .systemGroupedBackground)
    static let cardBackground = Color(uiColor: .secondarySystemGroupedBackground)
    static let trackBackground = Color(uiColor: .tertiarySystemFill)

    /// The corners of cards: those of the system's inset grouped lists, so
    /// the Device tab's cards match the other tabs' lists and forms
    static var cardRadius: CGFloat {
        if #available(iOS 26.0, *) { return 26 }
        return 10
    }
    /// A card's rows: horizontal padding and the least height
    static let rowPadding: CGFloat = 16
    static let rowMinHeight: CGFloat = 58
    /// Icon tiles at the body size (they scale with Dynamic Type)
    static let tileSize: CGFloat = 32
    /// The least height of the floating primary button's label (the large
    /// control size adds its padding: about 50 pt in all)
    static let primaryLabelHeight: CGFloat = 30
    /// Space between a row's tile and its text
    static let tileSpacing: CGFloat = 12
    /// Between cards
    static let sectionSpacing: CGFloat = 22
    /// The least size of a tap target
    static let minimumTarget: CGFloat = 44
    /// The least width of a row's capsule action, so the actions of a card
    /// line up (at the body size; it scales with Dynamic Type)
    static let capsuleMinWidth: CGFloat = 88
}
