// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest display and its input on macOS. The display is a layer whose
// contents are the IOSurface of the last frame the guest posted, set only
// when a frame comes (no redraw timer), aspect-fit; the shown surface's
// use count is held so the renderer writes another one.
//
// Input: the mouse is one finger; a scroll (two fingers on a trackpad, a
// wheel) a one-finger drag; a pinch and a rotation two fingers about the
// pointer; the right button Back. Keys that are not text (Return, arrows,
// Backspace, Escape, F keys, Control combinations) go to the virtio
// keyboard as the stock layout's keys; text comes through NSTextInputClient
// from the input method, marked text (a composition) shown at the bottom
// until it is committed, and the committed text goes to the guest as text
// (US-layout keys, the rest pasted through the guest's clipboard; the
// stock image's input method has no key path for it). Command-V pastes the
// host's clipboard, Command-C and Command-X copy and cut in the guest,
// Command-A selects all.
import AppKit
import IOSurface

final class GuestDisplayView: NSView, @preconcurrency NSTextInputClient, GuestFrameSink {
    weak var session: GuestSession?
    private let surfaceLayer = CALayer()
    private var shown: IOSurfaceRef?
    private let markedLabel = NSTextField(labelWithString: "")

    // a composition of the input method, and what the current key event did
    private var marked = NSMutableAttributedString()
    private var currentEvent: NSEvent?
    private var keyHandled = false
    // host key codes whose guest key is down, and the modifiers sent
    private var keysDown: [UInt16: (code: UInt16, shift: Bool)] = [:]
    private var controlDown = false

