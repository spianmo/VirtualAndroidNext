// SPDX-License-Identifier: GPL-2.0-or-later
//
// Per-API profiles (images/profiles/*.profile): everything about how a stock
// image boots that varies by API level. The format is described in
// images/README.md.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "van/images/common.hpp"

namespace van::images {

struct ApiLevel;

class Profile {
public:
    // Parses `file` and its includes. Keys are "section.key".
    static Profile load(const std::filesystem::path &file);
    static Profile parse(std::string_view text, const std::filesystem::path &origin,
                         int depth = 0);

    const std::string &id() const { return id_; }
    const std::filesystem::path &file() const { return file_; }
    const std::map<std::string, std::string> &values() const { return values_; }

    bool has(std::string_view key) const;
    std::string get(std::string_view key, std::string_view fallback = {}) const;
    std::string require(std::string_view key) const;   // throws Error when absent
    long get_int(std::string_view key, long fallback) const;
    std::vector<std::string> get_list(std::string_view key) const;   // space separated
    // Entries of one section in key order, without the "section." prefix.
    std::vector<std::pair<std::string, std::string>> section(std::string_view name) const;

    int tier() const { return static_cast<int>(get_int("profile.tier", 0)); }
    std::string api() const { return get("profile.api"); }
    // virtio-mmio base address of disk slot 0..4 (vda..vde):
    // board.disk_mmio_base + slot * board.disk_mmio_stride. Throws Error when
    // the keys are missing or malformed.
    std::uint64_t disk_mmio(std::size_t slot) const;

    // Schema problems (empty when valid): required keys, enumerations,
    // known kernel features and placeholders, disk order.
    std::vector<std::string> validate() const;

private:
    std::string id_;
    std::filesystem::path file_;
    std::map<std::string, std::string> values_;
};

class ProfileSet {
public:
    // Loads every *.profile file of a directory (*.inc files are only
    // included).
    static ProfileSet load_dir(const std::filesystem::path &dir);

    const std::vector<Profile> &profiles() const { return profiles_; }
    const Profile *by_id(std::string_view id) const;
    // Exact (major, minor) match, else the same major with the highest minor
    // not above the requested one, else the same major's lowest minor.
    const Profile *for_api(int major, int minor) const;
    const Profile *for_api(const ApiLevel &api) const;
    const std::filesystem::path &dir() const { return dir_; }

private:
    std::filesystem::path dir_;
    std::vector<Profile> profiles_;
};

// Known tokens of profile.kernel.features (README lists their meaning).
const std::vector<std::string_view> &known_kernel_features();
// Known ${placeholders} in profile values.
const std::vector<std::string_view> &known_placeholders();
// The 0/1 switches of the [devices] section (besides touchscreens and
// console_ports).
const std::vector<std::string_view> &known_device_switches();
// The optional 0/1 switches of the [devices] section (absent: 0), for the
// devices the board has a slot for but no profile turns on yet.
const std::vector<std::string_view> &optional_device_switches();

// One virtio-serial port of devices.console_ports or console2_ports.
// Tokens: "hvc" (an unnamed console port), "hvc:<name>" (a named console
// port), "port:<name>" (a generic port), "-" (no port with this id); the
// port id is the token's position.
struct ConsolePortSpec {
    std::uint32_t id = 0;
    std::string name;     // empty: no PORT_NAME
    bool console = false; // an hvc console
    bool operator==(const ConsolePortSpec &) const = default;
};
// Throws Error on a malformed token.
std::vector<ConsolePortSpec> parse_console_ports(std::string_view tokens);

// A launch option's effect ([options] in a profile): "props:<key>=<value>",
// "qemud_props:<key>=<value>" or "cmdline_props:<key>=<value>" tokens, or
// "none" alone (the option has no effect on the level: no effects).
struct OptionEffect {
    std::string target;   // props, qemud_props, cmdline_props
    std::string key;
    std::string value;
};
// Throws Error on a malformed token.
std::vector<OptionEffect> parse_option_effects(std::string_view tokens);
// Known keys of the [options] section, which every profile has.
const std::vector<std::string_view> &known_options();
// Keys of the [options] section a profile may leave out (then the option
// changes nothing for its images).
const std::vector<std::string_view> &optional_options();

} // namespace van::images
