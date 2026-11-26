// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host keys to the guest's virtio keyboard ("qwerty2"): Linux key codes
// (input-event-codes.h) of the keys the stock /vendor/usr/keylayout/
// qwerty2.kl maps (devices' VirtioKeyboard::stock_keys(); the
// app-key-table check compares the two lists). macOS virtual key codes
// (Carbon's kVK_*) and the USB HID usages of iOS hardware keyboards
// (UIKeyboardHIDUsage, page 7) map to them; keys the layout lacks map to
// nothing. Home and End move the caret (MOVE_HOME, MOVE_END), as on a
// hardware keyboard: the layout's 102 and 107 are the Home button and End
// Call (the display off). Foundation only: the iOS app and the macOS viewer
// share it.
import Foundation

enum GuestKeys {
    // input-event-codes.h
    static let esc: UInt16 = 1
    static let backspace: UInt16 = 14
    static let tab: UInt16 = 15
    static let enter: UInt16 = 28
    static let leftCtrl: UInt16 = 29
    static let leftShift: UInt16 = 42
    static let rightShift: UInt16 = 54
    static let leftAlt: UInt16 = 56
    static let space: UInt16 = 57
    static let capsLock: UInt16 = 58
    static let rightCtrl: UInt16 = 97
    static let rightAlt: UInt16 = 100
    static let home: UInt16 = 102  // qwerty2.kl: HOME, the Home button
    static let up: UInt16 = 103
    static let left: UInt16 = 105
    static let right: UInt16 = 106
    static let endCall: UInt16 = 107  // qwerty2.kl: ENDCALL, the display off
    static let down: UInt16 = 108
    static let delete: UInt16 = 111
    static let volumeDown: UInt16 = 114
    static let volumeUp: UInt16 = 115
    static let power: UInt16 = 116
    static let copy: UInt16 = 133
    static let paste: UInt16 = 135
    static let cut: UInt16 = 137
    static let menu: UInt16 = 139
    static let back: UInt16 = 158
    static let appSwitch: UInt16 = 580  // qwerty2.kl: APP_SWITCH, Recents
    static let moveHome: UInt16 = 452  // qwerty2.kl: MOVE_HOME
    static let moveEnd: UInt16 = 453  // qwerty2.kl: MOVE_END
    static let a: UInt16 = 30

    /// The keys of qwerty2.kl (API 35-37; API 33 and 34 lay the keyboard out
    /// with a qwerty.kl that lacks some, which the runtime sends otherwise:
    /// runtime/README.md, Input), as VirtioKeyboard::stock_keys()
    static let stock: Set<UInt16> = [
        399, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 158, 230, 60, 107, 62, 229, 139, 59,
        127, 217, 228, 227, 231, 61, 232, 108, 103, 102, 105, 106, 115, 114, 116, 212, 16, 17, 18,
        19, 20, 21, 22, 23, 24, 25, 26, 27, 43, 30, 31, 32, 33, 34, 35, 36, 37, 38,
        39, 40, 14, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 28, 56, 100, 42, 54, 29,
        97, 15, 57, 150, 155, 58, 12, 13, 215, 1, 68, 580, 160, 161, 163, 164, 165, 166, 167,
        168, 142, 581, 582, 583, 584, 585, 137, 133, 135, 111, 452, 453,
    ]

    /// A macOS virtual key code (kVK_*, Carbon HIToolbox Events.h) to the
    /// guest's key; nil for a key qwerty2.kl does not have
    static func fromMac(_ keyCode: UInt16) -> UInt16? {
        guard let code = macTable[keyCode], stock.contains(code) else { return nil }
        return code
    }

    /// A USB HID keyboard usage (page 7; iOS UIKeyboardHIDUsage) to the
    /// guest's key; nil for a key qwerty2.kl does not have
    static func fromHID(_ usage: Int) -> UInt16? {
        guard let code = hidTable[usage], stock.contains(code) else { return nil }
        return code
    }

