// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/runtime/config.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

#include "json.h"

namespace van::runtime {
namespace {

bool fail(std::string* error, std::string what)
{
    if (error) *error = std::move(what);
    return false;
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

std::vector<std::string> words(std::string_view s)
{
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
        size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '\t') j++;
        if (j > i) out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

bool parse_u64(std::string_view s, uint64_t& out)
{
    if (s.empty() || s.size() > 20) return false;
    std::string tmp(s);
    char* end = nullptr;
    errno = 0;
    const int base = (tmp.size() > 2 && tmp[0] == '0' && (tmp[1] == 'x' || tmp[1] == 'X')) ? 16 : 10;
    const unsigned long long v = std::strtoull(tmp.c_str(), &end, base);
    if (errno || !end || *end || tmp[0] == '-') return false;
    out = v;
    return true;
}

bool parse_bool(std::string_view s, bool& out)
{
    if (s == "true" || s == "1" || s == "yes" || s == "on") {
        out = true;
        return true;
    }
    if (s == "false" || s == "0" || s == "no" || s == "off") {
        out = false;
        return true;
    }
    return false;
}

bool read_file(const std::string& path, std::string& out, std::string* error)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(error, "cannot open " + path);
    out.clear();
    char buf[16384];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return fail(error, "cannot read " + path);
        }
        if (n == 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() > (16u << 20)) {
            ::close(fd);
            return fail(error, path + " is larger than 16 MiB");
        }
    }
    ::close(fd);
    return true;
}

// ---- boot.json ----

const json::Value* member(const json::Value& o, std::string_view key, json::Value::Kind kind,
                          std::string* error, const char* where)
{
    const json::Value* v = o.find(key);
    if (!v || v->kind() != kind) {
        fail(error, std::string("boot.json: ") + where + std::string(key) + " is missing or has the wrong type");
        return nullptr;
    }
    return v;
}

bool get_string(const json::Value& o, std::string_view key, std::string& out, std::string* error,
                const char* where = "")
{
    const json::Value* v = member(o, key, json::Value::Kind::String, error, where);
    if (!v) return false;
    out = v->as_string();
    return true;
}

bool get_int(const json::Value& o, std::string_view key, int64_t lo, int64_t hi, int64_t& out,
             std::string* error, const char* where = "")
{
    const json::Value* v = member(o, key, json::Value::Kind::Int, error, where);
    if (!v) return false;
    if (v->as_int() < lo || v->as_int() > hi) {
        return fail(error, std::string("boot.json: ") + where + std::string(key) + " is out of range");
    }
    out = v->as_int();
    return true;
}

bool get_bool(const json::Value& o, std::string_view key, bool& out, std::string* error,
              const char* where = "")
{
    const json::Value* v = member(o, key, json::Value::Kind::Bool, error, where);
    if (!v) return false;
    out = v->as_bool();
    return true;
}

bool has_feature(const std::vector<std::string>& features, std::string_view token)
{
    for (const auto& f : features) {
        if (f == token) return true;
    }
    return false;
}

// "37.0" -> 37
bool api_major(std::string_view text, int& out)
{
    size_t i = 0;
    int v = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9' && v < 1000) {
        v = v * 10 + (text[i] - '0');
        i++;
    }
    if (i == 0) return false;
    out = v;
    return true;
}

bool read_ports(const json::Value& ports, const std::string& key, std::vector<ConsolePortSpec>& out,
                std::string* error)
{
    const std::string where = "devices." + key + ".";
    out.clear();
    for (const auto& p : ports.items()) {
        if (!p.is_object()) return fail(error, "boot.json: devices." + key + " holds a non-object");
        ConsolePortSpec spec;
        int64_t id = 0;
        if (!get_int(p, "id", 0, 30, id, error, where.c_str()) ||
            !get_string(p, "name", spec.name, error, where.c_str()) ||
            !get_bool(p, "console", spec.console, error, where.c_str())) {
            return false;
        }
        spec.id = static_cast<uint32_t>(id);
        out.push_back(std::move(spec));
    }
    return true;
}

