// SPDX-License-Identifier: GPL-2.0-or-later
//
// The renderer's Vulkan and the guest's Vulkan driver as the Android
// extension decides them (android_extension.cpp; pure, so runtime-android
// tests them alone): the guest's driver (androidboot.hardware.vulkan names
// its HAL) sends its first call to the renderer and waits for the answer,
// which a renderer without Vulkan never gives (WebView and every app that
// probes Vulkan hang).
#pragma once

#include <string_view>

namespace van::runtime::android {

// Whether the renderer has Vulkan: off in van_gfx's feature set
// (gfx/README.md) unless an override turns it on. The overrides apply in
// order (VanGfxConfig.feature_overrides, then env, the VAN_GFX_FEATURES
// environment variable or null), so the last "Vulkan:" item wins; an item
// counts only when it is exactly "Vulkan:enabled" or "Vulkan:disabled",
// as gfxstream reads them.
inline bool renderer_has_vulkan(std::string_view overrides, const char* env)
{
    bool on = false;
    for (std::string_view rest : {overrides, std::string_view(env ? env : "")}) {
        while (!rest.empty()) {
            const size_t comma = rest.find(',');
            const std::string_view item = rest.substr(0, comma);
            if (item == "Vulkan:enabled") on = true;
            else if (item == "Vulkan:disabled") on = false;
            rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        }
    }
    return on;
}

// Whether the guest's Vulkan driver would wait for good: the instance's
// bootconfig names one (androidboot.hardware.vulkan's value) and the
// renderer has no Vulkan
inline bool guest_vulkan_waits(std::string_view hardware_vulkan, bool renderer_vulkan)
{
    return !hardware_vulkan.empty() && !renderer_vulkan;
}

}  // namespace van::runtime::android
