// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host input to the guest (Guest/): macOS and HID keys to the stock
// qwerty2.kl's keys, the display's aspect-fit geometry and view points to
// display pixels, host touches as fingers with ids of their own, a scroll
// as a drag, a pinch and a rotation as two fingers; an input method's
// composition and what it commits, the hardware keys that go to the guest;
// the log bundle's zip.
import CoreGraphics
import Foundation
import XCTest

final class GuestInputTests: XCTestCase {
    func testMacKeysMapToStockKeys() {
        // every mapped key is one qwerty2.kl has
        for (_, code) in GuestKeys.macTable { XCTAssertTrue(GuestKeys.stock.contains(code), "\(code)") }
        XCTAssertEqual(GuestKeys.fromMac(0x00), 30)   // kVK_ANSI_A -> KEY_A
        XCTAssertEqual(GuestKeys.fromMac(0x06), 44)   // kVK_ANSI_Z -> KEY_Z
        XCTAssertEqual(GuestKeys.fromMac(0x1D), 11)   // kVK_ANSI_0 -> KEY_0
        XCTAssertEqual(GuestKeys.fromMac(0x24), 28)   // kVK_Return -> KEY_ENTER
        XCTAssertEqual(GuestKeys.fromMac(0x33), 14)   // kVK_Delete -> KEY_BACKSPACE
        XCTAssertEqual(GuestKeys.fromMac(0x75), 111)  // kVK_ForwardDelete -> KEY_DELETE
        XCTAssertEqual(GuestKeys.fromMac(0x35), 1)    // kVK_Escape -> KEY_ESC
        XCTAssertEqual(GuestKeys.fromMac(0x7E), 103)  // kVK_UpArrow -> KEY_UP
        XCTAssertEqual(GuestKeys.fromMac(0x3B), 29)   // kVK_Control -> KEY_LEFTCTRL
        XCTAssertEqual(GuestKeys.fromMac(0x38), 42)   // kVK_Shift -> KEY_LEFTSHIFT
        XCTAssertEqual(GuestKeys.fromMac(0x2A), 43)   // kVK_ANSI_Backslash -> KEY_BACKSLASH
        // Home and End move the caret, never the Home button or End Call
        XCTAssertEqual(GuestKeys.fromMac(0x73), GuestKeys.moveHome)  // kVK_Home -> MOVE_HOME
        XCTAssertEqual(GuestKeys.fromMac(0x77), GuestKeys.moveEnd)   // kVK_End -> MOVE_END
        XCTAssertFalse(GuestKeys.macTable.values.contains(GuestKeys.home))
        XCTAssertFalse(GuestKeys.macTable.values.contains(GuestKeys.endCall))
        // keys qwerty2.kl does not have: none
        XCTAssertNil(GuestKeys.fromMac(0x32))  // kVK_ANSI_Grave (KEY_GRAVE)
        XCTAssertNil(GuestKeys.fromMac(0x37))  // kVK_Command
        XCTAssertNil(GuestKeys.fromMac(0x60))  // kVK_F5
        XCTAssertNil(GuestKeys.fromMac(0xFF))
        // the letters and digits are distinct keys
        let letters = (0..<26).compactMap { i -> UInt16? in
            GuestKeys.macTable.first { $0.value == [30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25,
                                                    16, 19, 31, 20, 22, 47, 17, 45, 21, 44][i] }?.value
        }
        XCTAssertEqual(Set(letters).count, 26)
    }