bool apply_devices_v2(const json::Value& dev, Config& cfg, std::string* error)
{
    const char* w = "devices.";
    if (!get_bool(dev, "rng", cfg.rng, error, w) || !get_bool(dev, "net", cfg.net, error, w) ||
        !get_bool(dev, "battery", cfg.battery, error, w) || !get_bool(dev, "sync", cfg.sync, error, w) ||
        !get_bool(dev, "rtc", cfg.rtc, error, w) || !get_bool(dev, "pipe", cfg.pipe, error, w) ||
        !get_bool(dev, "address_space", cfg.address_space, error, w) ||
        !get_bool(dev, "vsock", cfg.vsock, error, w) || !get_bool(dev, "console", cfg.console, error, w) ||
        !get_bool(dev, "keyboard", cfg.keyboard, error, w)) {
        return false;
    }
    int64_t touch = 0;
    if (!get_int(dev, "touchscreens", 0, 11, touch, error, w)) return false;
    cfg.touchscreens = static_cast<unsigned>(touch);
    const json::Value* ports = member(dev, "console_ports", json::Value::Kind::Array, error, w);
    if (!ports || !read_ports(*ports, "console_ports", cfg.console_ports, error)) return false;
    // Optional (absent from older boot.json files: off)
    cfg.console2 = cfg.sound = cfg.wifi = false;
    cfg.console2_ports.clear();
    for (auto [key, flag] : {std::pair{"console2", &cfg.console2}, std::pair{"sound", &cfg.sound},
                             std::pair{"wifi", &cfg.wifi}}) {
        if (dev.find(key) && !get_bool(dev, key, *flag, error, w)) return false;
    }
    if (dev.find("console2_ports")) {
        ports = member(dev, "console2_ports", json::Value::Kind::Array, error, w);
        if (!ports || !read_ports(*ports, "console2_ports", cfg.console2_ports, error)) return false;
    }
    return true;
}

// The board's port rules, once every source applied: ports only on a
// device that is present, a second console of generic ports (hvc numbers
// stay those of the first device), a port name on one device only.
bool check_ports(Config& cfg, std::string* error)
{
    if (!cfg.console) cfg.console_ports.clear();
    if (!cfg.console2) cfg.console2_ports.clear();
    if (cfg.console2 && cfg.console2_ports.empty()) return fail(error, "console2 has no console2_ports");
    std::vector<std::string> names;
    for (const auto* list : {&cfg.console_ports, &cfg.console2_ports}) {
        std::vector<uint32_t> ids;
        for (const auto& p : *list) {
            for (uint32_t id : ids) {
                if (id == p.id) return fail(error, "console port id " + std::to_string(p.id) + " appears twice");
            }
            ids.push_back(p.id);
            if (list == &cfg.console2_ports && (p.console || p.name.empty())) {
                return fail(error, "console2_ports holds named generic ports only");
            }
            if (p.name.empty()) continue;
            for (const auto& n : names) {
                if (n == p.name) return fail(error, "console port name '" + p.name + "' appears twice");
            }
            names.push_back(p.name);
        }
    }
    return true;
}

}  // namespace

bool Sink::parse(std::string_view text, Sink& out)
{
    if (text == "null" || text == "none") {
        out = Sink{Kind::Null, {}};
    } else if (text == "stdout") {
        out = Sink{Kind::Stdout, {}};
    } else if (text == "stderr") {
        out = Sink{Kind::Stderr, {}};
    } else if (text.substr(0, 5) == "file:" && text.size() > 5) {
        out = Sink{Kind::File, std::string(text.substr(5))};
    } else if (text.substr(0, 7) == "append:" && text.size() > 7) {
        out = Sink{Kind::Append, std::string(text.substr(7))};
    } else {
        return false;
    }
    return true;
}

int disk_slot(std::string_view name)
{
    if (name.size() == 3 && name[0] == 'v' && name[1] == 'd' && name[2] >= 'a' &&
        name[2] < static_cast<char>('a' + kDiskSlots)) {
        return name[2] - 'a';
    }
    return -1;
}

std::vector<ConsolePortSpec> stock_console_ports(int api_level)
{
    std::vector<ConsolePortSpec> ports;
    if (api_level < 31) return ports;
    ports.push_back({0, "", true});
    ports.push_back({1, "", true});
    uint32_t next = 2;
    if (api_level >= 36) ports.push_back({next++, "uwb", true});
    ports.push_back({next, "bluetooth", false});
    return ports;
}

