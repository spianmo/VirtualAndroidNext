// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Graphics card: whether the device's guest gets Vulkan and
// OpenGL ES 3.1 (DeviceSettings.vulkan, GuestVulkan), a ToggleRow with its
// footnote; shown where this build embeds MoltenVK and the image's profile
// has the option (AppModel.offersVulkan). It applies at the device's next
// start.
import SwiftUI

struct GraphicsCard: View {
    @EnvironmentObject private var model: AppModel
    let image: InstalledImage

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader("Graphics")
            Card {
                ToggleRow(systemImage: "cube.transparent", title: "Vulkan and OpenGL ES 3.1", isOn: Binding(
                    get: { model.device(for: image).vulkan },
                    set: { on in
                        var d = model.device(for: image)
                        d.vulkan = on
                        model.setDevice(d, for: image)
                    }), footnoteText: footnote, identifier: "device.vulkan")
            }
        }
    }

    private var footnote: Text {
        Text("""
            For games that need Vulkan or OpenGL ES 3.1. Apps then draw through ANGLE on Vulkan, \
            which costs more of the processor. Takes effect at the next start.
            """, comment: "Graphics card")
    }
}