    private var fingerDown = false
    private var scroll = ScrollDrag()
    private var twoFingers: TwoFingerGesture?

    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        layer?.backgroundColor = NSColor.black.cgColor
        surfaceLayer.contentsGravity = .resizeAspect
        surfaceLayer.actions = ["contents": NSNull(), "bounds": NSNull(), "position": NSNull()]
        layer?.addSublayer(surfaceLayer)
        markedLabel.isHidden = true
        markedLabel.drawsBackground = true
        markedLabel.backgroundColor = NSColor.windowBackgroundColor.withAlphaComponent(0.9)
        markedLabel.font = .systemFont(ofSize: 18)
        markedLabel.translatesAutoresizingMaskIntoConstraints = false
        addSubview(markedLabel)
        NSLayoutConstraint.activate([
            markedLabel.centerXAnchor.constraint(equalTo: centerXAnchor),
            markedLabel.bottomAnchor.constraint(equalTo: bottomAnchor, constant: -24),
        ])
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError("not from a nib") }

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func layout() {
        super.layout()
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        surfaceLayer.frame = bounds
        CATransaction.commit()
    }

    // ---- frames ----

    /// A frame the guest posted (main thread)
    func show(_ surface: IOSurfaceRef) {
        if let shown, shown === surface { return }
        IOSurfaceIncrementUseCount(surface)
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        surfaceLayer.contents = surface
        CATransaction.commit()
        if let shown { IOSurfaceDecrementUseCount(shown) }
        shown = surface
    }

    func clear() {
        surfaceLayer.contents = nil
        if let shown { IOSurfaceDecrementUseCount(shown) }
        shown = nil
    }

    private var geometry: GuestDisplayGeometry {
        GuestDisplayGeometry(guest: session?.guestSize ?? CGSize(width: 720, height: 1280), view: bounds.size)
    }

    private func guestPoint(_ event: NSEvent, clamp: Bool) -> CGPoint? {
        geometry.guestPoint(convert(event.locationInWindow, from: nil), clamp: clamp)
    }

    // ---- the mouse: one finger ----

    override func mouseDown(with event: NSEvent) {
        window?.makeFirstResponder(self)
        guard let p = guestPoint(event, clamp: false) else { return }
        fingerDown = true
        session?.touch([GuestFinger(id: 0, down: true, x: p.x, y: p.y)])
    }

    override func mouseDragged(with event: NSEvent) {
        guard fingerDown, let p = guestPoint(event, clamp: true) else { return }
        session?.touch([GuestFinger(id: 0, down: true, x: p.x, y: p.y)])
    }

    override func mouseUp(with event: NSEvent) {
        guard fingerDown else { return }
        fingerDown = false
        let p = guestPoint(event, clamp: true) ?? .zero
        session?.touch([GuestFinger(id: 0, down: false, x: p.x, y: p.y)])
    }

    override func rightMouseDown(with event: NSEvent) {
        session?.key(GuestKeys.back, down: true)
    }

    override func rightMouseUp(with event: NSEvent) {
        session?.key(GuestKeys.back, down: false)
    }

    // ---- gestures: a scroll drags, a pinch and a rotation are two fingers ----

    private var pixelsPerPoint: Double {
        let r = geometry.displayRect
        return r.width > 0 ? geometry.guest.width / r.width : 1
    }

    override func scrollWheel(with event: NSEvent) {
        guard !fingerDown, twoFingers == nil else { return }
        let size = geometry.guest
        let scale = pixelsPerPoint * (event.hasPreciseScrollingDeltas ? 1 : 20)
        let dx = event.scrollingDeltaX * scale, dy = event.scrollingDeltaY * scale
        if event.phase.contains(.began) {
            guard let p = guestPoint(event, clamp: false) else { return }
            session?.touch([scroll.begin(at: p)])
        } else if event.phase.contains(.changed) {
            if let f = scroll.move(dx: dx, dy: dy, bounds: size) { session?.touch([f]) }
        } else if event.phase.contains(.ended) || event.phase.contains(.cancelled) {
            if let f = scroll.end() { session?.touch([f]) }
        } else if event.phase.isEmpty && event.momentumPhase.isEmpty {
            // a wheel without phases: one short drag per notch
            guard let p = guestPoint(event, clamp: false) else { return }
            var drag = ScrollDrag()
            var fingers = [drag.begin(at: p)]
            if let f = drag.move(dx: dx, dy: dy, bounds: size) { fingers.append(f) }
            if let f = drag.end() { fingers.append(f) }
            for f in fingers { session?.touch([f]) }
        }
    }

    private func gesture(_ event: NSEvent, apply: (inout TwoFingerGesture) -> [GuestFinger]) {
        if event.phase.contains(.began), twoFingers == nil, !fingerDown,
           let p = guestPoint(event, clamp: false) {
            var g = TwoFingerGesture(center: p, span: geometry.guest.width / 4, bounds: geometry.guest)
            session?.touch(g.begin())
            twoFingers = g
        }
        guard var g = twoFingers else { return }
        session?.touch(apply(&g))
        if event.phase.contains(.ended) || event.phase.contains(.cancelled) {
            session?.touch(g.end())
            twoFingers = nil
        } else {
            twoFingers = g
        }
    }

    override func magnify(with event: NSEvent) {
        gesture(event) { $0.magnify(by: event.magnification) }
    }

    override func rotate(with event: NSEvent) {
        gesture(event) { $0.rotate(by: Double(event.rotation)) }
    }

    // ---- keys ----

    override func flagsChanged(with event: NSEvent) {
        // Control goes to the guest (its shortcuts); Shift wraps each key
        // that needs it, Option and Caps Lock shape the input method's text
        let control = event.modifierFlags.contains(.control)
        if control != controlDown {
            controlDown = control
            session?.key(GuestKeys.leftCtrl, down: control)
        }
    }

    override func performKeyEquivalent(with event: NSEvent) -> Bool {
        guard event.type == .keyDown, window?.firstResponder === self,
              event.modifierFlags.intersection(.deviceIndependentFlagsMask).subtracting([.shift, .capsLock]) == .command
        else { return super.performKeyEquivalent(with: event) }
        switch event.charactersIgnoringModifiers?.lowercased() {
        case "v":
            session?.pasteHostClipboard()
        case "c":
            press(GuestKeys.copy)
        case "x":
            press(GuestKeys.cut)
        case "a":
            session?.key(GuestKeys.leftCtrl, down: true)
            press(GuestKeys.a)
            if !controlDown { session?.key(GuestKeys.leftCtrl, down: false) }
        default:
            return super.performKeyEquivalent(with: event)
        }
        return true
    }

    private func press(_ code: UInt16) {
        session?.key(code, down: true)
        session?.key(code, down: false)
    }

    /// The guest key of a host key event down (with Shift around it when
    /// the event has it), remembered until its key up
    private func sendKeyDown(_ event: NSEvent) {
        guard let code = GuestKeys.fromMac(event.keyCode) else { return }
        let shift = event.modifierFlags.contains(.shift)
        if shift { session?.key(GuestKeys.leftShift, down: true) }
        session?.key(code, down: true)
        if event.isARepeat, keysDown[event.keyCode] != nil {
            // a repeat: Android repeats on its own; the down again is a new press
            session?.key(code, down: false)
            session?.key(code, down: true)
        }
        keysDown[event.keyCode] = (code, shift)
    }

    override func keyDown(with event: NSEvent) {
        if event.modifierFlags.contains(.control) && !hasMarkedText() {
            // Control combinations are the guest's shortcuts: keys, not text
            sendKeyDown(event)
            return
        }
        currentEvent = event
        keyHandled = false
        let consumed = inputContext?.handleEvent(event) ?? false
        currentEvent = nil
        // keys no input method takes (F keys, volume): as keys
        if !consumed && !keyHandled && !hasMarkedText() { sendKeyDown(event) }
    }

    override func keyUp(with event: NSEvent) {
        guard let down = keysDown.removeValue(forKey: event.keyCode) else { return }
        session?.key(down.code, down: false)
        if down.shift { session?.key(GuestKeys.leftShift, down: false) }
    }

    // ---- NSTextInputClient ----

    func insertText(_ string: Any, replacementRange: NSRange) {
        let text = (string as? NSAttributedString)?.string ?? (string as? String) ?? ""
        let hadMarked = hasMarkedText()
        unmarkText()
        keyHandled = true
        guard !text.isEmpty else { return }
        if !hadMarked, let event = currentEvent, text == "\r" || text == "\t" || text == "\u{1b}" {
            sendKeyDown(event)
            return
        }
        // committed text: the guest's input method gets it as text
        session?.text(text)
    }

    override func doCommand(by selector: Selector) {
        // Return, Backspace, arrows, Tab, Escape...: the key itself
        keyHandled = true
        if let event = currentEvent { sendKeyDown(event) }
    }

    func setMarkedText(_ string: Any, selectedRange: NSRange, replacementRange: NSRange) {
        keyHandled = true
        if let a = string as? NSAttributedString {
            marked = NSMutableAttributedString(attributedString: a)
        } else {
            marked = NSMutableAttributedString(string: string as? String ?? "")
        }
        markedLabel.stringValue = marked.string
        markedLabel.isHidden = marked.length == 0
    }

    func unmarkText() {
        marked = NSMutableAttributedString()
        markedLabel.stringValue = ""
        markedLabel.isHidden = true
    }

    func selectedRange() -> NSRange { NSRange(location: marked.length, length: 0) }

    func markedRange() -> NSRange {
        marked.length > 0 ? NSRange(location: 0, length: marked.length) : NSRange(location: NSNotFound, length: 0)
    }

    func hasMarkedText() -> Bool { marked.length > 0 }

    func attributedSubstring(forProposedRange range: NSRange, actualRange: NSRangePointer?) -> NSAttributedString? {
        guard range.location != NSNotFound, NSMaxRange(range) <= marked.length else { return nil }
        actualRange?.pointee = range
        return marked.attributedSubstring(from: range)
    }

    func validAttributesForMarkedText() -> [NSAttributedString.Key] { [.underlineStyle] }

    func firstRect(forCharacterRange range: NSRange, actualRange: NSRangePointer?) -> NSRect {
        // the input method's candidates go next to the composition
        let r = markedLabel.isHidden
            ? NSRect(x: bounds.midX, y: bounds.maxY - 48, width: 1, height: 24)
            : markedLabel.frame
        return window?.convertToScreen(convert(r, to: nil)) ?? .zero
    }

    func characterIndex(for point: NSPoint) -> Int { NSNotFound }
}
