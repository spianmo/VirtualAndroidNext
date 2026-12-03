// SPDX-License-Identifier: GPL-2.0-or-later
//
// The renderer's Vulkan and the guest's Vulkan driver as the Android
// extension decides them (android_extension.cpp; pure, so runtime-android
// tests them alone): the guest's driver (androidboot.hardware.vulkan names
// its HAL, vulkan.ranchu) sends its first call to the renderer and waits for
// the answer, which a renderer without Vulkan never gives (WebView and
// every app that probes Vulkan hang; with the guest's ANGLE as its GLES,
// every app). So the instance's bootconfig decides: a guest with a Vulkan
// driver gets a renderer with Vulkan, or the run does not start.
#pragma once

#include <string>
#include <string_view>

namespace van::runtime::android {

// The library the renderer's Vulkan runs on when ext.android.gfx_vulkan
// does not name one: MoltenVK beside the renderer (gfxstream's directory)
// on Apple hosts; none elsewhere
#ifdef __APPLE__
inline constexpr std::string_view kDefaultVulkanLibrary = "libMoltenVK.dylib";
#else
inline constexpr std::string_view kDefaultVulkanLibrary = "";
#endif

// VanGfxConfig.vulkan_library for a run ("" for none): only for a guest with
// a Vulkan driver (hardware_vulkan, androidboot.hardware.vulkan's value, not
// empty), the option's library (option: ext.android.gfx_vulkan, nullptr when
// absent: kDefaultVulkanLibrary; "none": none)
inline std::string renderer_vulkan_library(std::string_view hardware_vulkan, const std::string* option)
{
    if (hardware_vulkan.empty()) return {};
    if (!option) return std::string(kDefaultVulkanLibrary);
    if (*option == "none") return {};
    return *option;
}

// Whether the guest's Vulkan driver would wait for good: the instance's
// bootconfig names one (androidboot.hardware.vulkan's value) and the
// renderer has no Vulkan (VanGfxInfo.vulkan)
inline bool guest_vulkan_waits(std::string_view hardware_vulkan, bool renderer_vulkan)
{
    return !hardware_vulkan.empty() && !renderer_vulkan;
}

}  // namespace van::runtime::android
