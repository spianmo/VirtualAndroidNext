// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Video card: whether the device's guest decodes H.264
// and HEVC video with this device's media engine (DeviceSettings.
// hostVideoDecoding, HostVideoDecoding), a ToggleRow with its footnote;
// shown where this device decodes both in hardware and the image's profile
// has the option. It applies at the device's next start.
import SwiftUI

struct VideoCard: View {
    @EnvironmentObject private var model: AppModel
    let image: InstalledImage

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader("Video")
            Card {
                ToggleRow(systemImage: "film", title: "Hardware video decoding", isOn: Binding(
                    get: { model.device(for: image).hostVideoDecoding },
                    set: { on in
                        var d = model.device(for: image)
                        d.hostVideoDecoding = on
                        model.setDevice(d, for: image)
                    }), footnoteText: footnote, identifier: "device.hostVideoDecoding")
            }
        }
    }

    private var footnote: Text {
        let host = UIDevice.current.localizedModel
        return Text("""
            Decodes H.264 and HEVC video with the \(host)'s media engine. Takes effect at the next start.
            """, comment: "Video card; the host device's model")
    }
}
