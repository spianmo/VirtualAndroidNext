// SPDX-License-Identifier: GPL-2.0-or-later
//
// Vulkan and OpenGL ES 3.1 for the guest (runtime/README.md, Vulkan): the
// renderer's Vulkan on MoltenVK, the image's Vulkan driver and its ANGLE as
// every app's OpenGL ES (3.1 on that Vulkan), for games that need more than
// OpenGL ES 3.0. A device's switch (DeviceSettings.vulkan, off by default)
// asks prepare for the profile's `vulkan` launch option (images/README.md,
// Launch options) where this build embeds MoltenVK beside its renderer and
// the image's profile has the option.
import Foundation

enum GuestVulkan {
    /// The launch option of the image profiles
    static let option = "vulkan"

    /// MoltenVK's library beside the renderer (the runtime's default
    /// ext.android.gfx_vulkan)
    static let library = "libMoltenVK.dylib"

    /// This build embeds MoltenVK beside its renderer (scripts/build-core.sh
    /// stages it where the gfxstream prefix has it)
    static var bundled: Bool {
        guard let dir = Bundle.main.privateFrameworksURL else { return false }
        return FileManager.default.fileExists(atPath: dir.appendingPathComponent(library).path)
    }
}
