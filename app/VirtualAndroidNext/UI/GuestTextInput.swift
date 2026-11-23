// SPDX-License-Identifier: GPL-2.0-or-later
//
// Text and keys to the guest on iOS, as the macOS viewer's NSTextInputClient
// sends them: a view that is the first responder while the guest takes
// the keyboard (the keyboard button of GuestScreen), a UITextInput whose
// document is only the input method's composition (GuestComposition: marked
// text, a Chinese or Japanese keyboard's), shown over the display until it
// is committed. Committed text goes to the guest with van_vm_text()
// (US-layout keys, the rest pasted through the guest's clipboard); Return
// is the Enter key, Backspace with no composition the Backspace key. A
// hardware keyboard's keys that are not text (arrows, Escape, Tab, F1-F4,
// F10, Home, End, forward Delete, volume) and Control combinations go to
// the virtio keyboard as the stock layout's keys (GuestKeys.hidGoesToGuest,
// Shift around them as held) while nothing is composed; the other keys
// reach the input method. Command-V pastes the host's clipboard,
// Command-C and Command-X copy and cut in the guest, Command-A selects all.
// The view takes user interaction (UIKit sends presses only to such a
// view) and no touches (hitTest: they stay the display's).
import SwiftUI
import UIKit

/// A position in the composition (a UTF-16 offset)
final class GuestTextPosition: UITextPosition {
    let offset: Int
    init(_ offset: Int) { self.offset = offset }
}

final class GuestTextRange: UITextRange {
    let lower: Int
    let upper: Int
    init(_ lower: Int, _ upper: Int) {
        self.lower = min(lower, upper)
        self.upper = max(lower, upper)
    }
    override var start: UITextPosition { GuestTextPosition(lower) }
    override var end: UITextPosition { GuestTextPosition(upper) }
    override var isEmpty: Bool { lower == upper }
}

final class GuestTextInputView: UIView, UITextInput {
    weak var session: GuestSession?
    /// The composition changed (it is shown over the display)
    var onComposition: ((String) -> Void)?
    /// The view stopped being the first responder (the keyboard went away)
    var onResign: (() -> Void)?

    private var composition = GuestComposition()
    // hardware keys sent as guest keys, by HID usage: (guest key, Shift sent)
    private var keysDown: [Int: (code: UInt16, shift: Bool)] = [:]
    private var controlDown = false

    override var canBecomeFirstResponder: Bool { true }

    // no touches (the display's); interaction stays enabled for the presses
    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? { nil }

    override func resignFirstResponder() -> Bool {
        let resigned = super.resignFirstResponder()
        if resigned {
            releaseKeys()
            onResign?()
        }
        return resigned
    }

    // ---- UITextInputTraits: text as typed, no corrections ----

    var autocorrectionType: UITextAutocorrectionType = .no
    var autocapitalizationType: UITextAutocapitalizationType = .none
    var spellCheckingType: UITextSpellCheckingType = .no
    var smartQuotesType: UITextSmartQuotesType = .no
    var smartDashesType: UITextSmartDashesType = .no
    var smartInsertDeleteType: UITextSmartInsertDeleteType = .no
    var inlinePredictionType: UITextInlinePredictionType = .no
    var keyboardType: UIKeyboardType = .default
    var keyboardAppearance: UIKeyboardAppearance = .dark
    var returnKeyType: UIReturnKeyType = .default

    // ---- the edits ----

    /// An edit of the composition, then what it sends to the guest
    private func edit(_ change: (inout GuestComposition) -> [GuestTextAction]) {
        inputDelegate?.textWillChange(self)
        let before = composition.marked
        let actions = change(&composition)
        inputDelegate?.textDidChange(self)
        if composition.marked != before { onComposition?(composition.marked) }
        for action in actions {
            switch action {
            case .text(let s): session?.text(s)
            case .key(let code): session?.press(code)
            }
        }
    }

    // ---- UIKeyInput ----

    var hasText: Bool { composition.isComposing }

    func insertText(_ text: String) { edit { $0.insert(text) } }

    func deleteBackward() { edit { $0.deleteBackward() } }

    // ---- the composition (marked text) ----