    // kVK_* -> KEY_*
    static let macTable: [UInt16: UInt16] = [
        0x00: 30, 0x0B: 48, 0x08: 46, 0x02: 32, 0x0E: 18, 0x03: 33, 0x05: 34, 0x04: 35, 0x22: 23,
        0x26: 36, 0x28: 37, 0x25: 38, 0x2E: 50, 0x2D: 49, 0x1F: 24, 0x23: 25, 0x0C: 16, 0x0F: 19,
        0x01: 31, 0x11: 20, 0x20: 22, 0x09: 47, 0x0D: 17, 0x07: 45, 0x10: 21, 0x06: 44,  // A..Z
        0x12: 2, 0x13: 3, 0x14: 4, 0x15: 5, 0x17: 6, 0x16: 7, 0x1A: 8, 0x1C: 9, 0x19: 10, 0x1D: 11,  // 1..0
        0x1B: 12, 0x18: 13, 0x21: 26, 0x1E: 27, 0x2A: 43, 0x29: 39, 0x27: 40,  // - = [ ] \ ; '
        0x2B: 51, 0x2F: 52, 0x2C: 53,  // , . /
        0x24: 28, 0x4C: 28, 0x30: 15, 0x31: 57, 0x33: 14, 0x35: 1, 0x75: 111,  // Return, Enter, Tab, Space, Delete, Esc, Fwd Delete
        0x38: 42, 0x3C: 54, 0x3B: 29, 0x3E: 97, 0x3A: 56, 0x3D: 100, 0x39: 58,  // Shift, Ctrl, Option, Caps Lock
        0x7B: 105, 0x7C: 106, 0x7D: 108, 0x7E: 103,  // arrows
        0x73: 452, 0x77: 453,  // Home, End: MOVE_HOME, MOVE_END
        0x7A: 59, 0x78: 60, 0x63: 61, 0x76: 62, 0x6D: 68,  // F1 F2 F3 F4 F10
        0x48: 115, 0x49: 114,  // Volume Up, Down
    ]

    // HID usage (page 7) -> KEY_*
    static let hidTable: [Int: UInt16] = {
        var t: [Int: UInt16] = [:]
        let letters: [UInt16] = [30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22,
                                 47, 17, 45, 21, 44]
        for (i, code) in letters.enumerated() { t[0x04 + i] = code }  // a..z
        for i in 0..<9 { t[0x1E + i] = UInt16(2 + i) }  // 1..9
        t[0x27] = 11  // 0
        let rest: [Int: UInt16] = [
            0x28: 28, 0x29: 1, 0x2A: 14, 0x2B: 15, 0x2C: 57, 0x2D: 12, 0x2E: 13, 0x2F: 26, 0x30: 27, 0x31: 43,
            0x33: 39, 0x34: 40, 0x36: 51, 0x37: 52, 0x38: 53, 0x39: 58, 0x3A: 59, 0x3B: 60, 0x3C: 61, 0x3D: 62,
            0x43: 68, 0x4A: 452, 0x4C: 111, 0x4D: 453, 0x4F: 106, 0x50: 105, 0x51: 108, 0x52: 103, 0x58: 28,
            0x76: 139, 0x7B: 137, 0x7C: 133, 0x7D: 135, 0x80: 115, 0x81: 114,
            0xE0: 29, 0xE1: 42, 0xE2: 56, 0xE4: 97, 0xE5: 54, 0xE6: 100,
        ]
        t.merge(rest) { $1 }
        return t
    }()
}

/// The modifier keys held on the host, as guest keys down: flags changes
/// become key downs and ups of the keys that changed
struct GuestModifiers: Equatable, Sendable {
    var shift = false
    var control = false
    var option = false
    var capsLock = false

    /// The (key, down) events that take the guest from `self` to `next`
    func transitions(to next: GuestModifiers) -> [(UInt16, Bool)] {
        var out: [(UInt16, Bool)] = []
        if shift != next.shift { out.append((GuestKeys.leftShift, next.shift)) }
        if control != next.control { out.append((GuestKeys.leftCtrl, next.control)) }
        if option != next.option { out.append((GuestKeys.leftAlt, next.option)) }
        if capsLock != next.capsLock {
            // a toggle: one press
            out.append((GuestKeys.capsLock, true))
            out.append((GuestKeys.capsLock, false))
        }
        return out
    }
}
