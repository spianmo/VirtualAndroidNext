// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host pointers to the guest's touchscreen: the guest display drawn
// aspect-fit in a view, a view point to display pixels (row 0 = top), the
// host's own touches (UIKit's) as guest fingers with ids of their own, and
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
    /// The iOS guest screen's `fill`: a display drawn aspect-fit less than
    /// a point short of the view both ways (Fit this screen's,
    /// ScreenMetrics.fit) fills it, edge to edge
    static let screenFill: CGFloat = 1

    var guest: CGSize
    var view: CGSize
    /// A display that, drawn aspect-fit, falls less than this many points
    /// short of the view in each direction fills it instead (stretched by
    /// less than that in one direction); 0: always aspect-fit
    var fill: CGFloat = 0

    /// Where the display is drawn in the view
    var displayRect: CGRect {
        guard guest.width > 0, guest.height > 0, view.width > 0, view.height > 0 else { return .zero }
        let scale = min(view.width / guest.width, view.height / guest.height)
        let size = CGSize(width: guest.width * scale, height: guest.height * scale)
        if view.width - size.width < fill && view.height - size.height < fill {
            return CGRect(origin: .zero, size: view)
        }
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

/// Host touches (UIKit's: one key per touch) as guest fingers. A touch that
/// begins on the display gets the lowest free id (0..9) until it ends; one
/// that begins outside it, or an eleventh, is not tracked. A tracked touch
/// that leaves the display stays on its edge (the caller clamps).
struct GuestTouchTracker<Key: Hashable & Sendable>: Sendable {
    static var maxFingers: Int { 10 }
    private var fingers: [Key: GuestFinger] = [:]

    var count: Int { fingers.count }

    /// A touch went down at `p` (display pixels; nil: outside the display)
    mutating func began(_ key: Key, at p: CGPoint?) -> GuestFinger? {
        guard let p, fingers[key] == nil, fingers.count < Self.maxFingers else { return nil }
        let used = Set(fingers.values.map(\.id))
        guard let id = (0..<UInt32(Self.maxFingers)).first(where: { !used.contains($0) }) else { return nil }
        let f = GuestFinger(id: id, down: true, x: p.x, y: p.y)
        fingers[key] = f
        return f
    }

    /// A tracked touch moved to `p`; nil for one that is not tracked or did not move
    mutating func moved(_ key: Key, to p: CGPoint) -> GuestFinger? {
        guard var f = fingers[key], f.x != p.x || f.y != p.y else { return nil }
        f.x = p.x
        f.y = p.y
        fingers[key] = f
        return f
    }

    /// A tracked touch ended (or was cancelled) at `p`: the finger lifted
    mutating func ended(_ key: Key, at p: CGPoint?) -> GuestFinger? {
        guard var f = fingers.removeValue(forKey: key) else { return nil }
        if let p {
            f.x = p.x
            f.y = p.y
        }
        f.down = false
        return f
    }

    /// Every tracked finger lifted where it is (the view went away)
    mutating func liftAll() -> [GuestFinger] {
        let out = fingers.values.sorted { $0.id < $1.id }.map { f -> GuestFinger in
            var f = f
            f.down = false
            return f
        }
        fingers.removeAll()
        return out
    }
}
