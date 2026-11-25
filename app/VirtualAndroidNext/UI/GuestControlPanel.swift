// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's controls (README.md, Guest screen): a panel that
// floats over the display at the screen's trailing edge. A row of two
// square buttons (Settings: the settings sheet, with ADB over the
// network's mark while it listens (AdbPanelMark); Power: its status dot and
// a menu with the power key, the power key held, Restart, Stop and
// Close), two tall pills (Back
// over Home, whose touch held is Recents; volume up over volume down: the
// virtio keyboard's keys), and a row of accessories (the keyboard's toggle;
// the host bridges add theirs, such as a fingerprint). It collapses into
// slim handles at the edge after a few seconds without a touch on it and
// when the display is touched (a dot beside them while a computer is
// connected with ADB over the network); a tap on the handles or a swipe from the
// edge opens it again; a vertical drag on the panel or the handles moves it
// (kept in the settings). Every touch on the panel stays there: none
// reaches the guest. Its icons and its menu turn upright for the way the
// device is held (GuestOrientation). The logic is GuestPanelState and
// GuestPanelTrack (Guest/GuestPanel.swift).
import SwiftUI
import UIKit

/// What the power menu asks for
enum GuestPowerAction {
    /// The guest's power key (KEY_POWER: the display off and on)
    case powerKey
    /// The guest's power key held 1.2 s (Android's power menu)
    case holdPowerKey
    /// Stop, then start again with the current settings
    case restart
    /// Cut the guest's power
    case stop
    /// Back to the library; a running guest keeps running
    case close
}

/// A button of the panel's accessory row: the keyboard's toggle (the host
/// bridges' fingerprint joins it); one item spans the row, two share it
struct GuestPanelItem: Identifiable {
    /// The accessibility identifier
    var id: String
    var symbol: String
    var label: LocalizedStringKey
    var enabled = true
    var action: () -> Void
}

/// Sizes in points, after the reference layout at an iPhone's scale; every
/// key is at least 44 points both ways
enum GuestPanelMetrics {
    static let column: CGFloat = 52
    static let columnGap: CGFloat = 8
    static let rowGap: CGFloat = 10
    static let squareHeight: CGFloat = 62
    static let pillHeight: CGFloat = 124
    static let accessoryHeight: CGFloat = 52
    static let squareRadius: CGFloat = 22
    /// From the screen's trailing edge
    static let margin: CGFloat = 8
    static var width: CGFloat { 2 * column + columnGap }
    static var height: CGFloat { squareHeight + rowGap + pillHeight + rowGap + accessoryHeight }
    // the collapsed handles: one per part, a share of its height
    static let handleWidth: CGFloat = 6
    static let handleHit: CGFloat = 44
    static let handleEdge: CGFloat = 3
    static let handleGap: CGFloat = 6
    static let handleHeights: [CGFloat] = [squareHeight, pillHeight, accessoryHeight].map { ($0 * 0.48).rounded() }
    static var handlesHeight: CGFloat {
        handleHeights.reduce(0, +) + handleGap * CGFloat(handleHeights.count - 1)
    }
    static let menuWidth: CGFloat = 230
}

/// The drag that moves the panel, from a key or the handles: vertical moves,
/// a horizontal swipe opens or closes it
private struct PanelDrag {
    var changed: (CGSize) -> Void
    var ended: (CGSize) -> Void
}

struct GuestControlPanel: View {
    @EnvironmentObject private var session: GuestSession
    /// The panel's place on its track (AppSettings.panelPosition), set when a drag ends
    @Binding var position: Double
    /// The room the panel has: the guest screen's safe area above the keyboard
    var container: CGSize
    /// Points kept free at the bottom of the room (the composition shown)
    var reserved: CGFloat = 0
    /// ... and at its top (the composition shown there: the Android keyboard)
    var reservedTop: CGFloat = 0
    /// Grows with every touch that begins on the display
    var displayTouches = 0
    /// The settings sheet is up: the panel stays as it is
    var holding = false
    /// Seconds without a touch on the panel before it collapses (0: never)
    var idle: TimeInterval = GuestPanelState.defaultIdle
    /// The icons' angle (degrees) for the way the device is held
    var iconAngle: Double = 0
    var accessories: [GuestPanelItem] = []
    var openSettings: () -> Void = {}
    var power: (GuestPowerAction) -> Void = { _ in }

    @Environment(\.accessibilityVoiceOverEnabled) private var voiceOver
    @State private var state = GuestPanelState(now: ProcessInfo.processInfo.systemUptime)
    // the centre at the drag's start, and while it drags
    @State private var dragStart: CGFloat?
    @State private var dragCenter: CGFloat?
    @State private var menu = false
    @State private var confirmStop = false