    func testHIDKeysMapToStockKeys() {
        for (_, code) in GuestKeys.hidTable { XCTAssertTrue(GuestKeys.stock.contains(code), "\(code)") }
        XCTAssertEqual(GuestKeys.fromHID(0x04), 30)  // a
        XCTAssertEqual(GuestKeys.fromHID(0x1D), 44)  // z
        XCTAssertEqual(GuestKeys.fromHID(0x1E), 2)   // 1
        XCTAssertEqual(GuestKeys.fromHID(0x27), 11)  // 0
        XCTAssertEqual(GuestKeys.fromHID(0x28), 28)  // Return
        XCTAssertEqual(GuestKeys.fromHID(0x2A), 14)  // Backspace
        XCTAssertEqual(GuestKeys.fromHID(0x7D), 135) // Paste
        XCTAssertEqual(GuestKeys.fromHID(0xE1), 42)  // Left Shift
        XCTAssertEqual(GuestKeys.fromHID(0x4A), GuestKeys.moveHome)  // Home
        XCTAssertEqual(GuestKeys.fromHID(0x4D), GuestKeys.moveEnd)   // End
        XCTAssertFalse(GuestKeys.hidTable.values.contains(GuestKeys.home))
        XCTAssertFalse(GuestKeys.hidTable.values.contains(GuestKeys.endCall))
        XCTAssertNil(GuestKeys.fromHID(0x35))        // Grave
        XCTAssertNil(GuestKeys.fromHID(0x3E))        // F5
        // the same keys from both hosts
        XCTAssertEqual(GuestKeys.fromHID(0x04), GuestKeys.fromMac(0x00))
        XCTAssertEqual(GuestKeys.fromHID(0x33), GuestKeys.fromMac(0x29))
    }

    func testModifierTransitions() {
        let none = GuestModifiers()
        var shift = none
        shift.shift = true
        XCTAssertEqual(none.transitions(to: shift).map { "\($0.0)\($0.1)" }, ["42true"])
        XCTAssertEqual(shift.transitions(to: none).map { "\($0.0)\($0.1)" }, ["42false"])
        var all = GuestModifiers(shift: true, control: true, option: true, capsLock: false)
        XCTAssertEqual(none.transitions(to: all).map(\.0), [42, 29, 56])
        all.capsLock = true
        XCTAssertEqual(GuestModifiers(shift: true, control: true, option: true).transitions(to: all).map { "\($0.0)\($0.1)" },
                       ["58true", "58false"])
        XCTAssertTrue(all.transitions(to: all).isEmpty)
    }

