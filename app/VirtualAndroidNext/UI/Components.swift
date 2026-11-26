// SPDX-License-Identifier: GPL-2.0-or-later
//
// The views every screen is built from (app/README.md, "Look and UI components"):
// section headers, cards and their rows (an icon tile, a title, a value, a
// progress bar, a tinted capsule action, a toggle with a footnote and a
// status line), footnotes, the floating primary button with its bar, round
// icon buttons, a stepped tick slider, and badges. Text parameters are
// localized keys (LocalizedStringKey), so a literal at the call site is
// looked up in Localizable.xcstrings; `verbatim:` variants take data.
// Sizes and colours come from Theme.
import SwiftUI

// MARK: - Sections and cards

/// The title above a card: secondary, semibold, a header for VoiceOver
struct SectionHeader: View {
    private let title: Text

    init(_ title: LocalizedStringKey) { self.title = Text(title) }
    init(verbatim title: String) { self.title = Text(verbatim: title) }

    var body: some View {
        title
            .font(.subheadline.weight(.semibold))
            .foregroundStyle(.secondary)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, Theme.rowPadding + 4)
            .accessibilityAddTraits(.isHeader)
    }
}

/// Secondary small text: under a card, or inside a row below its title
struct Footnote: View {
    private let text: Text
    var color: Color = .secondary

    init(_ text: LocalizedStringKey, color: Color = .secondary) {
        self.text = Text(text)
        self.color = color
    }

    init(verbatim text: String, color: Color = .secondary) {
        self.text = Text(verbatim: text)
        self.color = color
    }

    init(_ text: Text, color: Color = .secondary) {
        self.text = text
        self.color = color
    }

    var body: some View {
        text
            .font(.footnote)
            .foregroundStyle(color)
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
    }
}

/// A rounded container of rows on the grouped background, with the corners
/// of the system's inset grouped lists (Theme.cardRadius); rows are
/// separated with CardDivider
struct Card<Content: View>: View {
    private let content: Content

    init(@ViewBuilder content: () -> Content) {
        self.content = content()
    }

    var body: some View {
        VStack(spacing: 0) {
            content
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Theme.cardBackground, in: RoundedRectangle(cornerRadius: Theme.cardRadius, style: .continuous))
    }
}

/// A header, a card and a footnote under it
struct CardSection<Content: View>: View {
    private let title: LocalizedStringKey?
    private let footnote: LocalizedStringKey?
    private let content: Content

    init(_ title: LocalizedStringKey? = nil, footnote: LocalizedStringKey? = nil,
         @ViewBuilder content: () -> Content) {
        self.title = title
        self.footnote = footnote
        self.content = content()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            if let title { SectionHeader(title) }
            Card { content }
            if let footnote {
                Footnote(footnote).padding(.horizontal, Theme.rowPadding + 4)
            }
        }
    }
}

/// A screen with nothing to show yet: a card with a neutral tile, a
/// headline, a message and an action (the Device and Installed tabs
/// without an installed image)
struct EmptyStateCard: View {
    private let systemImage: String
    private let title: Text
    private let message: Text
    private let actionTitle: LocalizedStringKey
    private let actionIdentifier: String
    private let action: () -> Void

    /// `actionIdentifier` is the action's accessibility identifier
    init(systemImage: String, title: LocalizedStringKey, message: LocalizedStringKey,
         actionTitle: LocalizedStringKey, actionIdentifier: String, action: @escaping () -> Void) {
        self.systemImage = systemImage
        self.title = Text(title)
        self.message = Text(message)
        self.actionTitle = actionTitle
        self.actionIdentifier = actionIdentifier
        self.action = action
    }

    var body: some View {
        Card {
            VStack(spacing: 10) {
                IconTile(systemImage: systemImage, style: .neutral)
                    .scaleEffect(1.4)
                    .padding(.vertical, 8)
                title
                    .font(.headline)
                    .multilineTextAlignment(.center)
                message
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
                CapsuleButton(actionTitle, action: action)
                    .accessibilityIdentifier(actionIdentifier)
            }
            .padding(Theme.rowPadding)
            .frame(maxWidth: .infinity)
        }
    }
}

