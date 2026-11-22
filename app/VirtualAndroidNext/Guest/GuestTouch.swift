// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host pointers to the guest's touchscreen: the guest display drawn
// aspect-fit in a view, a view point to display pixels (row 0 = top), and
// the host gestures that have no fingers of their own (a scroll, a pinch,
// a rotation) as one or two guest fingers. CoreGraphics only: the iOS app
// and the macOS viewer share it.
import CoreGraphics
import Foundation

/// One guest finger: id 0..9, display pixels
struct GuestFinger: Equatable, Sendable {
    var id: UInt32
    var down: Bool
    var x: Double
    var y: Double
}

/// The guest display shown aspect-fit and centred in a view of `view`
/// size whose origin is its top-left corner (a flipped NSView, a UIView)
struct GuestDisplayGeometry: Equatable, Sendable {
    var guest: CGSize
    var view: CGSize

    /// Where the display is drawn in the view
    var displayRect: CGRect {
        guard guest.width > 0, guest.height > 0, view.width > 0, view.height > 0 else { return .zero }
        let scale = min(view.width / guest.width, view.height / guest.height)
        let size = CGSize(width: guest.width * scale, height: guest.height * scale)
        return CGRect(x: (view.width - size.width) / 2, y: (view.height - size.height) / 2,
                      width: size.width, height: size.height)
    }

    /// A view point in display pixels; nil outside the display unless
    /// `clamp` (a drag that leaves it stays on its edge)
    func guestPoint(_ p: CGPoint, clamp: Bool = false) -> CGPoint? {
        let r = displayRect
        guard r.width > 0 else { return nil }
        var x = (p.x - r.minX) / r.width * guest.width
        var y = (p.y - r.minY) / r.height * guest.height
        let inside = x >= 0 && y >= 0 && x <= guest.width && y <= guest.height
        if !inside && !clamp { return nil }
        x = min(max(x, 0), guest.width)
        y = min(max(y, 0), guest.height)
        return CGPoint(x: x, y: y)
    }
}

/// A host scroll (two fingers on a trackpad, a wheel) as one guest finger
/// dragging: down where the pointer is when it begins, moved by the
/// scroll's deltas in display pixels, lifted when it ends
struct ScrollDrag: Equatable, Sendable {
    static let finger: UInt32 = 0
    private(set) var position: CGPoint?

    /// The scroll began at `p` (display pixels)
    mutating func begin(at p: CGPoint) -> GuestFinger {
        position = p
        return GuestFinger(id: Self.finger, down: true, x: p.x, y: p.y)
    }

    /// Moved by (dx, dy) display pixels (content follows the fingers),
    /// kept inside `bounds`
    mutating func move(dx: Double, dy: Double, bounds: CGSize) -> GuestFinger? {
        guard let p = position else { return nil }
        let q = CGPoint(x: min(max(p.x + dx, 0), bounds.width), y: min(max(p.y + dy, 0), bounds.height))
        position = q
        return GuestFinger(id: Self.finger, down: true, x: q.x, y: q.y)
    }

    mutating func end() -> GuestFinger? {
        guard let p = position else { return nil }
        position = nil
        return GuestFinger(id: Self.finger, down: false, x: p.x, y: p.y)
    }
}

/// A host pinch or rotation as two guest fingers about a centre: they
/// start `span` apart on a horizontal line, their distance follows the
/// magnification and their angle the rotation
struct TwoFingerGesture: Equatable, Sendable {
    static let fingers: (UInt32, UInt32) = (0, 1)
    var center: CGPoint
    var span: Double
    var bounds: CGSize
    private(set) var magnification: Double = 0  // NSEvent's: 0 at the start
    private(set) var rotation: Double = 0       // degrees, counterclockwise
    private(set) var active = false

    init(center: CGPoint, span: Double = 200, bounds: CGSize) {
        self.center = center
        self.span = span
        self.bounds = bounds
    }

    /// The two fingers now
    func fingers(down: Bool = true) -> [GuestFinger] {
        let half = max(span * (1 + magnification), 8) / 2
        // the view's y grows downwards: counterclockwise on screen is a
        // negative angle here
        let a = -rotation * .pi / 180
        let dx = cos(a) * half, dy = sin(a) * half
        func clamp(_ v: Double, _ hi: Double) -> Double { min(max(v, 0), hi) }
        return [
            GuestFinger(id: Self.fingers.0, down: down, x: clamp(center.x - dx, bounds.width),
                        y: clamp(center.y - dy, bounds.height)),
            GuestFinger(id: Self.fingers.1, down: down, x: clamp(center.x + dx, bounds.width),
                        y: clamp(center.y + dy, bounds.height)),
        ]
    }

    mutating func begin() -> [GuestFinger] {
        active = true
        magnification = 0
        rotation = 0
        return fingers()
    }

    /// NSEvent's magnification delta (a pinch out is positive)
    mutating func magnify(by delta: Double) -> [GuestFinger] {
        magnification = max(magnification + delta, -0.9)
        return fingers()
    }

    /// NSEvent's rotation delta in degrees (counterclockwise positive)
    mutating func rotate(by degrees: Double) -> [GuestFinger] {
        rotation += degrees
        return fingers()
    }

    mutating func end() -> [GuestFinger] {
        active = false
        return fingers(down: false)
    }
}