    func testCompositionCommitsText() {
        var c = GuestComposition()
        // plain typing: each insert is committed text, Return the Enter key,
        // Backspace the Backspace key
        XCTAssertEqual(c.insert("a"), [.text("a")])
        XCTAssertEqual(c.insert("\n"), [.key(GuestKeys.enter)])
        XCTAssertEqual(c.deleteBackward(), [.key(GuestKeys.backspace)])
        XCTAssertEqual(c.insert(""), [])
        XCTAssertFalse(c.isComposing)
        // a Pinyin composition: marked text, edited, then the candidate
        // replaces it and is committed once
        c.setMarked("n", selected: NSRange(location: 1, length: 0))
        c.setMarked("ni", selected: NSRange(location: 2, length: 0))
        c.setMarked("ni h", selected: NSRange(location: 4, length: 0))
        XCTAssertTrue(c.isComposing)
        XCTAssertEqual(c.marked, "ni h")
        XCTAssertEqual(c.selection, NSRange(location: 4, length: 0))
        XCTAssertEqual(c.deleteBackward(), [], "Backspace edits the composition")
        XCTAssertEqual(c.marked, "ni ")
        XCTAssertEqual(c.insert("你好"), [.text("你好")])
        XCTAssertFalse(c.isComposing)
        XCTAssertEqual(c.selection, NSRange(location: 0, length: 0))
        // Return while composing replaces the composition (it is not Enter)
        c.setMarked("abc", selected: NSRange(location: 3, length: 0))
        XCTAssertEqual(c.insert("\n"), [.text("\n")])
        // a kana composition committed as it stands (unmarkText)
        c.setMarked("にほん", selected: NSRange(location: 1, length: 2))
        XCTAssertEqual(c.selection, NSRange(location: 1, length: 2))
        XCTAssertEqual(c.text(0, 2), "にほ")
        XCTAssertEqual(c.unmark(), [.text("にほん")])
        XCTAssertEqual(c.unmark(), [], "nothing to commit")
        // replace edits the composition only; ranges and selections are clamped
        c.setMarked("ab", selected: NSRange(location: 9, length: 9))
        XCTAssertEqual(c.selection, NSRange(location: 2, length: 0))
        c.replace(1, 7, with: "日本")
        XCTAssertEqual(c.marked, "a日本")
        XCTAssertEqual(c.text(-3, 99), "a日本")
        c.select(3, 1)
        XCTAssertEqual(c.selection, NSRange(location: 1, length: 2))
        XCTAssertEqual(c.length, 3)
        // an emoji is one character to Backspace, two UTF-16 units
        c.setMarked("x😀", selected: NSRange(location: NSNotFound, length: 0))
        XCTAssertEqual(c.length, 3)
        XCTAssertEqual(c.selection, NSRange(location: 3, length: 0))
        XCTAssertEqual(c.deleteBackward(), [])
        XCTAssertEqual(c.marked, "x")
        // Backspace deletes the selection, else the character before the
        // caret, wherever it is in the composition, and leaves the caret there
        c.setMarked("にほん", selected: NSRange(location: 1, length: 2))
        XCTAssertEqual(c.deleteBackward(), [])
        XCTAssertEqual(c.marked, "に", "the selected ほん deleted")
        XCTAssertEqual(c.selection, NSRange(location: 1, length: 0))
        c.setMarked("にほん", selected: NSRange(location: 1, length: 0))
        XCTAssertEqual(c.deleteBackward(), [])
        XCTAssertEqual(c.marked, "ほん", "the に before the caret deleted")
        XCTAssertEqual(c.selection, NSRange(location: 0, length: 0))
        XCTAssertEqual(c.deleteBackward(), [], "nothing before the caret: nothing deleted, no key")
        XCTAssertEqual(c.marked, "ほん")
        c.setMarked("a😀b", selected: NSRange(location: 3, length: 0))
        XCTAssertEqual(c.deleteBackward(), [])
        XCTAssertEqual(c.marked, "ab", "the emoji before the caret, both its UTF-16 units")
        XCTAssertEqual(c.selection, NSRange(location: 1, length: 0))
        c.setMarked(nil, selected: NSRange(location: 0, length: 0))
        XCTAssertFalse(c.isComposing)
    }

    func testHardwareKeysToTheGuest() {
        // keys that are not text go to the guest; text, Return and
        // Backspace to the input method
        for usage in [0x29, 0x2B, 0x3A, 0x43, 0x4A, 0x4C, 0x4D, 0x4F, 0x50, 0x51, 0x52, 0x80, 0x81] {
            XCTAssertTrue(GuestKeys.hidGoesToGuest(usage, control: false, composing: false), "\(usage)")
        }
        for usage in [0x04, 0x1E, 0x2C, 0x28, 0x2A, 0x36] {
            XCTAssertFalse(GuestKeys.hidGoesToGuest(usage, control: false, composing: false), "\(usage)")
        }
        // with Control any key the layout has (the guest's shortcuts)
        XCTAssertTrue(GuestKeys.hidGoesToGuest(0x04, control: true, composing: false))
        XCTAssertTrue(GuestKeys.hidGoesToGuest(0x28, control: true, composing: false))
        // while composing every key is the input method's (arrows choose,
        // Escape cancels)
        for usage in [0x29, 0x4F, 0x52, 0x04] {
            XCTAssertFalse(GuestKeys.hidGoesToGuest(usage, control: true, composing: true), "\(usage)")
        }
        // a key the layout lacks never goes (F5, Grave)
        XCTAssertFalse(GuestKeys.hidGoesToGuest(0x3E, control: true, composing: false))
        XCTAssertFalse(GuestKeys.hidGoesToGuest(0x35, control: true, composing: false))
        // every non-text key is one qwerty2.kl has
        for usage in GuestKeys.hidNonText { XCTAssertNotNil(GuestKeys.fromHID(usage), "\(usage)") }
        XCTAssertEqual(GuestKeys.hidControl.compactMap { GuestKeys.fromHID($0) }.sorted(), [29, 97])
    }