/// The line between two rows of a card, from the rows' text on
struct CardDivider: View {
    @ScaledMetric(relativeTo: .body) private var tile = Theme.tileSize
    var inset = true

    var body: some View {
        Divider().padding(.leading, inset ? Theme.rowPadding + min(tile, Theme.tileSize * 1.5) + Theme.tileSpacing : 0)
    }
}

// MARK: - Rows

/// An SF Symbol on a tinted rounded square, the first thing of a row
struct IconTile: View {
    enum Style: Sendable {
        case accent, destructive, neutral, warning
    }

    let systemImage: String
    var style: Style = .accent
    @ScaledMetric(relativeTo: .body) private var scaled = Theme.tileSize
    /// The tile grows with the text up to half again its size: at
    /// accessibility sizes the text needs the row's width more
    private var size: CGFloat { min(scaled, Theme.tileSize * 1.5) }

    init(systemImage: String, style: Style = .accent) {
        self.systemImage = systemImage
        self.style = style
    }

    private var fill: Color {
        switch style {
        case .accent: Theme.accent
        case .destructive: Theme.destructive
        case .neutral: Color.gray
        case .warning: Theme.warning
        }
    }

    var body: some View {
        Image(systemName: systemImage)
            .font(.system(size: size * 0.5, weight: .semibold))
            .symbolRenderingMode(.monochrome)
            .foregroundStyle(.white)
            .frame(width: size, height: size)
            .background(fill.gradient, in: RoundedRectangle(cornerRadius: size * 0.28, style: .continuous))
            .accessibilityHidden(true)
    }
}

/// A thin bar of how full something is (a disk, a download)
struct UsageBar: View {
    let fraction: Double
    var tint: Color = Theme.accent

    var body: some View {
        GeometryReader { geo in
            ZStack(alignment: .leading) {
                Capsule().fill(Theme.trackBackground)
                Capsule().fill(tint)
                    .frame(width: max(6, geo.size.width * min(1, max(0, fraction))))
            }
        }
        .frame(height: 6)
        .accessibilityHidden(true)
    }
}

/// A row of a card: an icon tile, a title, a secondary value, an optional
/// usage bar and a trailing accessory (a CapsuleButton, a value, a menu).
/// The title, value and bar read as one element (`valueIdentifier` is its
/// accessibility identifier); the accessory is its own.
/// At accessibility text sizes the accessory goes under the text.
struct ValueRow<Accessory: View>: View {
    @Environment(\.dynamicTypeSize) private var typeSize
    private let systemImage: String
    private let tile: IconTile.Style
    private let title: Text
    private let value: Text?
    private let progress: Double?
    private let valueIdentifier: String?
    private let accessory: Accessory

    init(systemImage: String, title: LocalizedStringKey, value: Text? = nil, progress: Double? = nil,
         tile: IconTile.Style = .accent, valueIdentifier: String? = nil,
         @ViewBuilder accessory: () -> Accessory = { EmptyView() }) {
        self.init(systemImage: systemImage, title: Text(title), value: value, progress: progress, tile: tile,
                  valueIdentifier: valueIdentifier, accessory: accessory)
    }

    init(systemImage: String, title: Text, value: Text? = nil, progress: Double? = nil,
         tile: IconTile.Style = .accent, valueIdentifier: String? = nil,
         @ViewBuilder accessory: () -> Accessory = { EmptyView() }) {
        self.systemImage = systemImage
        self.tile = tile
        self.title = title
        self.value = value
        self.progress = progress
        self.valueIdentifier = valueIdentifier
        self.accessory = accessory()
    }

