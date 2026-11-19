// SPDX-License-Identifier: GPL-2.0-or-later
//
// Boot inputs for one virtual device ("instance") from an installed image, its
// profile and the user's settings: kernel command line, bootconfig, the initrd
// (stock ramdisk + modules.load overlay + bootconfig), the five disks and
// boot.json, the contract read by the runtime (BootInputs; key names and
// types in images/README.md, "Boot inputs").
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

namespace van::images {

class ProfileSet;

inline constexpr int kBootJsonFormat = 1;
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
    std::map<std::string, std::string> props;   // androidboot.* overrides ("key" without prefix)
    bool reset_data = false;            // recreate userdata, cache and metadata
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
    std::uint64_t overlay_offset = 0, overlay_size = 0;         // size 0: no overlay
    std::uint64_t bootconfig_offset = 0, bootconfig_size = 0;   // size 0: no bootconfig
};

struct BootTransport {
    std::string pipe;          // "vsock" or "goldfish_pipe"
    std::string pipe_device;   // "goldfish_pipe", "goldfish_pipe_dprctd" or "none"
    std::string adb;           // "vsock" or "qemud"
    std::string binder;        // "binderfs" or "devices"
    std::uint32_t vsock_guest_cid = 0;
    std::uint32_t vsock_host_cid = 0;
    std::uint32_t vsock_pipe_port = 0;
    std::uint32_t vsock_refused_port = 0;
    std::uint32_t adb_port = 0;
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
