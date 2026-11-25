// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest screen's control panel (UI/GuestControlPanel.swift), its logic
// without views: open or collapsed into its edge handles (after a time
// without an interaction, at a touch on the guest display, never by itself
// while VoiceOver runs), its place on a vertical track at the screen's
// trailing edge (0 at the top, 1 at the bottom, clamped to the room it has:
// the guest screen's safe area, GuestScreenRoom), and the angle that keeps
// its icons upright while the device is turned (the guest screen itself
// stays in portrait); where the input method's composition is shown
// (GuestCompositionPlace). Foundation and CoreGraphics
// only, for the model tests.
import CoreGraphics
import Foundation

/// The panel open or collapsed. Times are seconds on a monotonic clock
/// (ProcessInfo.systemUptime).
struct GuestPanelState: Equatable, Sendable {
    /// Seconds without an interaction after which an open panel collapses
    static let defaultIdle: TimeInterval = 4

    /// 0: the timer never collapses the panel
    var idle: TimeInterval
    private(set) var expanded = true
    private(set) var lastInteraction: TimeInterval
    /// VoiceOver runs: the panel never collapses by itself (every action
    /// stays reachable)
    var voiceOver = false
    /// Something keeps the panel as it is for now (its menu, a drag, the
    /// settings sheet): no collapse by the timer (hold(_:at:))
    private(set) var held = false

    init(now: TimeInterval, idle: TimeInterval = defaultIdle) {
        lastInteraction = now
        self.idle = max(idle, 0)
    }

    /// When the timer collapses the open panel; nil when it does not
    var deadline: TimeInterval? {
        guard expanded, !voiceOver, !held, idle > 0 else { return nil }
        return lastInteraction + idle
    }

    /// A tap or a drag on the panel or its handles: open, the timer anew
    mutating func interact(at now: TimeInterval) {
        expanded = true
        lastInteraction = now
    }

    /// The panel held (`on`) or let go: the timer starts anew from the
    /// release, the panel open or collapsed as it is (a swipe towards the
    /// edge, which a drag holds, closes it for good)
    mutating func hold(_ on: Bool, at now: TimeInterval) {
        held = on
        if !on { lastInteraction = now }
    }

    /// The guest display was touched: the panel gets out of the way
    mutating func displayTouched() {
        guard !voiceOver else { return }
        expanded = false
    }

    /// The timer's turn: collapses the panel when its deadline passed
    mutating func tick(at now: TimeInterval) {
        if let d = deadline, now >= d { expanded = false }
    }
}

/// The vertical room the panel has and where its centre is in it
struct GuestPanelTrack: Equatable, Sendable {
    /// The highest top and the lowest bottom of the panel (points of the
    /// guest screen: its safe area, above the keyboard and the composition)
    var top: CGFloat
    var bottom: CGFloat
    /// The panel's height
    var height: CGFloat

    /// The room of a container `size` high with `margin` at both ends and
    /// `reserved` points kept free at the bottom, `reservedTop` at the top
    /// (the input method's composition)
    init(containerHeight: CGFloat, height: CGFloat, margin: CGFloat = 8, reserved: CGFloat = 0,
         reservedTop: CGFloat = 0) {
        top = margin + max(reservedTop, 0)
        bottom = max(top, containerHeight - margin - max(reserved, 0))
        self.height = height
    }

    init(top: CGFloat, bottom: CGFloat, height: CGFloat) {
        self.top = top
        self.bottom = bottom
        self.height = height
    }

    /// How far the centre may move (0: the panel fills the room or more)
    var travel: CGFloat { max(bottom - top - height, 0) }

    /// The centre at `position` (0 top ... 1 bottom; clamped); a panel
    /// higher than the room is centred in it
    func center(for position: Double) -> CGFloat {
        let p = position.isFinite ? min(max(position, 0), 1) : 0.5
        if bottom - top <= height { return (top + bottom) / 2 }
        return top + height / 2 + CGFloat(p) * travel
    }

    /// The position of a centre at `y` (clamped to 0...1)
    func position(forCenter y: CGFloat) -> Double {
        guard travel > 0, y.isFinite else { return 0.5 }
        return Double(min(max((y - top - height / 2) / travel, 0), 1))
    }
}