    var body: some View {
        let stacked = typeSize.isAccessibilitySize
        let layout = stacked ? AnyLayout(VStackLayout(alignment: .leading, spacing: 10))
                             : AnyLayout(HStackLayout(alignment: .center, spacing: Theme.tileSpacing))
        layout {
            HStack(alignment: .center, spacing: Theme.tileSpacing) {
                IconTile(systemImage: systemImage, style: tile)
                VStack(alignment: .leading, spacing: 3) {
                    title
                        .font(.body)
                        .foregroundStyle(tile == .destructive ? Theme.destructive : Color.primary)
                    if let value {
                        value
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                    }
                    if let progress {
                        UsageBar(fraction: progress)
                            .padding(.top, 5)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .accessibilityElement(children: .combine)
            .accessibilityIdentifier(valueIdentifier ?? "")
            accessory
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 10)
        .frame(minHeight: Theme.rowMinHeight)
    }
}

/// A row with a switch: tile, title, the switch (in the controls' tint,
/// Theme.accentText); a footnote under the title and an optional status
/// line under that (StatusLine: why the switch has no effect, with a link
/// to change it). At accessibility text sizes the switch goes under the
/// title.
struct ToggleRow<Status: View>: View {
    @Environment(\.dynamicTypeSize) private var typeSize
    private let systemImage: String
    private let tile: IconTile.Style
    private let title: Text
    private let footnote: Text?
    @Binding private var isOn: Bool
    private let identifier: String?
    private let status: Status

    /// `identifier` is the switch's accessibility identifier
    init(systemImage: String, title: LocalizedStringKey, isOn: Binding<Bool>, footnote: LocalizedStringKey? = nil,
         tile: IconTile.Style = .accent, identifier: String? = nil,
         @ViewBuilder status: () -> Status = { EmptyView() }) {
        self.init(systemImage: systemImage, title: title, isOn: isOn, footnoteText: footnote.map { Text($0) },
                  tile: tile, identifier: identifier, status: status)
    }

    /// The footnote as a Text (one with formatted arguments)
    init(systemImage: String, title: LocalizedStringKey, isOn: Binding<Bool>, footnoteText: Text?,
         tile: IconTile.Style = .accent, identifier: String? = nil,
         @ViewBuilder status: () -> Status = { EmptyView() }) {
        self.init(systemImage: systemImage, title: Text(title), isOn: isOn, footnoteText: footnoteText, tile: tile,
                  identifier: identifier, status: status)
    }

    /// The title and the footnote as Texts (a table of rows: the Device
    /// features card)
    init(systemImage: String, title: Text, isOn: Binding<Bool>, footnoteText: Text?,
         tile: IconTile.Style = .accent, identifier: String? = nil,
         @ViewBuilder status: () -> Status = { EmptyView() }) {
        self.systemImage = systemImage
        self.tile = tile
        self.title = title
        self.footnote = footnoteText
        self._isOn = isOn
        self.identifier = identifier
        self.status = status()
    }

    var body: some View {
        if typeSize.isAccessibilitySize {
            // accessibility text sizes: the title beside the tile, the
            // switch under them (the title keeps the row's width)
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: Theme.tileSpacing) {
                    IconTile(systemImage: systemImage, style: tile)
                    title.font(.body).frame(maxWidth: .infinity, alignment: .leading)
                }
                .accessibilityHidden(true)
                Toggle(isOn: $isOn) { title }
                    .labelsHidden()
                    .tint(Theme.accentText)
                    .frame(minHeight: Theme.minimumTarget)
                    .accessibilityIdentifier(identifier ?? "")
                if let footnote {
                    Footnote(footnote)
                }
                status
            }
            .padding(.horizontal, Theme.rowPadding)
            .padding(.vertical, 6)
            .frame(minHeight: Theme.rowMinHeight)
        } else {
            // the tile centred on the switch's line, the footnote under it
            HStack(alignment: .switchLine, spacing: Theme.tileSpacing) {
                IconTile(systemImage: systemImage, style: tile)
                VStack(alignment: .leading, spacing: 4) {
                    Toggle(isOn: $isOn) {
                        title.font(.body)
                    }
                    .tint(Theme.accentText)
                    .frame(minHeight: Theme.minimumTarget)
                    .alignmentGuide(.switchLine) { $0[VerticalAlignment.center] }
                    .accessibilityIdentifier(identifier ?? "")
                    if let footnote {
                        Footnote(footnote)
                    }
                    status
                }
            }
            .padding(.horizontal, Theme.rowPadding)
            .padding(.vertical, 6)
            .frame(minHeight: Theme.rowMinHeight)
        }
    }
}

extension VerticalAlignment {
    private enum SwitchLine: AlignmentID {
        static func defaultValue(in d: ViewDimensions) -> CGFloat { d[VerticalAlignment.center] }
    }