bool parse_console_ports(std::string_view tokens, std::vector<ConsolePortSpec>& out, std::string* error)
{
    std::vector<ConsolePortSpec> ports;
    const auto valid = [](std::string_view name) {
        if (name.empty() || name.size() > 64) return false;
        for (char c : name) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                  c == '-' || c == '.')) {
                return false;
            }
        }
        return true;
    };
    const std::vector<std::string> list = words(tokens);
    if (list.size() > 31) return fail(error, "more than 31 console ports");
    for (size_t i = 0; i < list.size(); i++) {
        const std::string& t = list[i];
        ConsolePortSpec p;
        p.id = static_cast<uint32_t>(i);
        if (t == "-") continue;
        if (t == "hvc") {
            p.console = true;
        } else if (t.rfind("hvc:", 0) == 0 && valid(std::string_view(t).substr(4))) {
            p.console = true;
            p.name = t.substr(4);
        } else if (t.rfind("port:", 0) == 0 && valid(std::string_view(t).substr(5))) {
            p.name = t.substr(5);
        } else {
            return fail(error, "console port '" + t + "' is not hvc, hvc:<name>, port:<name> or -");
        }
        for (const auto& q : ports) {
            if (!p.name.empty() && q.name == p.name) {
                return fail(error, "console port name '" + p.name + "' appears twice");
            }
        }
        ports.push_back(std::move(p));
    }
    out = std::move(ports);
    return true;
}

