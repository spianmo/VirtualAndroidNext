// SPDX-License-Identifier: GPL-2.0-or-later
//
// WebGPU in the guest's web views (runtime/README.md, Guest settings:
// WebView's command-line file). Android's WebView 143 to 145 ends an
// app's process when one of its pages asks for a WebGPU adapter on a guest
// whose GLES is 3.0 (ANGLE on Metal, gfx/README.md); the runtime's Android
// extension writes WebView's command-line file with WebGPU off where the
// guest's WebView reads it and is one of them (at each start where the
// file is missing), and removes its own file when the device's switch
// (DeviceSettings.webGPUOffInWebViews) is off.
// The switch reaches the runtime as the option line
// ext.android.webview_webgpu (van_vm_options.options) of the guest made
// for a start; it applies at the next start.
import Foundation

enum GuestWebViews {
    /// The runtime's option (runtime/README.md, Android extension)
    static let option = "ext.android.webview_webgpu"

    /// The option line for the device's switch: on (WebGPU off) "off", off
    /// "on"; none without a choice (the runtime leaves the file as it is)
    static func optionLines(webGPUOff: Bool?) -> [String] {
        guard let off = webGPUOff else { return [] }
        return [option + "=" + (off ? "off" : "on")]
    }

    /// The session log's line of a start
    static func logLine(webGPUOff: Bool?) -> String {
        switch webGPUOff {
        case true?: return "web views: WebGPU off (\(option)=off: WebView's command-line file where WebView 143 to 145 reads it)"  // i18n-verbatim: the session log
        case false?: return "web views: WebGPU as WebView has it (\(option)=on: the runtime's command-line file removed)"  // i18n-verbatim: the session log
        case nil: return "web views: not chosen (WebView's command-line file left as it is)"  // i18n-verbatim: the session log
        }
    }

    /// The Device tab's card: its section, the switch's title and footnote
    /// (`host`: this device's model, UIDevice.localizedModel)
    static func section(bundle: Bundle = .main, locale: Locale = .current) -> String {
        String(localized: "Web views", bundle: bundle, locale: locale, comment: "Device tab: the Web views card's header")
    }

    static func title(bundle: Bundle = .main, locale: Locale = .current) -> String {
        String(localized: "Turn off WebGPU in web views", bundle: bundle, locale: locale,
               comment: "Device tab: the Web views card's switch")
    }

    static func footnote(host: String, bundle: Bundle = .main, locale: Locale = .current) -> String {
        String(localized: """
            Android's WebView 143 to 145 closes apps that open a web page with WebGPU on this \(host)'s \
            graphics (OpenGL ES 3.0). On: where Android's WebView is one of them, its command-line file turns \
            WebGPU off. Off: the file is removed at the next start.
            """, bundle: bundle, locale: locale, comment: "Device tab: the Web views switch's footnote; the host device's model")
    }
}