    /// A ToggleRow's switch line, which its tile is centred on
    static let switchLine = VerticalAlignment(SwitchLine.self)
}

/// A status line in a row: an icon in the status colour and a secondary
/// text (readable whatever the colour), then an optional link button (such
/// as "Open Settings")
struct StatusLine: View {
    private let text: Text
    private let systemImage: String
    private let tint: Color
    private let linkTitle: LocalizedStringKey?
    private let action: (() -> Void)?

    init(_ text: LocalizedStringKey, systemImage: String = "exclamationmark.circle.fill", tint: Color = Theme.warning,
         linkTitle: LocalizedStringKey? = nil, action: (() -> Void)? = nil) {
        self.text = Text(text)
        self.systemImage = systemImage
        self.tint = tint
        self.linkTitle = linkTitle
        self.action = action
    }

    /// A line of a text made elsewhere (a localized resource's), no link
    init(_ text: Text, systemImage: String = "exclamationmark.circle.fill", tint: Color = Theme.warning) {
        self.text = text
        self.systemImage = systemImage
        self.tint = tint
        self.linkTitle = nil
        self.action = nil
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Label {
                text.foregroundStyle(.secondary)
            } icon: {
                Image(systemName: systemImage).foregroundStyle(tint)
            }
            .font(.footnote)
            if let linkTitle, let action {
                Button(linkTitle, action: action)
                    .font(.footnote.weight(.semibold))
                    .buttonStyle(.borderless)
                    .frame(minHeight: Theme.minimumTarget)
            }
        }
    }
}

/// A row that leads somewhere: tile, title, value, chevron (the label of a
/// NavigationLink or a Button)
struct DisclosureRowLabel: View {
    @Environment(\.dynamicTypeSize) private var typeSize
    private let systemImage: String
    private let title: Text
    private let value: Text?
    private let tile: IconTile.Style

    init(systemImage: String, title: LocalizedStringKey, value: Text? = nil, tile: IconTile.Style = .accent) {
        self.systemImage = systemImage
        self.title = Text(title)
        self.value = value
        self.tile = tile
    }

