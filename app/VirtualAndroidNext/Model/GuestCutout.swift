// SPDX-License-Identifier: GPL-2.0-or-later
//
// The display cutout the guest is told about (README.md, Guest screen;
// Launch options). The guest screen draws the display edge to edge, so on
// a screen with a sensor housing (a Dynamic Island, a notch) the display's
// top runs under it, and its top corners under the screen's rounded ones;
// Android is told of a cutout there, as on a phone with one, so its status
// bar is as high as the cutout and keeps its clock and icons beside it and
// clear of the corners: two of the image's emulation overlays named in the
// boot's default overlays, the boot property ro.boot.vendor.overlay.theme
// (prepare's `props`: androidboot.*), the framework's emulator cutout
// overlay (category com.android.internal.emulator_display_cutout_emulation,
// not one of Developer options' Display cutout choices), which
// OverlayManagerService enables at the boot, and SystemUI's for a Pixel 8
// Pro (the status bar's content 16 dp from the screen's edge), which the
// runtime enables. The guest keeps them enabled in its data; the runtime
// makes the boot lay out with them and turns them off in a later boot that
// no longer names them (runtime/README.md, Host bridges). An image without
// one boots without it.
import Foundation

enum GuestCutout {
    /// The cutout: a notch 556 pixels wide at the top, 171 deep, narrowing
    /// to 214 (the emulator's emu01), which covers an iPhone's Dynamic
    /// Island on a fitted display; its status bar is 171 pixels high
    static let overlay = "com.android.internal.display.cutout.emulation.emu01"
    /// The status bar's content 16 dp from the screen's edge (4 dp without
    /// it), clear of the screen's rounded corner
    static let padding = "com.android.systemui.emulation.pixel_8_pro"
    /// The boot property (androidboot.vendor.overlay.theme ->
    /// ro.boot.vendor.overlay.theme): OverlayManagerService's default
    /// overlays, separated by ";"
    static let property = "vendor.overlay.theme"
    /// The property's value
    static let overlays = [overlay, padding].joined(separator: ";")

    /// Whether `display`, drawn aspect-fit and centred in the window of
    /// `screen`, reaches into the window's top inset (by more than half a
    /// point) where that is a sensor housing's (deeper than the status
    /// bar's, ScreenMetrics.statusBarInset): the guest needs to know of the
    /// cutout. False without a measured screen or a sensor housing (an
    /// iPad, an iPhone with a home button), and for an unusable size.
    static func needed(_ display: DisplayChoice, screen: ScreenMetrics?) -> Bool {
        guard let screen, screen.top > ScreenMetrics.statusBarInset + 0.5, screen.width > 0, screen.height > 0
        else { return false }
        let wh = display.skin.split(separator: "x").compactMap { Double($0) }
        guard wh.count == 2, wh[0] > 0, wh[1] > 0 else { return false }
        let scale = min(screen.width / wh[0], screen.height / wh[1])
        let top = (screen.height - wh[1] * scale) / 2
        return top < screen.top - 0.5
    }

    /// The prepare's boot properties for `display` on `screen`: the cutout
    /// when it is needed, else none
    static func props(_ display: DisplayChoice, screen: ScreenMetrics?) -> [String: String] {
        needed(display, screen: screen) ? [property: overlays] : [:]
    }
}
