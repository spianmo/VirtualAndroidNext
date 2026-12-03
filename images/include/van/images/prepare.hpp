// SPDX-License-Identifier: GPL-2.0-or-later
//
// Boot inputs for one virtual device ("instance") from an installed image, its
// profile and the user's launch settings: kernel command line, bootconfig, the
// initrd (stock ramdisk + overlay with modules.load and the debug ramdisk
// files + bootconfig), the five disks and boot.json, the contract read by the
// runtime (BootInputs: board devices, display, pipe transport per service
// class; key names and types in images/README.md, "Boot inputs").
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "van/images/common.hpp"
#include "van/images/profile.hpp"

namespace van::images {

inline constexpr int kBootJsonFormat = 2;
inline constexpr const char *kBootJsonName = "boot.json";
// The instance's persistent identity (its serial number).
inline constexpr const char *kInstanceJsonName = "instance.json";
// UML's COMMAND_LINE_SIZE.
inline constexpr std::size_t kMaxCmdline = 4096;

struct PrepareSettings {
    std::uint32_t ram_mib = 0;          // 0: profile default
    std::uint64_t userdata_mib = 0;     // 0: profile default
    std::string serial;                 // empty: the instance's own (instance.json)
    std::string skin;                   // "WxH"; empty: profile default
    std::uint32_t lcd_density = 0;      // 0: profile default
    std::string adb_pubkey;             // contents of adbkey.pub; optional
    std::string avd_name;               // empty: instance directory name
    std::string timezone;               // optional (qemud boot property)
    std::string selinux;                // "enforcing" or "permissive"; empty: profile default
    bool no_boot_animation = false;     // the profile's options.no_boot_animation
    // The host decodes video for the guest: the profile's options.host_codecs
    // (nothing for a profile without it). Only where the host serves it
    // (runtime/README.md, Host video decoding).
    bool host_codecs = false;
    // The guest's Vulkan driver and its ANGLE as the system's GLES: the
    // profile's options.vulkan (nothing for a profile without it). Only for
    // a renderer with Vulkan (runtime/README.md, Vulkan).
    bool vulkan = false;
    // Debug ramdisk fragment (boot.debug_ramdisk = force_debuggable):
    // /force_debuggable and /adb_debug.prop in the initrd overlay, and
    // androidboot.verifiedbootstate=orange. 0: no ro.hw_timeout_multiplier.
    std::uint32_t hw_timeout_multiplier = 0;
    std::map<std::string, std::string> debug_props;   // more adb_debug.prop lines
    std::map<std::string, std::string> props;   // androidboot.* overrides ("key" without prefix), applied last
    bool reset_data = false;            // recreate userdata, cache and metadata
    // Developers: an image of a level its profile marks unsupported (tier 0,
    // the profile's note) is prepared all the same, with that profile
    // (vanimg prepare --unsupported-level); never the app.
    bool unsupported_level = false;
};

using StringPairs = std::vector<std::pair<std::string, std::string>>;

struct BootDisk {
    std::string slot;              // vda..vde
    std::string role;              // system, cache, userdata, metadata, vendor
    std::filesystem::path path;    // absolute
    bool read_only = false;
    std::uint64_t mmio = 0;        // virtio-mmio base address of the slot
};

struct BootInitrd {
    std::filesystem::path path;    // absolute
    std::uint64_t size = 0;        // whole file
    std::uint64_t ramdisk_size = 0;
    // Uncompressed newc cpio after the ramdisk: modules.load and the debug
    // ramdisk files. Size 0: no overlay.
    std::uint64_t overlay_offset = 0, overlay_size = 0;
    std::uint64_t bootconfig_offset = 0, bootconfig_size = 0;   // size 0: no bootconfig
};

// Pipe services by class: the graphics services (graphics_services) reach the
// host only through the goldfish pipe device; every other service through
// `services`, and through `services_fallback` when that fails.
struct BootTransport {
    std::string pipe_device;                    // guest misc device: "goldfish_pipe" or "goldfish_pipe_dprctd"
    std::string graphics;                       // "goldfish_pipe"
    std::vector<std::string> graphics_services; // opengles GLProcessPipe refcount
    std::string services;                       // "vsock" or "goldfish_pipe"
    std::string services_fallback;              // "goldfish_pipe" or "none"
    std::string adb;                            // "vsock" (adb_port) or "qemud" (qemud:adb service)
    std::string binder;                         // "binderfs" or "devices"
    std::uint32_t vsock_guest_cid = 0;
    std::uint32_t vsock_host_cid = 0;
    std::uint32_t vsock_pipe_port = 0;
    std::uint32_t vsock_refused_port = 0;
    std::uint32_t adb_port = 0;
};

// The ranchu board's device switches (README, "boot.json"; the five disks
// are always present).
struct BootDevices {
    bool rng = false, net = false, battery = false, sync = false, rtc = false;
    bool pipe = false, address_space = false, vsock = false, console = false;
    bool keyboard = false, goldfish_events = false;
    std::uint32_t touchscreens = 0;
    std::vector<ConsolePortSpec> console_ports;   // empty without console
    // The second virtio-serial device, virtio-snd, the virtio
    // mac80211_hwsim radio (optional profile switches, absent: off)
    bool console2 = false, sound = false, wifi = false;
    std::vector<ConsolePortSpec> console2_ports;  // empty without console2
};

// What the host renderer reports as the display (HWC asks the host for the
// framebuffer size and density).
struct BootDisplay {
    std::uint32_t width = 0, height = 0;
    std::uint32_t density = 0;   // dpi (qemu.sf.lcd_density)
    std::uint32_t vsync = 0;     // Hz
};

// The contents of boot.json. Paths are absolute, so boot.json is written
// again by prepare() before every launch.
struct BootInputs {
    int format = kBootJsonFormat;
    std::string profile;               // profile id ("api37.0")
    int tier = 0;
    std::string api_level;             // as published ("37.0")
    std::string android;               // release name ("17")
    std::filesystem::path image_dir;   // the installed image
    std::string package;               // "system-images;android-37.0;default;arm64-v8a"
    int revision = 0;
    std::string store_id;
    std::string license;               // licence id
    std::string serial;                // androidboot.serialno
    std::uint32_t ram_mib = 0;
    BootDisplay display;
    BootDevices devices;
    std::string kernel_cmdline;        // without the runtime's console and memory words
    std::optional<BootInitrd> initrd;  // none: the kernel mounts root= itself
    std::string props_delivery;        // "bootconfig" or "cmdline"
    StringPairs androidboot;           // "androidboot.<key>", sorted by key
    StringPairs qemud_props;           // served on the qemud boot-properties service
    std::vector<BootDisk> disks;       // vda..vde in slot order
    std::string dt_hardware;           // /firmware/android/hardware
    StringPairs dt_fstab;              // "<partition>.<property>"; empty: no DT fstab
    BootTransport transport;
    std::vector<std::string> kernel_features;
    std::string selinux;               // "enforcing" or "permissive"
    bool boot_animation = true;
    std::uint32_t hw_timeout_multiplier = 0;   // 0: not set
    StringPairs debug_props;           // adb_debug.prop; empty: no debug ramdisk fragment

    std::string to_json() const;
    // Throws Error when the text is not boot.json of format kBootJsonFormat.
    static BootInputs from_json(std::string_view text);
    static BootInputs load(const std::filesystem::path &file);
};

struct PrepareResult {
    std::filesystem::path out_dir;
    std::filesystem::path boot_json;
    BootInputs boot;                   // what boot.json holds
    std::vector<std::string> created;  // disk roles made by this run

    bool was_created(std::string_view role) const;
};

PrepareResult prepare(const std::filesystem::path &installed_dir,
                      const std::filesystem::path &out_dir, const ProfileSet &profiles,
                      const PrepareSettings &settings, const Progress &progress = {});

} // namespace van::images