/// The guest screen's room, the whole window above the keyboard where the
/// display is drawn edge to edge, and its safe area (the window's insets:
/// the sensor housing, the home indicator), where the panel, the
/// statistics and the composition go
struct GuestScreenRoom: Equatable, Sendable {
    var size: CGSize
    var top: CGFloat = 0
    var leading: CGFloat = 0
    var bottom: CGFloat = 0
    var trailing: CGFloat = 0

    init(size: CGSize, top: CGFloat = 0, leading: CGFloat = 0, bottom: CGFloat = 0, trailing: CGFloat = 0) {
        self.size = size
        self.top = top
        self.leading = leading
        self.bottom = bottom
        self.trailing = trailing
    }

    /// A room of `size` at `room` and the safe area at `safe`, both in one
    /// coordinate space (the window's): the insets are how far the safe
    /// area is inside the room (none where it reaches past it)
    init(size: CGSize, room: CGRect, safe: CGRect) {
        self.init(size: size, top: max(safe.minY - room.minY, 0), leading: max(safe.minX - room.minX, 0),
                  bottom: max(room.maxY - safe.maxY, 0), trailing: max(room.maxX - safe.maxX, 0))
    }

    /// The safe area in the room's coordinates
    var safe: CGRect {
        let t = max(top, 0), l = max(leading, 0)
        return CGRect(x: l, y: t, width: max(size.width - l - max(trailing, 0), 0),
                      height: max(size.height - t - max(bottom, 0), 0))
    }

    /// The part of `rect` (the drawn display) in the safe area; the safe
    /// area where they do not meet
    func safePart(of rect: CGRect) -> CGRect {
        let part = rect.intersection(safe)
        return part.isNull || part.isEmpty ? safe : part
    }

    /// The guest screen's accessibility value with -VANSafeAreaValue (the
    /// UI tests read it): the safe area in the room, "safe area x y width
    /// height" in points
    var safeAreaValue: String {
        let r = safe
        return "safe area " + [r.minX, r.minY, r.width, r.height].map { String(format: "%.1f", Double($0)) }
            .joined(separator: " ")
    }
}

/// Where the input method's composition is shown over the guest's display
/// (README.md, Keyboard): at its bottom, above the iOS keyboard; with the
/// Android keyboard, whose keys fill the display's bottom, at its top,
/// below the statistics' card and the ADB arrival banner while they are
/// shown there, so none of them overlap. The panel keeps the composition's
/// room free.
struct GuestCompositionPlace: Equatable, Sendable {
    /// The room the composition takes, from the display's edge
    static let room: CGFloat = 64

    var atTop: Bool
    /// The points kept clear at the display's top above the composition
    /// (the statistics' card with its margin, the ADB banner); 0 at the
    /// bottom
    var clearTop: CGFloat

    /// `statsHeight`: the statistics' card's height with its margin over
    /// the display's top, 0 when it is not shown; `bannerBottom`: the ADB
    /// arrival banner's bottom below the display's top, 0 when none is
    /// shown
    init(keyboard: GuestKeyboardChoice?, statsHeight: CGFloat = 0, bannerBottom: CGFloat = 0) {
        atTop = keyboard == .android
        let room = { (v: CGFloat) in v.isFinite ? max(v, 0) : 0 }
        clearTop = atTop ? max(room(statsHeight), room(bannerBottom)) : 0
    }

    /// The points the panel keeps free at the top and the bottom of its
    /// room while a composition is shown (`displayTop`: the display's top
    /// in the room); none without one
    func reserved(composing: Bool, displayTop: CGFloat) -> (top: CGFloat, bottom: CGFloat) {
        guard composing else { return (0, 0) }
        return atTop ? (max(displayTop, 0) + clearTop + Self.room, 0) : (0, Self.room)
    }
}

/// The device's orientation as UIDeviceOrientation numbers it
enum GuestDeviceOrientation: Int, Sendable {
    case unknown = 0, portrait, portraitUpsideDown, landscapeLeft, landscapeRight, faceUp, faceDown

    /// The rotation (degrees, clockwise on the portrait screen) that shows
    /// the panel's icons upright to someone holding the device so; flat or
    /// unknown keeps the angle it had. landscapeLeft: the device's top
    /// points left, its right edge up.
    static func iconAngle(_ raw: Int, previous: Double) -> Double {
        switch GuestDeviceOrientation(rawValue: raw) ?? .unknown {
        case .portrait: 0
        case .portraitUpsideDown: 180
        case .landscapeLeft: 90
        case .landscapeRight: -90
        case .unknown, .faceUp, .faceDown: previous
        }
    }
}
