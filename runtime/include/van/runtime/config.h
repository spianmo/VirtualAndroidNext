// SPDX-License-Identifier: GPL-2.0-or-later
//
// The runtime's configuration: the option file the kernel command line names
// (vanrt=<path>, format below and in runtime/README.md) and the boot.json
// that `vanimg prepare` wrote for an instance (images/README.md), which the
// option file may name. boot.json gives the board (devices, disks, DT fstab,
// transport); the option file gives the host side (where the consoles go,
// forwards, logging, extensions) and may override any board setting.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace van::runtime {

inline constexpr int kOptionFormat = 1;
inline constexpr unsigned kDiskSlots = 5;  // vda..vde

// Where a console port's output goes. A file sink truncates the file when
// the runtime opens it; an append sink keeps what is there (a guest reboot
// re-executes the kernel, which opens its sinks again).
struct Sink {
    enum class Kind { Null, Stdout, Stderr, File, Append };
    Kind kind = Kind::Null;
    std::string path;  // Kind::File, Kind::Append

    // null|stdout|stderr|file:<path>|append:<path>
    static bool parse(std::string_view text, Sink& out);
};

struct DiskConfig {
    std::string path;  // empty: a placeholder keeps the slot
    bool read_only = false;
};

struct ConsolePortSpec {
    uint32_t id = 0;
    std::string name;
    bool console = false;
};

struct Config {
    std::string options_path;  // the vanrt= file
    std::string boot_json;     // empty: no image (a test board)
    int boot_json_format = 0;  // 0 without boot.json

    // ---- board ----
    int api_level = 37;  // major level; stock device set and console ports
    std::string profile;  // boot.json profile id, informational
    bool rng = true;
    bool net = true;
    bool battery = true;
    bool sync = true;
    bool pipe = true;  // goldfish_pipe at a060000
    bool address_space = true;
    bool rtc = true;
    bool vsock = true;
    bool console = true;
    unsigned touchscreens = 1;
    bool keyboard = true;
    std::vector<ConsolePortSpec> console_ports;  // empty: the stock ports of api_level
    // A second virtio-serial device after the first (devices/README.md):
    // the stock board's "modem" port. A port name is on one device only.
    bool console2 = false;
    std::vector<ConsolePortSpec> console2_ports;
    // virtio-snd (the runtime's, on the process's audio rings) and the
    // virtio mac80211_hwsim radio with its access point (wifi_backend).
    bool sound = false;
    bool wifi = false;
    std::array<DiskConfig, kDiskSlots> disks{};
    // /firmware/android/fstab properties "<partition>.<property>" in order.
    std::vector<std::pair<std::string, std::string>> dt_fstab;
    uint64_t vsock_guest_cid = 77;
    uint32_t vsock_pipe_port = 5000;
    uint32_t adb_port = 5555;  // guest vsock port of adbd

    // ---- the guest, from boot.json (for extensions) ----
    struct Display {
        uint32_t width = 0;  // 0: unknown (format 1)
        uint32_t height = 0;
        uint32_t density = 0;
        uint32_t vsync = 60;
    };
    Display display;
    std::map<std::string, std::string> androidboot;  // "androidboot.<key>" -> value
    std::map<std::string, std::string> qemud_props;

    // ---- host side ----
    // Console port name ("hvc0", "hvc1", "uwb", ...) -> sink. A port
    // without an entry: hvc0 to stdout, a named port to the runtime's
    // endpoint for its name if it has one (runtime/README.md, Console
    // ports), every other port read and discarded.
    std::map<std::string, Sink> console_sinks;
    bool console_input = false;  // stdin -> hvc0
    // adb: host TCP address "host:port" forwarded to guest vsock adb_port
    // (port 0: a free port, which the log names); empty: none.
    std::string adb_forward;
    // virtio-net's network: a backend the build links (van_runtime_net_backends(),
    // runtime.h) by name ("slirp"); empty: none (the link is down).
    std::string net_backend;
    // The Wi-Fi's network, the same way: its access point's uplink; empty:
    // the access point is off (the radio finds no network). Unused on a
    // board without the wifi device.
    std::string wifi_backend;
    Sink log{Sink::Kind::Stderr, {}};
    bool log_debug = false;
    int battery_capacity = 100;
    bool battery_ac = true;
    // Extensions to enable, by name, and their options ("ext.<name>.<key>").
    std::vector<std::string> extensions;
    std::map<std::string, std::string> extension_options;
    // Read-only disks in a host window (the host maps their files where the
    // kernel maps file data from), when the kernel's host offers one.
    bool host_windows = true;
    // The freestanding kernel's host sets the vCPU thread's scheduling
    // class from the kernel's hints (on: Darwin QoS classes); off keeps
    // the default class.
    bool vcpu_qos = true;
    // The boot's working set: read ahead at start when the file is there,
    // recorded when the guest reports its boot completed; empty: none.
    std::string working_set;
    // The freestanding kernel's host profiles the engine (block entry
    // counts, exits, time) and writes hot-set files into this directory at
    // boot completion and when the kernel returns; empty: no profile.
    std::string engine_profile;
    // The freestanding kernel's host logs the engine's exits, times and
    // counters at boot completion and when the kernel returns, without the
    // block profile (engine_profile implies it).
    bool engine_stats = false;
    // The freestanding kernel's host on the Mac and Linux generates native
    // units for the pages of this page set when it creates the engine
    // (engine/codegen/README.md); empty: none. engine_units_map: "pinned"
    // (default) or "state".
    std::string engine_units;
    std::string engine_units_map = "pinned";
};

// Disk slot index of "vda".."vde", or -1.
int disk_slot(std::string_view name);

// The option file: "key = value" lines, '#' starts a comment line.
// Applies defaults, then boot.json (when the file names one), then the
// file's own keys. Returns false with a reason.
bool load_config(const std::string& options_path, Config& out, std::string* error);

// The same from text; boot_json_text replaces reading the boot_json file
// when not null (tests).
bool parse_config(std::string_view options_text, const std::string* boot_json_text, Config& out,
                  std::string* error);

// Applies a boot.json document (format 1 or 2) to the board settings.
bool apply_boot_json(std::string_view text, Config& cfg, std::string* error);

// The stock emulator's virtio-console ports of an API level (the devices'
// VirtioConsole::stock_ports()).
std::vector<ConsolePortSpec> stock_console_ports(int api_level);

// Console port tokens, as the image profiles write them: "hvc" (an unnamed
// console port), "hvc:<name>", "port:<name>" (a generic port) or "-" (no
// port with this id); the id is the token's position. False with a reason
// on a bad token or a name given twice.
bool parse_console_ports(std::string_view tokens, std::vector<ConsolePortSpec>& out, std::string* error);

}  // namespace van::runtime