    private var running: Bool { session.phase == .running }
    private var now: TimeInterval { ProcessInfo.processInfo.systemUptime }
    private var height: CGFloat { state.expanded ? GuestPanelMetrics.height : GuestPanelMetrics.handlesHeight }
    private var track: GuestPanelTrack {
        GuestPanelTrack(containerHeight: container.height, height: height, reserved: reserved,
                        reservedTop: reservedTop)
    }
    private var centerY: CGFloat {
        let t = track
        return dragCenter.map { min(max($0, t.top + t.height / 2), max(t.bottom - t.height / 2, t.top + t.height / 2)) }
            ?? t.center(for: position)
    }

    var body: some View {
        ZStack(alignment: .topLeading) {
            if menu {
                // a touch outside the menu closes it (and goes no further)
                Color.clear
                    .contentShape(Rectangle())
                    .onTapGesture { closeMenu() }
                    .accessibilityHidden(true)
            }
            if state.expanded {
                panel
                    .position(x: container.width - GuestPanelMetrics.margin - GuestPanelMetrics.width / 2, y: centerY)
                    .transition(.move(edge: .trailing).combined(with: .opacity))
            } else {
                handles
                    .position(x: container.width - GuestPanelMetrics.handleHit / 2, y: centerY)
                    .transition(.opacity)
            }
            if menu, state.expanded {
                powerMenu
                    .position(menuCenter)
                    .transition(.scale(scale: 0.9, anchor: .trailing).combined(with: .opacity))
            }
        }
        .frame(width: container.width, height: container.height)
        .animation(.spring(duration: 0.3), value: state.expanded)
        .animation(.spring(duration: 0.25), value: menu)
        .animation(.spring(duration: 0.3), value: container)
        .task(id: state.deadline) {
            guard let d = state.deadline else { return }
            let wait = d - now
            if wait > 0 { try? await Task.sleep(for: .seconds(wait)) }
            guard !Task.isCancelled else { return }
            state.tick(at: now)
        }
        .onAppear {
            state.idle = max(idle, 0)
            state.interact(at: now)
        }
        .onChange(of: voiceOver, initial: true) { _, on in
            state.voiceOver = on
            if on { state.interact(at: now) }
        }
        .onChange(of: menu || holding || dragStart != nil) { _, held in
            state.hold(held, at: now)
        }
        .onChange(of: displayTouches) { _, _ in
            closeMenu()
            state.displayTouched()
        }
        .onChange(of: running) { _, on in
            if !on { confirmStop = false }
        }
    }

    // ---- the open panel ----

    private var panel: some View {
        VStack(spacing: GuestPanelMetrics.rowGap) {
            HStack(spacing: GuestPanelMetrics.columnGap) {
                key("guest.settings", label: "Settings", height: GuestPanelMetrics.squareHeight,
                    action: openSettings) {
                    icon("gearshape")
                        // ADB over the network listening, or a computer connected
                        .overlay(alignment: .topTrailing) {
                            AdbPanelMark(network: session.adbNetwork, angle: iconAngle)
                                .offset(x: 11, y: -11)
                                .accessibilityHidden(true)
                        }
                }
                .panelGlass(in: RoundedRectangle(cornerRadius: GuestPanelMetrics.squareRadius, style: .continuous))
                key("guest.power", label: "Power", value: Text(GuestScreen.phaseTitle(session.phase)),
                    height: GuestPanelMetrics.squareHeight, action: toggleMenu) {
                    // the status dot under the icon, turned with it
                    VStack(spacing: 5) {
                        icon("power", turned: false)
                        Circle()
                            .fill(GuestScreen.phaseColor(session.phase))
                            .frame(width: 6, height: 6)
                    }
                    .offset(y: 3)
                    .rotationEffect(.degrees(iconAngle))
                }
                .panelGlass(in: RoundedRectangle(cornerRadius: GuestPanelMetrics.squareRadius, style: .continuous))
            }
            HStack(spacing: GuestPanelMetrics.columnGap) {
                pill {
                    key("guest.key.back", label: "Back", enabled: running, height: GuestPanelMetrics.pillHeight / 2,
                        action: { session.press(GuestKeys.back) }) {
                        icon("arrowtriangle.backward.fill")
                    }
                    key("guest.key.home", label: "Home", hint: "Touch and hold for Recents", enabled: running,
                        height: GuestPanelMetrics.pillHeight / 2, action: home,
                        long: PanelLongAction(label: "Recents", action: recents)) {
                        icon("circle.fill", size: 17)
                    }
                }
                pill {
                    key("guest.volume.up", label: "Volume up", enabled: running,
                        height: GuestPanelMetrics.pillHeight / 2, action: { session.press(GuestKeys.volumeUp) }) {
                        icon("plus")
                    }
                    key("guest.volume.down", label: "Volume down", enabled: running,
                        height: GuestPanelMetrics.pillHeight / 2, action: { session.press(GuestKeys.volumeDown) }) {
                        icon("minus")
                    }
                }
            }
            accessoryRow
        }
        .contentShape(Rectangle())  // the gaps too: no touch through to the guest
        .gesture(dragGesture(minimumDistance: 10))
        .accessibilityElement(children: .contain)
        .accessibilityLabel(Text("Controls"))
        .accessibilityIdentifier("guest.panel")
    }

