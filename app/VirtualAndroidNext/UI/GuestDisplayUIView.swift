// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest display and its touches on iOS. A frame the guest posted is
// the IOSurface of the renderer's ring: it is copied on the GPU into the
// next drawable of a CAMetalLayer the size of the guest's display, which
// is shown aspect-fit, or filling the view within a point of its aspect
// (GuestDisplayGeometry.screenFill; Core Animation scales it to the
// device's pixels), and presented; this happens only when a frame comes and when the view
// is made or put on screen (the session's last frame; no redraw timer).
// The surface is in use from the frame callback (CallbackBox) until the
// GPU copied it, so the renderer writes newer frames into the others
// meanwhile. The view's accessibility value counts the frames it
// presented ("N frames presented": the UI tests read it, as frames that
// came in the background were posted, not presented). Touches: every UIKit touch that
// begins on the display is a guest finger (GuestTouchTracker) in display
// pixels; one that leaves the display stays on its edge. They come from a
// gesture recognizer on the view (GuestTouchRecognizer), not the view's
// own touch methods: the window holds back from the view the end of a
// touch over the home indicator (about 0.4 s, Android's long press), not
// from a recognizer.
import IOSurface
import Metal
import QuartzCore
import SwiftUI
import UIKit

/// An IOSurface handed to a Metal completion handler
private struct HeldSurface: @unchecked Sendable {
    let surface: IOSurfaceRef
}

final class GuestDisplayUIView: UIView, GuestFrameSink {
    weak var session: GuestSession?
    /// A touch began on the view (the guest screen's panel gets out of the way)
    var onTouchBegan: (() -> Void)?
    private let metalLayer = CAMetalLayer()
    private let device = MTLCreateSystemDefaultDevice()
    private var queue: MTLCommandQueue?
    // textures of the renderer's surfaces (a ring of a few), by surface
    private var textures: [IOSurfaceID: (surface: IOSurfaceRef, texture: MTLTexture)] = [:]
    private var surfaceSize = CGSize.zero
    private var tracker = GuestTouchTracker<ObjectIdentifier>()
    /// Frames this view presented
    private var presented = 0

    override init(frame: CGRect) {
        super.init(frame: frame)
        backgroundColor = .black
        isMultipleTouchEnabled = true
        addGestureRecognizer(GuestTouchRecognizer(display: self))
        // one element whose touches go to the guest as they are
        isAccessibilityElement = true
        accessibilityIdentifier = "guest.display"
        accessibilityLabel = String(localized: "Android display")
        accessibilityTraits = [.allowsDirectInteraction]
        metalLayer.device = device
        metalLayer.pixelFormat = .bgra8Unorm
        metalLayer.framebufferOnly = false  // a blit destination
        metalLayer.isOpaque = true
        metalLayer.contentsGravity = .resize
        metalLayer.maximumDrawableCount = 3
        metalLayer.actions = ["bounds": NSNull(), "position": NSNull(), "contents": NSNull()]
        metalLayer.backgroundColor = UIColor.black.cgColor
        layer.addSublayer(metalLayer)
        queue = device?.makeCommandQueue()
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError("not from a nib") }

    /// The frames presented, read when asked (nothing per frame)
    override var accessibilityValue: String? {
        get { String(localized: "\(presented) frames presented", comment: "The guest display's accessibility value") }
        set {}
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        // the last frame again once the view is on screen (the session showed
        // it when the view was made, before it had a window)
        if window != nil, let session, session.display === self { session.redisplay() }
    }

    private var geometry: GuestDisplayGeometry {
        GuestDisplayGeometry(guest: session?.guestSize ?? CGSize(width: 720, height: 1280), view: bounds.size,
                             fill: GuestDisplayGeometry.screenFill)
    }

    // the element is where the display is drawn (aspect-fit in the view, or
    // filling it)
    override var accessibilityFrame: CGRect {
        get { UIAccessibility.convertToScreenCoordinates(geometry.displayRect, in: self) }
        set {}
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        metalLayer.frame = geometry.displayRect
        metalLayer.contentsScale = traitCollection.displayScale
        CATransaction.commit()
    }

    // ---- frames ----

    /// A frame the guest posted (main thread)
    func show(_ surface: IOSurfaceRef) {
        guard let device, let queue else { return }
        let w = IOSurfaceGetWidth(surface), h = IOSurfaceGetHeight(surface)
        guard w > 0, h > 0 else { return }
        let size = CGSize(width: w, height: h)
        if size != surfaceSize {
            surfaceSize = size
            metalLayer.drawableSize = size
            textures.removeAll()
            setNeedsLayout()
        }
        guard let texture = texture(for: surface, width: w, height: h, device: device),
              let drawable = metalLayer.nextDrawable(),
              let commands = queue.makeCommandBuffer(),
              let blit = commands.makeBlitCommandEncoder() else { return }
        let cw = min(w, drawable.texture.width), ch = min(h, drawable.texture.height)
        IOSurfaceIncrementUseCount(surface)
        blit.copy(from: texture, sourceSlice: 0, sourceLevel: 0, sourceOrigin: MTLOrigin(x: 0, y: 0, z: 0),
                  sourceSize: MTLSize(width: cw, height: ch, depth: 1), to: drawable.texture,
                  destinationSlice: 0, destinationLevel: 0, destinationOrigin: MTLOrigin(x: 0, y: 0, z: 0))
        blit.endEncoding()
        let held = HeldSurface(surface: surface)
        commands.addCompletedHandler { _ in IOSurfaceDecrementUseCount(held.surface) }
        commands.present(drawable)
        commands.commit()
        presented += 1
    }