bool apply_boot_json(std::string_view text, Config& cfg, std::string* error)
{
    json::Value root;
    std::string why;
    if (!json::parse(text, root, &why)) return fail(error, "boot.json: " + why);
    if (!root.is_object()) return fail(error, "boot.json is not an object");
    int64_t format = 0;
    if (!get_int(root, "format", 0, 1000, format, error)) return false;
    if (format != 1 && format != 2) {
        return fail(error, "boot.json format " + std::to_string(format) + " is not supported (1 or 2)");
    }
    cfg.boot_json_format = static_cast<int>(format);
    if (!get_string(root, "profile", cfg.profile, error)) return false;
    std::string api;
    if (!get_string(root, "api_level", api, error)) return false;
    if (!api_major(api, cfg.api_level)) return fail(error, "boot.json: api_level '" + api + "' is not a level");

    // Disks, in slot order.
    const json::Value* disks = member(root, "disks", json::Value::Kind::Array, error, "");
    if (!disks) return false;
    cfg.disks = {};
    for (const auto& d : disks->items()) {
        if (!d.is_object()) return fail(error, "boot.json: disks holds a non-object");
        std::string slot, path;
        bool ro = false;
        if (!get_string(d, "slot", slot, error, "disks.") || !get_string(d, "path", path, error, "disks.") ||
            !get_bool(d, "read_only", ro, error, "disks.")) {
            return false;
        }
        const int index = disk_slot(slot);
        if (index < 0) return fail(error, "boot.json: disk slot '" + slot + "' is unknown");
        cfg.disks[static_cast<size_t>(index)] = DiskConfig{path, ro};
    }

    // Device tree fstab.
    const json::Value* dt = member(root, "device_tree", json::Value::Kind::Object, error, "");
    if (!dt) return false;
    const json::Value* fstab = member(*dt, "fstab", json::Value::Kind::Object, error, "device_tree.");
    if (!fstab) return false;
    cfg.dt_fstab.clear();
    for (const auto& [k, v] : fstab->members()) {
        if (!v.is_string()) return fail(error, "boot.json: device_tree.fstab." + k + " is not a string");
        cfg.dt_fstab.emplace_back(k, v.as_string());
    }

    // Transport.
    const json::Value* t = member(root, "transport", json::Value::Kind::Object, error, "");
    if (!t) return false;
    int64_t cid = 0, pipe_port = 0, adb_port = 0;
    if (!get_int(*t, "vsock_guest_cid", 3, 0xffffffffll, cid, error, "transport.") ||
        !get_int(*t, "vsock_pipe_port", 1, 0xffffffffll, pipe_port, error, "transport.") ||
        !get_int(*t, "adb_port", 0, 0xffffffffll, adb_port, error, "transport.")) {
        return false;
    }
    cfg.vsock_guest_cid = static_cast<uint64_t>(cid);
    cfg.vsock_pipe_port = static_cast<uint32_t>(pipe_port);
    cfg.adb_port = static_cast<uint32_t>(adb_port);

    // The guest's properties, for extensions (both formats).
    for (auto [key, map] : {std::pair{"androidboot", &cfg.androidboot}, std::pair{"qemud_props", &cfg.qemud_props}}) {
        const json::Value* props = member(root, key, json::Value::Kind::Object, error, "");
        if (!props) return false;
        map->clear();
        for (const auto& [k, v] : props->members()) {
            if (!v.is_string()) return fail(error, std::string("boot.json: ") + key + "." + k + " is not a string");
            (*map)[k] = v.as_string();
        }
    }

    // Devices and the display.
    if (format == 2) {
        const json::Value* disp = member(root, "display", json::Value::Kind::Object, error, "");
        if (!disp) return false;
        int64_t w = 0, h = 0, dpi = 0, hz = 0;
        if (!get_int(*disp, "width", 0, 16384, w, error, "display.") ||
            !get_int(*disp, "height", 0, 16384, h, error, "display.") ||
            !get_int(*disp, "density", 0, 2000, dpi, error, "display.") ||
            !get_int(*disp, "vsync", 0, 1000, hz, error, "display.")) {
            return false;
        }
        cfg.display = Config::Display{static_cast<uint32_t>(w), static_cast<uint32_t>(h),
                                      static_cast<uint32_t>(dpi), static_cast<uint32_t>(hz)};
        const json::Value* dev = member(root, "devices", json::Value::Kind::Object, error, "");
        return dev && apply_devices_v2(*dev, cfg, error);
    }
    // Format 1: the device set follows the transport and the kernel features.
    std::vector<std::string> features;
    const json::Value* fl = member(root, "kernel_features", json::Value::Kind::Array, error, "");
    if (!fl) return false;
    for (const auto& f : fl->items()) {
        if (!f.is_string()) return fail(error, "boot.json: kernel_features holds a non-string");
        features.push_back(f.as_string());
    }
    std::string pipe_device, pipe;
    if (!get_string(*t, "pipe_device", pipe_device, error, "transport.") ||
        !get_string(*t, "pipe", pipe, error, "transport.")) {
        return false;
    }
    cfg.pipe = pipe_device != "none";
    cfg.vsock = pipe == "vsock" || has_feature(features, "vsock");
    cfg.sync = has_feature(features, "goldfish_sync");
    cfg.address_space = has_feature(features, "goldfish_address_space");
    cfg.battery = has_feature(features, "goldfish_battery");
    cfg.console = has_feature(features, "virtio_console");
    const bool input = has_feature(features, "virtio_input");
    cfg.touchscreens = input ? 1 : 0;
    cfg.keyboard = input;
    cfg.console_ports = cfg.console ? stock_console_ports(cfg.api_level) : std::vector<ConsolePortSpec>{};
    cfg.console2 = cfg.sound = cfg.wifi = false;
    cfg.console2_ports.clear();
    return true;
}