    @ViewBuilder
    private var accessoryRow: some View {
        if !accessories.isEmpty {
            HStack(spacing: GuestPanelMetrics.columnGap) {
                ForEach(accessories) { item in
                    key(item.id, label: item.label, enabled: item.enabled, height: GuestPanelMetrics.accessoryHeight,
                        width: accessories.count == 1 ? GuestPanelMetrics.width : GuestPanelMetrics.column,
                        action: item.action) {
                        icon(item.symbol)
                    }
                    .panelGlass(in: Capsule())
                }
            }
        }
    }

    private func pill<Content: View>(@ViewBuilder _ keys: () -> Content) -> some View {
        VStack(spacing: 0) {
            keys()
        }
        .overlay {
            Capsule()
                .fill(.secondary)
                .frame(width: 22, height: 1)
                .opacity(0.5)
                .allowsHitTesting(false)
        }
        .panelGlass(in: Capsule())
    }

    /// An SF Symbol, upright for the way the device is held unless its
    /// caller turns it with more
    private func icon(_ symbol: String, size: CGFloat = 20, turned: Bool = true) -> some View {
        Image(systemName: symbol)
            .font(.system(size: size, weight: .semibold))
            .foregroundStyle(.primary)
            .rotationEffect(.degrees(turned ? iconAngle : 0))
    }

    private func key<Content: View>(_ id: String, label: LocalizedStringKey, hint: LocalizedStringKey? = nil,
                                    value: Text? = nil, enabled: Bool = true, height: CGFloat,
                                    width: CGFloat = GuestPanelMetrics.column, action: @escaping () -> Void,
                                    long: PanelLongAction? = nil,
                                    @ViewBuilder content: () -> Content) -> some View {
        PanelKey(id: id, label: label, hint: hint, value: value, enabled: enabled, size: CGSize(width: width, height: height),
                 action: { touched(); action() },
                 long: long.map { l in PanelLongAction(label: l.label, action: { touched(); l.action() }) },
                 drag: panelDrag, content: content())
    }

    // ---- the handles ----

    private var handles: some View {
        VStack(alignment: .trailing, spacing: GuestPanelMetrics.handleGap) {
            ForEach(Array(GuestPanelMetrics.handleHeights.enumerated()), id: \.offset) { _, h in
                Capsule()
                    .fill(.white.opacity(0.9))
                    .overlay(Capsule().strokeBorder(.black.opacity(0.25), lineWidth: 0.5))
                    .frame(width: GuestPanelMetrics.handleWidth, height: h)
                    .shadow(color: .black.opacity(0.3), radius: 2)
            }
        }
        .padding(.trailing, GuestPanelMetrics.handleEdge)
        // a computer connected with ADB over the network: a dot beside the first handle
        .overlay(alignment: .topTrailing) {
            AdbPanelMark(network: session.adbNetwork, dot: true)
                .padding(.trailing, GuestPanelMetrics.handleEdge + GuestPanelMetrics.handleWidth + 4)
                .accessibilityHidden(true)
        }
        .frame(width: GuestPanelMetrics.handleHit, height: max(GuestPanelMetrics.handlesHeight, 44), alignment: .trailing)
        .contentShape(Rectangle())
        .gesture(dragGesture(minimumDistance: 0))
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(Text("Show the controls"))
        .accessibilityAddTraits(.isButton)
        .accessibilityIdentifier("guest.panel.handle")
        .accessibilityAction { expand() }
    }

    // ---- the power menu ----

    private var menuSize: CGSize {
        CGSize(width: GuestPanelMetrics.menuWidth, height: confirmStop ? 150 : 5 * 48 + 12)
    }

