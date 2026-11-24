// SPDX-License-Identifier: GPL-2.0-or-later
//
// An input method's text to the guest on iOS (UITextInput, UI/
// GuestTextInput.swift), as the macOS viewer's NSTextInputClient sends it:
// the document an input method edits is only its composition (marked text,
// a Chinese or Japanese keyboard's), which the app shows until it is
// committed; committed text goes to the guest as text (van_vm_text():
// US-layout keys, everything else through the guest's clipboard and the
// paste key), Return without a composition as the Enter key, Backspace
// without one as the Backspace key. Which hardware keys go to the guest as
// keys and which to the input method (GuestKeys.hidGoesToGuest).
// Foundation only, so the model tests check it on macOS and iOS.
import Foundation

/// What an input method's edit sends to the guest
enum GuestTextAction: Equatable, Sendable {
    /// Committed text (van_vm_text())
    case text(String)
    /// A key pressed and released (a Linux key code of qwerty2.kl)
    case key(UInt16)
}

/// The composition: the marked text and the selection in it (UTF-16
/// offsets, as UITextInput counts)
struct GuestComposition: Equatable, Sendable {
    private(set) var marked = ""
    private(set) var selection = NSRange(location: 0, length: 0)

    var isComposing: Bool { !marked.isEmpty }
    /// The document's length (UTF-16 units)
    var length: Int { (marked as NSString).length }

    /// insertText(_:): the text replaces the composition and is committed;
    /// a Return with no composition is the Enter key
    mutating func insert(_ text: String) -> [GuestTextAction] {
        let composing = isComposing
        set("")
        guard !text.isEmpty else { return [] }
        if !composing, text == "\n" { return [.key(GuestKeys.enter)] }
        return [.text(text)]
    }

    /// deleteBackward(): the Backspace key, or in the composition the
    /// selected text, else the character before the caret (none at its
    /// start), the caret then where it was deleted (an input method edits
    /// its composition with setMarked)
    mutating func deleteBackward() -> [GuestTextAction] {
        guard isComposing else { return [.key(GuestKeys.backspace)] }
        let text = marked as NSString
        var range = selection
        if range.length == 0 {
            guard range.location > 0 else { return [] }
            range = text.rangeOfComposedCharacterSequence(at: range.location - 1)
        }
        set(text.replacingCharacters(in: range, with: ""), selection: NSRange(location: range.location, length: 0))
        return []
    }

    /// setMarkedText(_:selectedRange:): the composition as the input method
    /// has it, the selection clamped into it
    mutating func setMarked(_ text: String?, selected: NSRange) {
        set(text ?? "", selection: selected)
    }

    /// unmarkText(): the composition as it stands is committed
    mutating func unmark() -> [GuestTextAction] {
        let text = marked
        set("")
        return text.isEmpty ? [] : [.text(text)]
    }

    /// replace(_:withText:) of [lower, upper) in the composition (it stays
    /// marked; nothing is committed)
    mutating func replace(_ lower: Int, _ upper: Int, with text: String) {
        let lo = clamp(min(lower, upper)), hi = clamp(max(lower, upper))
        set((marked as NSString).replacingCharacters(in: NSRange(location: lo, length: hi - lo), with: text))
    }

    /// The text of [lower, upper), clamped into the composition
    func text(_ lower: Int, _ upper: Int) -> String {
        let lo = clamp(min(lower, upper)), hi = clamp(max(lower, upper))
        return (marked as NSString).substring(with: NSRange(location: lo, length: hi - lo))
    }

    /// The selection set by the text system (selectedTextRange)
    mutating func select(_ lower: Int, _ upper: Int) {
        let lo = clamp(min(lower, upper)), hi = clamp(max(lower, upper))
        selection = NSRange(location: lo, length: hi - lo)
    }

    func clamp(_ i: Int) -> Int { min(max(i, 0), length) }

    /// The composition, the selection clamped into it (default: the caret at its end)
    private mutating func set(_ text: String, selection selected: NSRange? = nil) {
        marked = text
        let n = length
        guard let s = selected, s.location != NSNotFound else {
            selection = NSRange(location: n, length: 0)
            return
        }
        let lo = min(max(s.location, 0), n)
        selection = NSRange(location: lo, length: min(max(s.length, 0), n - lo))
    }
}

extension GuestKeys {
    /// HID usages (page 7) of keys that are not text: Escape, Tab, F1-F4,
    /// F10, Home, forward Delete, End, the arrows, Menu, Cut, Copy, Paste,
    /// the volume keys
    static let hidNonText: Set<Int> = [
        0x29, 0x2B, 0x3A, 0x3B, 0x3C, 0x3D, 0x43, 0x4A, 0x4C, 0x4D, 0x4F, 0x50, 0x51, 0x52,
        0x76, 0x7B, 0x7C, 0x7D, 0x80, 0x81,
    ]

    /// Whether a hardware key goes to the guest as its key (keys that are
    /// not text, and any key with Control held) rather than to the input
    /// method (text, Return, Backspace; every key while it composes, whose
    /// arrows and Escape choose and cancel). Control itself is the guest's
    /// (`hidControl`).
    static func hidGoesToGuest(_ usage: Int, control: Bool, composing: Bool) -> Bool {
        guard !composing, fromHID(usage) != nil else { return false }
        return control || hidNonText.contains(usage)
    }

    /// The HID usages of Left and Right Control
    static let hidControl: Set<Int> = [0xE0, 0xE4]
}