    func testDisplayGeometryAspectFit() {
        // a tall guest in a wide view: pillarboxed
        let g = GuestDisplayGeometry(guest: CGSize(width: 720, height: 1280), view: CGSize(width: 1000, height: 640))
        let r = g.displayRect
        XCTAssertEqual(r.height, 640, accuracy: 1e-9)
        XCTAssertEqual(r.width, 360, accuracy: 1e-9)
        XCTAssertEqual(r.minX, 320, accuracy: 1e-9)
        XCTAssertEqual(r.minY, 0, accuracy: 1e-9)
        // the corners and the centre
        XCTAssertEqual(g.guestPoint(CGPoint(x: 320, y: 0)), CGPoint(x: 0, y: 0))
        XCTAssertEqual(g.guestPoint(CGPoint(x: 680, y: 640)), CGPoint(x: 720, y: 1280))
        XCTAssertEqual(g.guestPoint(CGPoint(x: 500, y: 320)), CGPoint(x: 360, y: 640))
        // a point of the launcher's Phone icon at (102, 1019)
        let p = g.guestPoint(CGPoint(x: 320 + 102.0 / 2, y: 1019.0 / 2))!
        XCTAssertEqual(p.x, 102, accuracy: 1e-9)
        XCTAssertEqual(p.y, 1019, accuracy: 1e-9)
        // outside the display: nothing, or the edge for a drag
        XCTAssertNil(g.guestPoint(CGPoint(x: 100, y: 100)))
        XCTAssertEqual(g.guestPoint(CGPoint(x: 100, y: 100), clamp: true), CGPoint(x: 0, y: 200))
        XCTAssertEqual(g.guestPoint(CGPoint(x: 999, y: 700), clamp: true), CGPoint(x: 720, y: 1280))
        // a wide guest in a tall view: letterboxed
        let w = GuestDisplayGeometry(guest: CGSize(width: 1280, height: 720), view: CGSize(width: 640, height: 1000))
        XCTAssertEqual(w.displayRect.minY, (1000 - 360) / 2, accuracy: 1e-9)
        XCTAssertEqual(w.guestPoint(CGPoint(x: 320, y: 500)), CGPoint(x: 640, y: 360))
        // no size: nothing
        XCTAssertNil(GuestDisplayGeometry(guest: .zero, view: CGSize(width: 10, height: 10)).guestPoint(.zero))
    }

    /// The guest screen's fill: Fit this screen's display (1072 x 2328 on
    /// an iPhone 17 Pro Max, 0.48 points short of its 440 x 956 window
    /// aspect-fit) fills the window, and the touches map to its pixels
    /// edge to edge; a display further from the window's aspect stays
    /// aspect-fit
    func testDisplayGeometryFill() {
        let window = CGSize(width: 440, height: 956)
        let fit = CGSize(width: 1072, height: 2328)
        XCTAssertLessThan(956 - GuestDisplayGeometry(guest: fit, view: window).displayRect.height, 1)
        let g = GuestDisplayGeometry(guest: fit, view: window, fill: GuestDisplayGeometry.screenFill)
        XCTAssertEqual(g.displayRect, CGRect(x: 0, y: 0, width: 440, height: 956))
        XCTAssertEqual(g.guestPoint(.zero), .zero)
        XCTAssertEqual(g.guestPoint(CGPoint(x: 440, y: 956)), CGPoint(x: 1072, y: 2328))
        let mid = g.guestPoint(CGPoint(x: 220, y: 478))!
        XCTAssertEqual(mid.x, 536, accuracy: 1e-9)
        XCTAssertEqual(mid.y, 1164, accuracy: 1e-9)
        // the status bar's clock, 30 points down: in the guest's rows of it
        XCTAssertEqual(g.guestPoint(CGPoint(x: 40, y: 30))!.y, 30 * 2328 / 956, accuracy: 1e-9)
        // 16:9 in the same window: letterboxed as before
        let low = GuestDisplayGeometry(guest: CGSize(width: 1080, height: 1920), view: window,
                                       fill: GuestDisplayGeometry.screenFill).displayRect
        XCTAssertEqual(low.width, 440, accuracy: 1e-9)
        XCTAssertEqual(low.height, 1920 * 440 / 1080, accuracy: 1e-9)
        XCTAssertEqual(low.minY, (956 - 1920 * 440 / 1080) / 2, accuracy: 1e-9)
        // 1080 x 2344, 1.04 points short: aspect-fit, not stretched
        let short = GuestDisplayGeometry(guest: CGSize(width: 1080, height: 2344), view: window,
                                         fill: GuestDisplayGeometry.screenFill).displayRect
        XCTAssertGreaterThan(956 - short.height, 1)
    }