    /// At accessibility text sizes the value goes under the title, whole
    var body: some View {
        let stacked = typeSize.isAccessibilitySize
        HStack(spacing: Theme.tileSpacing) {
            IconTile(systemImage: systemImage, style: tile)
            if stacked {
                VStack(alignment: .leading, spacing: 3) {
                    titleText
                    if let value {
                        value.font(.subheadline).foregroundStyle(.secondary)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            } else {
                titleText
                Spacer(minLength: 8)
                if let value {
                    value.font(.body).foregroundStyle(.secondary).lineLimit(1)
                }
            }
            Image(systemName: "chevron.right")
                .font(.footnote.weight(.semibold))
                .foregroundStyle(.tertiary)
                .accessibilityHidden(true)
        }
        .padding(.horizontal, Theme.rowPadding)
        .padding(.vertical, 10)
        .frame(minHeight: Theme.rowMinHeight)
        .contentShape(Rectangle())
    }

    private var titleText: some View {
        title
            .font(.body)
            .foregroundStyle(tile == .destructive ? Theme.destructive : Color.primary)
    }
}

// MARK: - Buttons

/// A row's action: the label in the accent's text shade on a light capsule
/// of it, at least Theme.capsuleMinWidth wide (the actions of a card line
/// up); the tap target is at least 44 pt high
struct CapsuleButton: View {
    private let title: Text
    private let role: ButtonRole?
    private let action: () -> Void

    init(_ title: LocalizedStringKey, role: ButtonRole? = nil, action: @escaping () -> Void) {
        self.title = Text(title)
        self.role = role
        self.action = action
    }

    var body: some View {
        Button(role: role, action: action) {
            title
        }
        .buttonStyle(TintedCapsuleStyle(tint: role == .destructive ? Theme.destructive : Theme.accentText))
    }
}

/// The style of CapsuleButton, also for a Menu's label: the label in
/// `tint` on 14 % of it (Theme.accentText: 5.3:1 on a light card, 5.2:1 on
/// a dark sheet's)
struct TintedCapsuleStyle: ButtonStyle {
    var tint: Color = Theme.accentText
    @Environment(\.isEnabled) private var isEnabled
    @ScaledMetric(relativeTo: .subheadline) private var minWidth = Theme.capsuleMinWidth

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.subheadline.weight(.semibold))
            .lineLimit(1)
            .foregroundStyle(isEnabled ? tint : Color.secondary)
            .padding(.horizontal, 16)
            .frame(minWidth: minWidth, minHeight: 34)
            .background((isEnabled ? tint : Color.secondary).opacity(configuration.isPressed ? 0.24 : 0.14),
                        in: Capsule())
            .padding(.vertical, 5)
            .contentShape(Rectangle())
    }
}

/// The screen's main action: a full-width capsule filled with the accent
/// (Theme.accent, white text; Liquid Glass, prominent, on iOS 26), about
/// 50 pt high at the body size
struct PrimaryCapsuleButton: View {
    private let title: Text
    private let systemImage: String
    private let action: () -> Void

    init(_ title: LocalizedStringKey, systemImage: String, action: @escaping () -> Void) {
        self.title = Text(title)
        self.systemImage = systemImage
        self.action = action
    }

    var body: some View {
        let button = Button(action: action) {
            Label { title } icon: { Image(systemName: systemImage) }
                .font(.headline)
                // the label's own height: the large control size adds the
                // padding (about 50 pt in all)
                .frame(maxWidth: .infinity)
        }
        .buttonBorderShape(.capsule)
        .controlSize(.large)
        .tint(Theme.accent)
        if #available(iOS 26.0, *) {
            button.buttonStyle(.glassProminent)
        } else {
            button.buttonStyle(.borderedProminent)
        }
    }
}

/// A round button with a symbol (44 pt) in the accent's text shade (red
/// for a destructive role): beside the primary button, or in a sheet's
/// bar. VoiceOver reads `label`.
struct RoundIconButton: View {
    private let systemImage: String
    private let label: Text
    private let role: ButtonRole?
    private let action: () -> Void
    @ScaledMetric(relativeTo: .body) private var size: CGFloat = 50

    init(systemImage: String, label: LocalizedStringKey, role: ButtonRole? = nil, action: @escaping () -> Void) {
        self.systemImage = systemImage
        self.label = Text(label)
        self.role = role
        self.action = action
    }

    var body: some View {
        let tint = role == .destructive ? Theme.destructive : Theme.accentText
        let button = Button(role: role, action: action) {
            Image(systemName: systemImage)
                .font(.headline)
                .frame(width: max(size, Theme.minimumTarget), height: max(size, Theme.minimumTarget))
        }
        .accessibilityLabel(label)
        .buttonBorderShape(.circle)
        .tint(tint)
        if #available(iOS 26.0, *) {
            button.buttonStyle(.glass)
        } else {
            button.buttonStyle(.bordered)
        }
    }
}

/// The bar of a screen's main actions at the bottom: the content scrolls
/// under it (the scroll edge effect on iOS 26, a material before)
struct FloatingBar<Bar: View>: ViewModifier {
    let bar: Bar

