// SPDX-License-Identifier: GPL-2.0-or-later
//
// -VANCheckEmbeddedRuntime YES (Debug builds, iPhone): loads the guest's
// frameworks and libraries the device build embeds (scripts/build-core.sh
// --runtime; README.md, The guest's frameworks; MoltenVK where it embeds
// it), reports each to standard error and exits: 0 when every one loaded
// and has its entry point.
#if os(iOS) && DEBUG
import Darwin
import Foundation

enum EmbeddedRuntimeCheck {
    /// Runs the check when the launch argument asks for it (it then never returns)
    static func runIfAsked() {
        guard UserDefaults.standard.bool(forKey: "VANCheckEmbeddedRuntime") else { return }
        let frameworks = Bundle.main.privateFrameworksPath ?? ""
        // (path in Frameworks, a symbol it exports)
        let items: [(String, String)] = [
            ("VanVM.framework/VanVM", "van_vm_create"),
            ("VanVM.framework/VanVM", "van_pack_sign"),
            ("VanKernel.framework/VanKernel", "van_kernel_package_anchor"),
            ("libGLESv2.dylib", "EGL_GetDisplay"),
            ("libgfxstream_backend.dylib", "gfxstream_set_post_texture_hook"),
            ("libvan_gfx.dylib", "van_gfx_init"),
        ] + (FileManager.default.fileExists(atPath: frameworks + "/" + GuestVulkan.library)
            // the renderer's Vulkan, where the build embeds MoltenVK
            ? [(GuestVulkan.library, "vkGetInstanceProcAddr")] : [])
        var failed = 0
        for (path, symbol) in items {
            let full = frameworks + "/" + path
            guard let handle = dlopen(full, RTLD_NOW | RTLD_LOCAL) else {
                let why = dlerror().map { String(cString: $0) } ?? "unknown"
                FileHandle.standardError.write(Data("embedded-runtime: FAIL \(path): \(why)\n".utf8))
                failed += 1
                continue
            }
            let found = dlsym(handle, symbol) != nil
            if !found { failed += 1 }
            FileHandle.standardError.write(Data(
                "embedded-runtime: \(found ? "ok" : "FAIL") \(path) loaded, \(symbol) \(found ? "found" : "missing")\n".utf8))
        }
        FileHandle.standardError.write(Data("embedded-runtime: exit \(failed == 0 ? 0 : 1)\n".utf8))
        exit(failed == 0 ? 0 : 1)
    }
}
#endif
