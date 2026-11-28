// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Web views card: whether WebGPU is off in the device's
// guest's web views (DeviceSettings.webGPUOffInWebViews, GuestWebViews), a
// ToggleRow with its footnote; shown where the guest's WebView reads its
// command-line file (AppModel.offersWebViewsSwitch). It applies at the
// device's next start.
import SwiftUI

struct WebViewsCard: View {
    @EnvironmentObject private var model: AppModel
    let image: InstalledImage

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader(verbatim: GuestWebViews.section())
            Card {
                ToggleRow(systemImage: "globe", title: Text(GuestWebViews.title()), isOn: Binding(
                    get: { model.device(for: image).webGPUOffInWebViews },
                    set: { on in
                        var d = model.device(for: image)
                        d.webGPUOffInWebViews = on
                        model.setDevice(d, for: image)
                    }), footnoteText: Text(GuestWebViews.footnote(host: UIDevice.current.localizedModel)),
                    identifier: "device.webGPUOffInWebViews")
            }
        }
    }
}