    func body(content: Content) -> some View {
        if #available(iOS 26.0, *) {
            content.safeAreaBar(edge: .bottom) {
                bar.padding(.horizontal, Theme.rowPadding).padding(.top, 8).padding(.bottom, 10)
            }
        } else {
            content.safeAreaInset(edge: .bottom) {
                bar.padding(.horizontal, Theme.rowPadding).padding(.vertical, 10)
                    .frame(maxWidth: .infinity)
                    .background(.bar)
            }
        }
    }
}

extension View {
    func floatingBar<Bar: View>(@ViewBuilder _ bar: () -> Bar) -> some View {
        modifier(FloatingBar(bar: bar()))
    }
}

// MARK: - Tick slider

/// A stepped slider: evenly spaced ticks, each a choice, the major ones
/// (those with a label) taller and labelled under the track (bare numbers:
/// the unit is in the row's value); the thumb snaps to a tick. Ticks can be
/// marked as a warning (orange) or a danger (red); ticks below
/// `minimumIndex` are hatched and cannot be chosen. The track is 30 pt high
/// in a 44 pt touch area; at accessibility text sizes labels are left out
/// so that none crowd (SliderLabels.shown). VoiceOver adjusts it a
/// tick at a time and reads `valueText`.
struct TickSlider: View {
    enum Level: Sendable {
        case normal, warning, danger

        var color: Color? {
            switch self {
            case .normal: nil
            case .warning: Theme.warning
            case .danger: Theme.danger
            }
        }
    }

    struct Tick: Equatable, Sendable {
        /// The label under the tick (formatted), nil for a minor tick
        var label: String?
        var level: Level = .normal
    }

    @Binding var index: Int
    let ticks: [Tick]
    var minimumIndex = 0
    let accessibilityLabel: Text
    let valueText: (Int) -> Text
    @Environment(\.dynamicTypeSize) private var typeSize
    @ScaledMetric(relativeTo: .caption) private var labelHeight: CGFloat = 18
    private let inset: CGFloat = 14
    private let trackHeight: CGFloat = 30

    init(index: Binding<Int>, ticks: [Tick], minimumIndex: Int = 0, accessibilityLabel: Text,
         valueText: @escaping (Int) -> Text) {
        self._index = index
        self.ticks = ticks
        self.minimumIndex = minimumIndex
        self.accessibilityLabel = accessibilityLabel
        self.valueText = valueText
    }

    private func x(_ i: Int, _ width: CGFloat) -> CGFloat {
        guard ticks.count > 1 else { return width / 2 }
        return inset + CGFloat(i) * (width - 2 * inset) / CGFloat(ticks.count - 1)
    }

    private func nearest(_ px: CGFloat, _ width: CGFloat) -> Int {
        guard ticks.count > 1 else { return 0 }
        let step = (width - 2 * inset) / CGFloat(ticks.count - 1)
        let i = Int(((px - inset) / step).rounded())
        return min(ticks.count - 1, max(minimumIndex, i))
    }

    private func set(_ i: Int) {
        let c = min(ticks.count - 1, max(minimumIndex, i))
        if c != index { index = c }
    }

    /// The labels shown: every one, or at accessibility sizes a thinner set
    /// (SliderLabels.shown)
    private var shownLabels: Set<Int> {
        let labelled = ticks.indices.filter { ticks[$0].label != nil }
        guard typeSize.isAccessibilitySize else { return Set(labelled) }
        return SliderLabels.shown(labelled, selected: index)
    }