bool parse_config(std::string_view options_text, const std::string* boot_json_text, Config& out,
                  std::string* error)
{
    // Collect the keys first: boot.json applies before them.
    std::vector<std::pair<std::string, std::string>> keys;
    bool have_format = false;
    size_t line_no = 0;
    while (!options_text.empty()) {
        line_no++;
        const size_t nl = options_text.find('\n');
        std::string_view line = trim(options_text.substr(0, nl));
        options_text = nl == std::string_view::npos ? std::string_view{} : options_text.substr(nl + 1);
        if (line.empty() || line.front() == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            return fail(error, "options line " + std::to_string(line_no) + ": no '='");
        }
        std::string key(trim(line.substr(0, eq)));
        std::string value(trim(line.substr(eq + 1)));
        if (key.empty()) return fail(error, "options line " + std::to_string(line_no) + ": empty key");
        if (key == "format") {
            uint64_t f = 0;
            if (!parse_u64(value, f) || f != static_cast<uint64_t>(kOptionFormat)) {
                return fail(error, "options: format " + value + " is not supported (expected 1)");
            }
            have_format = true;
            continue;
        }
        for (const auto& k : keys) {
            if (k.first == key) return fail(error, "options: duplicate key " + key);
        }
        keys.emplace_back(std::move(key), std::move(value));
    }
    if (!have_format) return fail(error, "options: no 'format = 1' line");

    Config cfg;
    cfg.options_path = out.options_path;
    cfg.console_ports = stock_console_ports(cfg.api_level);
    for (const auto& [k, v] : keys) {
        if (k == "boot_json") cfg.boot_json = v;
    }
    if (!cfg.boot_json.empty() || boot_json_text) {
        std::string text;
        if (boot_json_text) {
            text = *boot_json_text;
        } else if (!read_file(cfg.boot_json, text, error)) {
            return false;
        }
        if (!apply_boot_json(text, cfg, error)) return false;
    }

    bool ports_from_api = cfg.boot_json_format == 0;
    bool ports_set = false;  // the option file's console_ports
    for (const auto& [k, v] : keys) {
        const auto bad = [&](const char* what) { return fail(error, "options: " + k + ": " + what); };
        if (k == "boot_json") {
            continue;
        } else if (k == "api_level") {
            uint64_t api = 0;
            if (!parse_u64(v, api) || api < 21 || api > 99) return bad("not an API level");
            cfg.api_level = static_cast<int>(api);
        } else if (k == "devices") {
            cfg.rng = cfg.net = cfg.battery = cfg.sync = cfg.pipe = cfg.address_space = cfg.rtc = false;
            cfg.vsock = cfg.console = cfg.console2 = cfg.keyboard = cfg.sound = cfg.wifi = false;
            unsigned touch = 0;
            for (const auto& w : words(v)) {
                if (w == "none") continue;
                if (w == "rng") cfg.rng = true;
                else if (w == "net") cfg.net = true;
                else if (w == "battery") cfg.battery = true;
                else if (w == "sync") cfg.sync = true;
                else if (w == "pipe") cfg.pipe = true;
                else if (w == "address_space") cfg.address_space = true;
                else if (w == "rtc") cfg.rtc = true;
                else if (w == "vsock") cfg.vsock = true;
                else if (w == "console") cfg.console = true;
                else if (w == "console2") cfg.console2 = true;
                else if (w == "touchscreen") touch = 1;
                else if (w == "keyboard") cfg.keyboard = true;
                else if (w == "sound") cfg.sound = true;
                else if (w == "wifi") cfg.wifi = true;
                else return fail(error, "options: devices: unknown device " + w);
            }
            cfg.touchscreens = touch ? (cfg.touchscreens ? cfg.touchscreens : 1u) : 0u;
        } else if (k == "console_ports" || k == "console2_ports") {
            std::string why;
            if (!parse_console_ports(v, k == "console_ports" ? cfg.console_ports : cfg.console2_ports, &why)) {
                return bad(why.c_str());
            }
            if (k == "console_ports") ports_set = true;
        } else if (k == "touchscreens") {
            uint64_t n = 0;
            if (!parse_u64(v, n) || n > 11) return bad("0 to 11");
            cfg.touchscreens = static_cast<unsigned>(n);
        } else if (k.rfind("disk.", 0) == 0) {
            std::string_view rest = std::string_view(k).substr(5);
            const size_t dot = rest.find('.');
            const int slot = disk_slot(rest.substr(0, dot));
            if (slot < 0) return bad("unknown disk slot");
            DiskConfig& d = cfg.disks[static_cast<size_t>(slot)];
            if (dot == std::string_view::npos) {
                d.path = v == "none" ? std::string() : v;
            } else if (rest.substr(dot + 1) == "read_only") {
                if (!parse_bool(v, d.read_only)) return bad("not a boolean");
            } else {
                return bad("unknown disk key");
            }
        } else if (k.rfind("dt_fstab.", 0) == 0) {
            const std::string name = k.substr(9);
            bool replaced = false;
            for (auto& [fk, fv] : cfg.dt_fstab) {
                if (fk == name) {
                    fv = v;
                    replaced = true;
                }
            }
            if (!replaced) cfg.dt_fstab.emplace_back(name, v);
        } else if (k == "vsock.guest_cid") {
            uint64_t cid = 0;
            if (!parse_u64(v, cid) || cid < 3 || cid > 0xffffffffu) return bad("not a guest CID");
            cfg.vsock_guest_cid = cid;
        } else if (k == "console.input") {
            if (v == "stdin") cfg.console_input = true;
            else if (v == "none") cfg.console_input = false;
            else return bad("stdin or none");
        } else if (k.rfind("console.", 0) == 0) {
            Sink s;
            if (!Sink::parse(v, s)) return bad("null, stdout, stderr, file:<path> or append:<path>");
            cfg.console_sinks[k.substr(8)] = s;
        } else if (k == "adb.forward") {
            if (v == "none") {
                cfg.adb_forward.clear();
            } else {
                const size_t colon = v.rfind(':');
                uint64_t port = 0;
                // Port 0: a free port the host picks (the log names it).
                if (colon == std::string::npos || colon == 0 ||
                    !parse_u64(std::string_view(v).substr(colon + 1), port) || port > 65535) {
                    return bad("<host>:<port> or none");
                }
                cfg.adb_forward = v;
            }
        } else if (k == "net.backend" || k == "wifi.backend") {
            std::string& backend = k == "net.backend" ? cfg.net_backend : cfg.wifi_backend;
            if (v == "none") {
                backend.clear();
            } else {
                if (v.empty() || v.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos) {
                    return bad("none or a backend name");
                }
                backend = v;
            }
        } else if (k == "log") {
            if (!Sink::parse(v, cfg.log)) return bad("null, stdout, stderr, file:<path> or append:<path>");
        } else if (k == "log.level") {
            if (v == "debug") cfg.log_debug = true;
            else if (v == "info") cfg.log_debug = false;
            else return bad("info or debug");
        } else if (k == "battery.capacity") {
            uint64_t c = 0;
            if (!parse_u64(v, c) || c > 100) return bad("0 to 100");
            cfg.battery_capacity = static_cast<int>(c);
        } else if (k == "battery.ac") {
            if (v == "online") cfg.battery_ac = true;
            else if (v == "offline") cfg.battery_ac = false;
            else return bad("online or offline");
        } else if (k == "host_windows") {
            if (!parse_bool(v, cfg.host_windows)) return bad("not a boolean");
        } else if (k == "vcpu_qos") {
            if (!parse_bool(v, cfg.vcpu_qos)) return bad("not a boolean");
        } else if (k == "working_set") {
            cfg.working_set = v == "none" ? std::string() : v;
        } else if (k == "engine_profile") {
            cfg.engine_profile = v == "none" ? std::string() : v;
        } else if (k == "engine_stats") {
            if (!parse_bool(v, cfg.engine_stats)) return bad("not a boolean");
        } else if (k == "engine_units") {
            cfg.engine_units = v == "none" ? std::string() : v;
        } else if (k == "engine_units_map") {
            if (v != "pinned" && v != "state") return bad("pinned or state");
            cfg.engine_units_map = v;
        } else if (k == "extensions") {
            cfg.extensions = words(v);
        } else if (k.rfind("ext.", 0) == 0) {
            cfg.extension_options[k.substr(4)] = v;
        } else {
            return fail(error, "options: unknown key " + k);
        }
        if (k == "api_level") ports_from_api = true;
    }
    if (ports_from_api && !ports_set) cfg.console_ports = stock_console_ports(cfg.api_level);
    std::string why;
    if (!check_ports(cfg, &why)) return fail(error, "board: " + why);
    out = std::move(cfg);
    return true;
}

bool load_config(const std::string& options_path, Config& out, std::string* error)
{
    std::string text;
    if (!read_file(options_path, text, error)) return false;
    Config cfg;
    cfg.options_path = options_path;
    if (!parse_config(text, nullptr, cfg, error)) return false;
    out = std::move(cfg);
    return true;
}

}  // namespace van::runtime