    /// Beside the panel, level with the power button, inside the room
    private var menuCenter: CGPoint {
        let turned = abs(iconAngle.truncatingRemainder(dividingBy: 180)) == 90
        let s = turned ? CGSize(width: menuSize.height, height: menuSize.width) : menuSize
        let panelLeft = container.width - GuestPanelMetrics.margin - GuestPanelMetrics.width
        let x = max(panelLeft - 10 - s.width / 2, s.width / 2 + 4)
        let top = centerY - GuestPanelMetrics.height / 2
        let y = min(max(top + s.height / 2, s.height / 2 + 4), max(container.height - s.height / 2 - 4, s.height / 2))
        return CGPoint(x: x, y: y)
    }

    private var powerMenu: some View {
        VStack(alignment: .leading, spacing: 0) {
            if confirmStop {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Stop Android?").font(.headline)
                    Text("Cuts the guest's power, as pulling a phone's battery would.")
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .padding(.horizontal, 16)
                .padding(.vertical, 10)
                HStack(spacing: 8) {
                    Button(role: .cancel) {
                        confirmStop = false
                    } label: {
                        Text("Cancel").frame(maxWidth: .infinity, minHeight: 44)
                    }
                    .accessibilityIdentifier("guest.stop.cancel")
                    Button(role: .destructive) {
                        closeMenu()
                        power(.stop)
                    } label: {
                        Text("Stop").bold().frame(maxWidth: .infinity, minHeight: 44)
                    }
                    .foregroundStyle(.red)
                    .accessibilityIdentifier("guest.stop.confirm")
                }
                .padding(.horizontal, 8)
                .padding(.bottom, 6)
            } else {
                menuRow("Power key", symbol: "power", id: "guest.power.key", enabled: running) { power(.powerKey) }
                menuRow("Hold the power key", symbol: "power.circle", id: "guest.power.hold", enabled: running) {
                    power(.holdPowerKey)
                }
                menuRow("Restart", symbol: "arrow.clockwise", id: "guest.restart",
                        enabled: session.phase != .stopping && session.phase != .starting) { power(.restart) }
                menuRow("Stop", symbol: "stop.fill", id: "guest.stop", role: .destructive,
                        enabled: session.isActive && session.phase != .stopping, closes: false) {
                    confirmStop = true
                }
                menuRow("Close", symbol: "chevron.down", id: "guest.close") { power(.close) }
            }
        }
        .padding(.vertical, 6)
        .frame(width: menuSize.width)
        .buttonStyle(.plain)
        .panelGlass(in: RoundedRectangle(cornerRadius: 22, style: .continuous))
        .rotationEffect(.degrees(iconAngle))
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("guest.power.menu")
        .accessibilityAction(.escape) { closeMenu() }
    }

    private func menuRow(_ title: LocalizedStringKey, symbol: String, id: String, role: ButtonRole? = nil,
                         enabled: Bool = true, closes: Bool = true, action: @escaping () -> Void) -> some View {
        Button(role: role) {
            touched()
            if closes { closeMenu() }
            action()
        } label: {
            HStack(spacing: 12) {
                Image(systemName: symbol).frame(width: 24)
                Text(title)
                Spacer(minLength: 0)
            }
            .font(.body)
            .foregroundStyle(role == .destructive ? AnyShapeStyle(.red) : AnyShapeStyle(.primary))
            .padding(.horizontal, 16)
            .frame(maxWidth: .infinity, minHeight: 48, alignment: .leading)
            .contentShape(Rectangle())
        }
        .disabled(!enabled)
        .opacity(enabled ? 1 : 0.4)
        .accessibilityIdentifier(id)
    }

    // ---- actions ----

    private func touched() {
        state.interact(at: now)
    }

    private func expand() {
        withAnimation(.spring(duration: 0.3)) { state.interact(at: now) }
    }

    private func toggleMenu() {
        confirmStop = false
        menu.toggle()
    }

    private func closeMenu() {
        menu = false
        confirmStop = false
    }

    private func home() {
        session.press(GuestKeys.home)
    }

    private func recents() {
        session.press(GuestKeys.appSwitch)
    }

    // ---- moving the panel ----

    private var panelDrag: PanelDrag {
        PanelDrag(changed: { t in dragChanged(t) }, ended: { t in dragEnded(t) })
    }