    var body: some View {
        VStack(spacing: 4) {
            GeometryReader { geo in
                let w = geo.size.width
                let h = trackHeight
                let step = ticks.count > 1 ? (w - 2 * inset) / CGFloat(ticks.count - 1) : w
                ZStack(alignment: .topLeading) {
                    ZStack(alignment: .topLeading) {
                        Capsule().fill(Theme.trackBackground)
                        // the levels' ranges, a tick's half step each side
                        ForEach(Array(ticks.enumerated()), id: \.offset) { i, tick in
                            if let c = tick.level.color {
                                let left = i == 0 ? 0 : x(i, w) - step / 2
                                let right = i == ticks.count - 1 ? w : x(i, w) + step / 2
                                Rectangle().fill(c.opacity(0.2))
                                    .frame(width: max(0, right - left), height: h)
                                    .offset(x: left)
                            }
                        }
                        if minimumIndex > 0 {
                            let right = x(minimumIndex, w) - step / 2
                            Hatch()
                                .stroke(Color.secondary.opacity(0.45), lineWidth: 1.5)
                                .frame(width: max(0, right), height: h)
                                .background(Theme.trackBackground)
                                .clipped()
                        }
                        ForEach(Array(ticks.enumerated()), id: \.offset) { i, tick in
                            Capsule()
                                .fill(tick.level.color ?? Color.secondary.opacity(0.7))
                                .frame(width: tick.label == nil ? 1.5 : 2, height: tick.label == nil ? h * 0.25 : h * 0.45)
                                .position(x: x(i, w), y: h / 2)
                        }
                    }
                    .frame(width: w, height: h)
                    .clipShape(Capsule())
                    .offset(y: (geo.size.height - h) / 2)
                    Capsule()
                        .fill(Theme.accent)
                        .overlay(Capsule().stroke(Theme.cardBackground, lineWidth: 1.5))
                        .frame(width: 6, height: h + 6)
                        .position(x: x(index, w), y: geo.size.height / 2)
                        .animation(.snappy(duration: 0.15), value: index)
                }
                .contentShape(Rectangle())
                .gesture(DragGesture(minimumDistance: 0).onChanged { set(nearest($0.location.x, w)) })
            }
            .frame(height: Theme.minimumTarget)
            GeometryReader { geo in
                let shown = shownLabels
                ForEach(Array(ticks.enumerated()), id: \.offset) { i, tick in
                    if let label = tick.label, shown.contains(i) {
                        Text(verbatim: label)
                            .font(.caption.monospacedDigit().weight(i == index ? .bold : .regular))
                            .foregroundStyle(tick.level.color ?? (i == index ? Color.primary : Color.secondary))
                            .fixedSize()
                            .position(x: x(i, geo.size.width), y: labelHeight / 2)
                    }
                }
            }
            .frame(height: labelHeight)
            .accessibilityHidden(true)
        }
        .sensoryFeedback(.selection, trigger: index)
        .accessibilityElement()
        .accessibilityLabel(accessibilityLabel)
        .accessibilityValue(valueText(index))
        .accessibilityAdjustableAction { direction in
            switch direction {
            case .increment: set(index + 1)
            case .decrement: set(index - 1)
            @unknown default: break
            }
        }
    }
}

/// Diagonal lines (the slider's sizes that cannot be chosen)
private struct Hatch: Shape {
    func path(in rect: CGRect) -> Path {
        var p = Path()
        var x = rect.minX - rect.height
        while x < rect.maxX {
            p.move(to: CGPoint(x: x, y: rect.maxY))
            p.addLine(to: CGPoint(x: x + rect.height, y: rect.minY))
            x += 7
        }
        return p
    }
}

// MARK: - Badges

struct Badge: View {
    private let text: Text
    var color: Color = .secondary

    init(_ text: LocalizedStringKey, color: Color = .secondary) {
        self.text = Text(text)
        self.color = color
    }

    init(verbatim text: String, color: Color = .secondary) {
        self.text = Text(verbatim: text)
        self.color = color
    }

    var body: some View {
        text
            .font(.caption2.weight(.semibold))
            .padding(.horizontal, 6)
            .padding(.vertical, 2)
            .background(color.opacity(0.15), in: Capsule())
            .foregroundStyle(color)
    }
}

struct SupportBadge: View {
    let tier: Int

    var body: some View {
        if tier > 0 {
            Badge("Tier \(tier)", color: tier == 1 ? .green : (tier == 2 ? .teal : .blue))
        } else {
            Badge("Unsupported", color: Theme.warning)
        }
    }
}