    func setMarkedText(_ markedText: String?, selectedRange: NSRange) {
        edit {
            $0.setMarked(markedText, selected: selectedRange)
            return []
        }
    }

    func unmarkText() { edit { $0.unmark() } }

    var markedTextRange: UITextRange? {
        composition.isComposing ? GuestTextRange(0, composition.length) : nil
    }

    var markedTextStyle: [NSAttributedString.Key: Any]?

    var selectedTextRange: UITextRange? {
        get {
            let s = composition.selection
            return GuestTextRange(s.location, s.location + s.length)
        }
        set {
            guard let r = newValue as? GuestTextRange else { return }
            composition.select(r.lower, r.upper)
        }
    }

    // ---- the document: the composition only ----

    func text(in range: UITextRange) -> String? {
        guard let r = range as? GuestTextRange else { return nil }
        return composition.text(r.lower, r.upper)
    }

    func replace(_ range: UITextRange, withText text: String) {
        guard let r = range as? GuestTextRange else { return }
        edit {
            $0.replace(r.lower, r.upper, with: text)
            return []
        }
    }

    var beginningOfDocument: UITextPosition { GuestTextPosition(0) }
    var endOfDocument: UITextPosition { GuestTextPosition(composition.length) }

    func textRange(from fromPosition: UITextPosition, to toPosition: UITextPosition) -> UITextRange? {
        guard let a = fromPosition as? GuestTextPosition, let b = toPosition as? GuestTextPosition else { return nil }
        return GuestTextRange(a.offset, b.offset)
    }

    func position(from position: UITextPosition, offset: Int) -> UITextPosition? {
        guard let p = position as? GuestTextPosition else { return nil }
        let o = p.offset + offset
        return o < 0 || o > composition.length ? nil : GuestTextPosition(o)
    }

    func position(from position: UITextPosition, in direction: UITextLayoutDirection,
                  offset: Int) -> UITextPosition? {
        switch direction {
        case .left, .up: return self.position(from: position, offset: -offset)
        default: return self.position(from: position, offset: offset)
        }
    }

    func compare(_ position: UITextPosition, to other: UITextPosition) -> ComparisonResult {
        let a = (position as? GuestTextPosition)?.offset ?? 0, b = (other as? GuestTextPosition)?.offset ?? 0
        return a < b ? .orderedAscending : (a > b ? .orderedDescending : .orderedSame)
    }

    func offset(from: UITextPosition, to toPosition: UITextPosition) -> Int {
        ((toPosition as? GuestTextPosition)?.offset ?? 0) - ((from as? GuestTextPosition)?.offset ?? 0)
    }

    weak var inputDelegate: UITextInputDelegate?

    lazy var tokenizer: UITextInputTokenizer = UITextInputStringTokenizer(textInput: self)

    func position(within range: UITextRange, farthestIn direction: UITextLayoutDirection) -> UITextPosition? {
        guard let r = range as? GuestTextRange else { return nil }
        switch direction {
        case .left, .up: return GuestTextPosition(r.lower)
        default: return GuestTextPosition(r.upper)
        }
    }

    func characterRange(byExtending position: UITextPosition,
                        in direction: UITextLayoutDirection) -> UITextRange? {
        guard let p = position as? GuestTextPosition else { return nil }
        switch direction {
        case .left, .up: return GuestTextRange(0, p.offset)
        default: return GuestTextRange(p.offset, composition.length)
        }
    }

    func baseWritingDirection(for position: UITextPosition,
                              in direction: UITextStorageDirection) -> NSWritingDirection { .natural }

    func setBaseWritingDirection(_ writingDirection: NSWritingDirection, for range: UITextRange) {}

    // an input method's candidates (a floating window) go to the view's
    // place, the bottom of the display where the composition is shown
    func firstRect(for range: UITextRange) -> CGRect { bounds }

    func caretRect(for position: UITextPosition) -> CGRect { CGRect(x: bounds.maxX, y: 0, width: 1, height: bounds.height) }

    func selectionRects(for range: UITextRange) -> [UITextSelectionRect] { [] }

    func closestPosition(to point: CGPoint) -> UITextPosition? { GuestTextPosition(composition.length) }

    func closestPosition(to point: CGPoint, within range: UITextRange) -> UITextPosition? {
        (range as? GuestTextRange).map { GuestTextPosition($0.upper) }
    }