    func testScrollIsADrag() {
        var s = ScrollDrag()
        XCTAssertNil(s.move(dx: 1, dy: 1, bounds: CGSize(width: 720, height: 1280)))
        XCTAssertEqual(s.begin(at: CGPoint(x: 360, y: 900)), GuestFinger(id: 0, down: true, x: 360, y: 900))
        XCTAssertEqual(s.move(dx: 0, dy: -300, bounds: CGSize(width: 720, height: 1280)),
                       GuestFinger(id: 0, down: true, x: 360, y: 600))
        // kept on the display
        XCTAssertEqual(s.move(dx: 1000, dy: -1000, bounds: CGSize(width: 720, height: 1280)),
                       GuestFinger(id: 0, down: true, x: 720, y: 0))
        XCTAssertEqual(s.end(), GuestFinger(id: 0, down: false, x: 720, y: 0))
        XCTAssertNil(s.end())
    }

    func testTouchesAreFingers() {
        var t = GuestTouchTracker<Int>()
        // outside the display: not tracked
        XCTAssertNil(t.began(1, at: nil))
        XCTAssertNil(t.moved(1, to: CGPoint(x: 5, y: 5)))
        XCTAssertNil(t.ended(1, at: nil))
        // the lowest free id, kept until the touch ends
        XCTAssertEqual(t.began(10, at: CGPoint(x: 100, y: 200)), GuestFinger(id: 0, down: true, x: 100, y: 200))
        XCTAssertEqual(t.began(11, at: CGPoint(x: 300, y: 400)), GuestFinger(id: 1, down: true, x: 300, y: 400))
        XCTAssertNil(t.began(10, at: CGPoint(x: 1, y: 1)))  // already down
        XCTAssertEqual(t.moved(11, to: CGPoint(x: 310, y: 420)), GuestFinger(id: 1, down: true, x: 310, y: 420))
        XCTAssertNil(t.moved(11, to: CGPoint(x: 310, y: 420)))  // no move: nothing
        XCTAssertEqual(t.ended(10, at: CGPoint(x: 120, y: 220)), GuestFinger(id: 0, down: false, x: 120, y: 220))
        // id 0 is free again
        XCTAssertEqual(t.began(12, at: CGPoint(x: 1, y: 2))?.id, 0)
        // an ended touch without a point lifts where it was
        XCTAssertEqual(t.ended(11, at: nil), GuestFinger(id: 1, down: false, x: 310, y: 420))
        // ten fingers at most
        var many = GuestTouchTracker<Int>()
        for k in 0..<10 { XCTAssertEqual(many.began(k, at: .zero)?.id, UInt32(k)) }
        XCTAssertNil(many.began(10, at: .zero))
        XCTAssertEqual(many.count, 10)
        let lifted = many.liftAll()
        XCTAssertEqual(lifted.map(\.id), Array(0..<10))
        XCTAssertTrue(lifted.allSatisfy { !$0.down })
        XCTAssertEqual(many.count, 0)
    }