    private func texture(for surface: IOSurfaceRef, width: Int, height: Int, device: MTLDevice) -> MTLTexture? {
        let id = IOSurfaceGetID(surface)
        if let t = textures[id], t.surface === surface { return t.texture }
        let d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: width, height: height,
                                                         mipmapped: false)
        d.usage = [.shaderRead]
        d.storageMode = .shared
        guard let t = device.makeTexture(descriptor: d, iosurface: surface, plane: 0) else { return nil }
        if textures.count >= 8 { textures.removeAll() }
        textures[id] = (surface, t)
        return t
    }

    func clear() {
        textures.removeAll()
        guard let queue, let drawable = metalLayer.nextDrawable(), let commands = queue.makeCommandBuffer() else {
            return
        }
        let pass = MTLRenderPassDescriptor()
        pass.colorAttachments[0].texture = drawable.texture
        pass.colorAttachments[0].loadAction = .clear
        pass.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)
        pass.colorAttachments[0].storeAction = .store
        commands.makeRenderCommandEncoder(descriptor: pass)?.endEncoding()
        commands.present(drawable)
        commands.commit()
    }

    // ---- touches: each one a finger (GuestTouchRecognizer's) ----

    // The view's own touch methods take the touches and do nothing: the
    // recognizer hands them over as they happen
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {}
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {}
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {}
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {}

    fileprivate func fingersBegan(_ touches: Set<UITouch>) {
        onTouchBegan?()
        let g = geometry
        var fingers: [GuestFinger] = []
        for t in touches {
            if let f = tracker.began(ObjectIdentifier(t), at: g.guestPoint(t.location(in: self), clamp: false)) {
                fingers.append(f)
            }
        }
        send(fingers)
    }

    fileprivate func fingersMoved(_ touches: Set<UITouch>) {
        let g = geometry
        var fingers: [GuestFinger] = []
        for t in touches {
            guard let p = g.guestPoint(t.location(in: self), clamp: true) else { continue }
            if let f = tracker.moved(ObjectIdentifier(t), to: p) { fingers.append(f) }
        }
        send(fingers)
    }

    /// Touches that ended or were cancelled: their fingers lifted
    fileprivate func fingersEnded(_ touches: Set<UITouch>) {
        let g = geometry
        var fingers: [GuestFinger] = []
        for t in touches {
            if let f = tracker.ended(ObjectIdentifier(t), at: g.guestPoint(t.location(in: self), clamp: true)) {
                fingers.append(f)
            }
        }
        send(fingers)
    }

    private func send(_ fingers: [GuestFinger]) {
        if !fingers.isEmpty { session?.touch(fingers) }
    }

    /// Lifts every finger (the view goes away, or the system took the
    /// touches)
    func liftAll() {
        send(tracker.liftAll())
    }
}

/// The display's touches as they happen: a gesture recognizer on the view
/// that never recognizes, so it cancels, delays and prevents nothing, and
/// hands each touch over to the view at once. The window's own recognizers
/// hold back from the view the end of a touch over the home indicator
/// until they ruled out the system's gesture (about 0.4 s however short the
/// tap, Android's long press: its navigation bar's keys there would not
/// work), but not from other recognizers. A touch the system takes (its
/// own gesture) ends the recognizer's touches: their fingers are lifted.
private final class GuestTouchRecognizer: UIGestureRecognizer {
    private weak var display: GuestDisplayUIView?
    /// The touches that began and did not end yet
    private var live = Set<ObjectIdentifier>()

    init(display: GuestDisplayUIView) {
        self.display = display
        super.init(target: nil, action: nil)
        cancelsTouchesInView = false
        delaysTouchesBegan = false
        delaysTouchesEnded = false
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        for t in touches { live.insert(ObjectIdentifier(t)) }
        display?.fingersBegan(touches)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent) {
        display?.fingersMoved(touches)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent) {
        lift(touches)
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent) {
        lift(touches)
    }

    /// The last touch ended: the recognizer fails (it never recognizes),
    /// ready for the next ones
    private func lift(_ touches: Set<UITouch>) {
        display?.fingersEnded(touches)
        for t in touches { live.remove(ObjectIdentifier(t)) }
        if live.isEmpty { state = .failed }
    }

    /// Also when another recognizer took the touches: any finger still down
    /// is lifted
    override func reset() {
        super.reset()
        if !live.isEmpty {
            live.removeAll()
            display?.liftAll()
        }
    }

    override func canPrevent(_ preventedGestureRecognizer: UIGestureRecognizer) -> Bool { false }
}

/// The display view in SwiftUI
struct GuestDisplay: UIViewRepresentable {
    @EnvironmentObject private var session: GuestSession
    /// A touch began on the display
    var onTouch: () -> Void = {}

    func makeUIView(context: Context) -> GuestDisplayUIView {
        let view = GuestDisplayUIView(frame: .zero)
        view.session = session
        view.onTouchBegan = onTouch
        session.display = view
        return view
    }

    func updateUIView(_ view: GuestDisplayUIView, context: Context) {
        view.onTouchBegan = onTouch
        view.setNeedsLayout()
    }

    static func dismantleUIView(_ view: GuestDisplayUIView, coordinator: ()) {
        view.liftAll()
    }
}