    /// A touch on the panel's gaps or the handles: a drag moves the panel,
    /// a swipe opens (from the handles) or closes it; on the handles a
    /// touch that does not move opens it
    private func dragGesture(minimumDistance: CGFloat) -> some Gesture {
        DragGesture(minimumDistance: minimumDistance, coordinateSpace: .global)
            .onChanged { v in
                if hypot(v.translation.width, v.translation.height) >= 10 { dragChanged(v.translation) }
            }
            .onEnded { v in
                if dragStart == nil, hypot(v.translation.width, v.translation.height) < 10 {
                    if !state.expanded { expand() }
                    return
                }
                dragEnded(v.translation)
            }
    }

    private func dragChanged(_ t: CGSize) {
        if dragStart == nil {
            dragStart = centerY
            closeMenu()
        }
        // a vertical move drags; a horizontal swipe only ends as one
        guard abs(t.height) >= abs(t.width), let start = dragStart else { return }
        dragCenter = start + t.height
    }

    private func dragEnded(_ t: CGSize) {
        defer {
            dragStart = nil
            dragCenter = nil
        }
        if abs(t.width) > abs(t.height), abs(t.width) >= 20 {
            if t.width < 0, !state.expanded { expand() }
            if t.width > 0, state.expanded { state.displayTouched() }
            return
        }
        if let c = dragCenter { position = track.position(forCenter: c) }
        touched()
    }
}

/// A key of the panel: a tap does its action; a touch held still for half a
/// second its long action, when it has one, once per touch (its release
/// then does nothing); a touch that moves 10 points drags the panel
/// instead. VoiceOver gets a button with the long action named.
private struct PanelKey<Content: View>: View {
    var id: String
    var label: LocalizedStringKey
    var hint: LocalizedStringKey?
    var value: Text?
    var enabled: Bool
    var size: CGSize
    var action: () -> Void
    var long: PanelLongAction?
    var drag: PanelDrag
    var content: Content

    /// Where the current touch began (global): its first change begins it
    @State private var touchStart: CGPoint?
    @State private var pressed = false
    @State private var moved = false
    @State private var longDone = false
    @State private var longTimer: Task<Void, Never>?

    var body: some View {
        content
            .frame(width: size.width, height: size.height)
            .opacity(enabled ? 1 : 0.35)
            .scaleEffect(pressed ? 0.9 : 1)
            .animation(.spring(duration: 0.2), value: pressed)
            .contentShape(Rectangle())
            .gesture(
                DragGesture(minimumDistance: 0, coordinateSpace: .global)
                    .onChanged { v in
                        // (a touch's first change; a touch whose end never
                        // came is replaced by the next one)
                        if touchStart != v.startLocation {
                            touchStart = v.startLocation
                            began()
                        }
                        if !moved, hypot(v.translation.width, v.translation.height) >= 10 {
                            moved = true
                            pressed = false
                            longTimer?.cancel()
                        }
                        if moved { drag.changed(v.translation) }
                    }
                    .onEnded { v in
                        longTimer?.cancel()
                        if moved {
                            drag.ended(v.translation)
                        } else if enabled, !longDone {
                            action()
                        }
                        touchStart = nil
                        pressed = false
                        moved = false
                        longDone = false
                    }
            )
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(Text(label))
            .accessibilityValue(value ?? Text(verbatim: ""))
            .accessibilityHint(hint.map { Text($0) } ?? Text(verbatim: ""))
            .accessibilityAddTraits(.isButton)
            .accessibilityAction { if enabled { action() } }
            .modifier(LongAccessibilityAction(long: enabled ? long : nil))
            .disabled(!enabled)
            .accessibilityIdentifier(id)
    }

    private func began() {
        pressed = true
        moved = false
        longDone = false
        longTimer?.cancel()
        guard enabled, let long else { return }
        longTimer = Task { @MainActor in
            try? await Task.sleep(for: .milliseconds(500))
            guard !Task.isCancelled, pressed, !moved else { return }
            longDone = true
            pressed = false
            long.action()
        }
    }
}

/// What a key does when its touch is held (Home: Recents)
private struct PanelLongAction {
    var label: LocalizedStringKey
    var action: () -> Void
}

private struct LongAccessibilityAction: ViewModifier {
    var long: PanelLongAction?

    func body(content: Content) -> some View {
        if let long {
            content.accessibilityAction(named: Text(long.label)) { long.action() }
        } else {
            content
        }
    }
}

extension View {
    /// Liquid Glass (iOS 26) in `shape`, else the thin material
    @ViewBuilder
    func panelGlass<S: Shape>(in shape: S) -> some View {
        if #available(iOS 26.0, *) {
            glassEffect(.regular.interactive(), in: shape)
        } else {
            background(.ultraThinMaterial, in: shape)
        }
    }
}