    func characterRange(at point: CGPoint) -> UITextRange? { nil }

    // ---- a hardware keyboard ----

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        var rest = Set<UIPress>()
        for press in presses {
            guard let key = press.key else { rest.insert(press); continue }
            let usage = key.keyCode.rawValue
            if GuestKeys.hidControl.contains(usage) {  // Control: the guest's shortcuts
                controlDown = true
                session?.key(GuestKeys.leftCtrl, down: true)
                continue
            }
            guard GuestKeys.hidGoesToGuest(usage, control: controlDown, composing: composition.isComposing),
                  let code = GuestKeys.fromHID(usage) else { rest.insert(press); continue }
            let shift = key.modifierFlags.contains(.shift)
            if shift { session?.key(GuestKeys.leftShift, down: true) }
            session?.key(code, down: true)
            keysDown[usage] = (code, shift)
        }
        if !rest.isEmpty { super.pressesBegan(rest, with: event) }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let rest = release(presses)
        if !rest.isEmpty { super.pressesEnded(rest, with: event) }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let rest = release(presses)
        if !rest.isEmpty { super.pressesCancelled(rest, with: event) }
    }

    /// The guest keys of these presses up; the presses the guest did not get
    private func release(_ presses: Set<UIPress>) -> Set<UIPress> {
        var rest = Set<UIPress>()
        for press in presses {
            guard let key = press.key else { rest.insert(press); continue }
            let usage = key.keyCode.rawValue
            if GuestKeys.hidControl.contains(usage) {
                controlDown = false
                session?.key(GuestKeys.leftCtrl, down: false)
                continue
            }
            guard let down = keysDown.removeValue(forKey: usage) else { rest.insert(press); continue }
            session?.key(down.code, down: false)
            if down.shift { session?.key(GuestKeys.leftShift, down: false) }
        }
        return rest
    }

    /// Every guest key still down goes up (the keyboard went away)
    private func releaseKeys() {
        for (_, down) in keysDown {
            session?.key(down.code, down: false)
            if down.shift { session?.key(GuestKeys.leftShift, down: false) }
        }
        keysDown.removeAll()
        if controlDown {
            controlDown = false
            session?.key(GuestKeys.leftCtrl, down: false)
        }
    }

    // ---- Command-V, -C, -X, -A ----

    override func canPerformAction(_ action: Selector, withSender sender: Any?) -> Bool {
        switch action {
        case #selector(paste(_:)), #selector(copy(_:)), #selector(cut(_:)), #selector(selectAll(_:)):
            return session?.phase == .running
        default:
            return super.canPerformAction(action, withSender: sender)
        }
    }

    override func paste(_ sender: Any?) { session?.pasteHostClipboard() }

    override func copy(_ sender: Any?) { session?.press(GuestKeys.copy) }

    override func cut(_ sender: Any?) { session?.press(GuestKeys.cut) }

    override func selectAll(_ sender: Any?) {
        session?.key(GuestKeys.leftCtrl, down: true)
        session?.press(GuestKeys.a)
        if !controlDown { session?.key(GuestKeys.leftCtrl, down: false) }
    }
}

/// The text input in SwiftUI: the first responder while `active`; a
/// keyboard that goes away by itself makes it inactive
struct GuestTextInput: UIViewRepresentable {
    @EnvironmentObject private var session: GuestSession
    @Binding var active: Bool
    @Binding var composition: String

    func makeUIView(context: Context) -> GuestTextInputView {
        let view = GuestTextInputView(frame: .zero)
        view.session = session
        view.accessibilityIdentifier = "guest.textInput"
        let text = $composition, on = $active
        view.onComposition = { text.wrappedValue = $0 }
        view.onResign = { on.wrappedValue = false }
        return view
    }

    func updateUIView(_ view: GuestTextInputView, context: Context) {
        view.session = session
        let active = self.active
        DispatchQueue.main.async {
            if active, !view.isFirstResponder {
                _ = view.becomeFirstResponder()
            } else if !active, view.isFirstResponder {
                // a composition in progress is committed first
                view.unmarkText()
                _ = view.resignFirstResponder()
            }
        }
    }
}