    func testPinchAndRotateAreTwoFingers() {
        var g = TwoFingerGesture(center: CGPoint(x: 360, y: 640), span: 200, bounds: CGSize(width: 720, height: 1280))
        let start = g.begin()
        XCTAssertEqual(start, [GuestFinger(id: 0, down: true, x: 260, y: 640), GuestFinger(id: 1, down: true, x: 460, y: 640)])
        // a pinch out doubles the distance
        let out = g.magnify(by: 1.0)
        XCTAssertEqual(out[1].x - out[0].x, 400, accuracy: 1e-9)
        XCTAssertEqual(out[0].y, 640, accuracy: 1e-9)
        // a pinch in never crosses the fingers
        let pinched = g.magnify(by: -10)
        XCTAssertGreaterThan(pinched[1].x - pinched[0].x, 0)
        // a quarter turn counterclockwise: vertical, finger 1 above (y up on screen)
        var r = TwoFingerGesture(center: CGPoint(x: 360, y: 640), span: 200, bounds: CGSize(width: 720, height: 1280))
        _ = r.begin()
        let turned = r.rotate(by: 90)
        XCTAssertEqual(turned[0].x, 360, accuracy: 1e-6)
        XCTAssertEqual(turned[1].x, 360, accuracy: 1e-6)
        XCTAssertEqual(turned[1].y, 540, accuracy: 1e-6)
        XCTAssertEqual(turned[0].y, 740, accuracy: 1e-6)
        let end = r.end()
        XCTAssertTrue(end.allSatisfy { !$0.down })
        XCTAssertFalse(r.active)
        // fingers stay on the display near its edge
        var edge = TwoFingerGesture(center: CGPoint(x: 10, y: 10), span: 200, bounds: CGSize(width: 720, height: 1280))
        XCTAssertTrue(edge.begin().allSatisfy { $0.x >= 0 && $0.y >= 0 })
    }

    func testLogBundleZip() throws {
        let fm = FileManager.default
        let dir = fm.temporaryDirectory.appendingPathComponent("guest-input-\(UUID().uuidString)", isDirectory: true)
        let logs = dir.appendingPathComponent("logs", isDirectory: true)
        try fm.createDirectory(at: logs, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: dir) }
        try Data("kernel line\n".utf8).write(to: logs.appendingPathComponent("console.log"))
        try Data("logcat line\n".utf8).write(to: logs.appendingPathComponent("logcat.log"))
        try Data("not taken\n".utf8).write(to: logs.appendingPathComponent("other.txt"))
        let boot = dir.appendingPathComponent("boot.json")
        try Data("{\"format\": 2}".utf8).write(to: boot)
        let zip = dir.appendingPathComponent("bundle.zip")
        let versions = LogBundle.Versions(app: "test 1", system: "os", renderer: "ANGLE", image: "android-37.0")
        let taken = try LogBundle.write(logs: logs, bootJSON: boot, versions: versions, name: "van-logs", to: zip)
        XCTAssertEqual(taken, ["console.log", "logcat.log", "boot.json", "versions.txt"])
        let data = try Data(contentsOf: zip)
        XCTAssertEqual(Array(data.prefix(4)), [0x50, 0x4B, 0x03, 0x04], "a zip archive")
        // the entries' names are stored in the archive's headers
        let text = String(decoding: data, as: UTF8.self)
        for name in ["van-logs/console.log", "van-logs/logcat.log", "van-logs/boot.json", "van-logs/versions.txt"] {
            XCTAssertTrue(text.contains(name), name)
        }
        XCTAssertFalse(text.contains("other.txt"))
        XCTAssertTrue(versions.text.contains("renderer: ANGLE\n"))
        // replaced when it exists
        try LogBundle.write(logs: logs, bootJSON: nil, versions: versions, name: "van-logs", to: zip)
        XCTAssertFalse(String(decoding: try Data(contentsOf: zip), as: UTF8.self).contains("van-logs/boot.json"))
    }
}
