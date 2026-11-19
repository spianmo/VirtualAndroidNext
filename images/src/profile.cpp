// SPDX-License-Identifier: GPL-2.0-or-later
//
// Profile files: "[section]" headers, "key = value", "key += value" (append to
// a space-separated list), "include = file" and '#' comment lines. A comment
// is a whole line: a value may not contain whitespace followed by '#'.
#include "van/images/profile.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>

#include "errors.hpp"
#include "van/images/catalog.hpp"
#include "xml.hpp"

namespace van::images {

namespace fs = std::filesystem;

namespace {

std::string read_text(const fs::path &p)
{
    std::ifstream in(p, std::ios::binary);
    if (!in)
        throw Error("cannot read " + p.string());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool valid_key(std::string_view k)
{
    if (k.empty())
        return false;
    for (char c : k)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-'))
            return false;
    return true;
}

bool one_of(const std::string &v, std::initializer_list<std::string_view> allowed)
{
    return std::find(allowed.begin(), allowed.end(), v) != allowed.end();
}

bool is_uint(const std::string &v)
{
    return !v.empty() && v.find_first_not_of("0123456789") == std::string::npos;
}

// A decimal unsigned integer that fits into 63 bits.
std::optional<std::uint64_t> to_uint(const std::string &v)
{
    std::uint64_t x = 0;
    if (!is_uint(v))
        return std::nullopt;
    auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), x);
    if (ec != std::errc() || p != v.data() + v.size() || x > (std::uint64_t(1) << 62))
        return std::nullopt;
    return x;
}

// "0x..." hexadecimal.
std::optional<std::uint64_t> to_hex(const std::string &v)
{
    if (v.size() < 3 || v[0] != '0' || (v[1] != 'x' && v[1] != 'X'))
        return std::nullopt;
    std::uint64_t x = 0;
    auto [p, ec] = std::from_chars(v.data() + 2, v.data() + v.size(), x, 16);
    if (ec != std::errc() || p != v.data() + v.size())
        return std::nullopt;
    return x;
}

const char *const kTransportStrings[] = {"pipe", "pipe_device", "adb", "binder"};
const char *const kTransportNumbers[] = {"vsock_guest_cid", "vsock_host_cid", "vsock_pipe_port",
                                         "vsock_refused_port", "adb_port"};

// ${name} and ${name?} references in a value.
std::vector<std::string> placeholders_in(std::string_view v)
{
    std::vector<std::string> out;
    for (std::size_t i = 0; (i = v.find("${", i)) != std::string_view::npos;) {
        auto end = v.find('}', i);
        if (end == std::string_view::npos) {
            out.push_back("<unterminated>");
            break;
        }
        std::string name(v.substr(i + 2, end - i - 2));
        if (!name.empty() && name.back() == '?')
            name.pop_back();
        out.push_back(name);
        i = end + 1;
    }
    return out;
}

} // namespace

const std::vector<std::string_view> &known_kernel_features()
{
    static const std::vector<std::string_view> f = {
        "ashmem",              // /dev/ashmem (ACK ioctl ABI)
        "binder_devices",      // /dev/binder, /dev/hwbinder, /dev/vndbinder misc devices
        "binderfs",            // binderfs mounted by init
        "bootconfig",          // androidboot.* from /proc/bootconfig
        "bpf_jit_sysctl",      // net.core.bpf_jit_enable/kallsyms writable (34+)
        "bpf_jited_len",       // non-zero jited_prog_len reported (36+)
        "cgroup1_memory",      // memory controller on cgroup v1
        "cgroup1_cpuset",      // cpuset controller on cgroup v1
        "cgroup2_freezer",     // freezer on cgroup v2
        "devicetree_fstab",    // /proc/device-tree/firmware/android/fstab (28)
        "dm_bow",              // checkpoint=block on /data
        "dm_crypt",            // FDE /data (28)
        "dm_default_key",      // metadata encryption of /data (30+)
        "dm_linear",           // logical partitions in super
        "dm_verity",           // APEX payloads
        "dma_heap",            // /dev/dma_heap/system
        "erofs_lz4",           // system_dlkm (34+)
        "ext4",
        "fscrypt",
        "fsverity",
        "fuse",
        "goldfish_address_space",
        "goldfish_battery",
        "goldfish_events",     // goldfish keypad/touch input (28)
        "goldfish_pipe",       // /dev/goldfish_pipe (or the _dprctd name, see transport)
        "goldfish_sync",
        "loop",
        "module_sink",         // init_module/finit_module answer -EEXIST
        "quota",               // usr/grp/prj quota on /data
        "selinux",
        "unicode",             // casefolding for /data
        "userfaultfd",
        "virtio_console",      // hvc0/hvc1 and named virtio-serial ports
        "virtio_input",        // virtio_input_multi_touch_N and the keyboard
        "vsock",               // AF_VSOCK guest CID 77, pipe services on host port 5000
    };
    return f;
}

const std::vector<std::string_view> &known_placeholders()
{
    static const std::vector<std::string_view> p = {
        "serial", "avd_name", "skin", "lcd_density", "ram_mib", "adb_pubkey", "timezone",
        "vbmeta.size", "vbmeta.hash_alg", "vbmeta.digest",
        // board.disk_mmio_base + n * board.disk_mmio_stride in lower-case hex
        // without 0x, as Linux names the platform device ("a003600").
        "mmio.vda", "mmio.vdb", "mmio.vdc", "mmio.vdd", "mmio.vde",
    };
    return p;
}

Profile Profile::load(const fs::path &file)
{
    return as_error([&] { return parse(read_text(file), file); });
}

Profile Profile::parse(std::string_view text, const fs::path &origin, int depth)
{
    if (depth > 8)
        throw Error(origin.string() + ": includes nested too deeply");
    Profile p;
    p.file_ = origin;
    std::string section;
    std::size_t lineno = 0;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        auto nl = text.find('\n', pos);
        std::string_view raw = text.substr(pos, nl == std::string_view::npos ? text.size() - pos
                                                                             : nl - pos);
        pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
        lineno++;
        std::string line = xml::trim(raw);
        auto where = [&] { return origin.string() + ":" + std::to_string(lineno) + ": "; };
        if (line.empty() || line[0] == '#')
            continue;
        if (line[0] == '[') {
            if (line.back() != ']')
                throw Error(where() + "malformed section header");
            section = xml::trim(std::string_view(line).substr(1, line.size() - 2));
            if (!valid_key(section) || section.find('.') != std::string::npos)
                throw Error(where() + "bad section name '" + section + "'");
            continue;
        }
        auto eq = line.find('=');
        if (eq == std::string::npos)
            throw Error(where() + "expected 'key = value'");
        bool append = eq > 0 && line[eq - 1] == '+';
        std::string key = xml::trim(std::string_view(line).substr(0, append ? eq - 1 : eq));
        std::string value = xml::trim(std::string_view(line).substr(eq + 1));
        if (!valid_key(key))
            throw Error(where() + "bad key '" + key + "'");
        for (std::size_t h = value.find('#'); h != std::string::npos; h = value.find('#', h + 1))
            if (h > 0 && (value[h - 1] == ' ' || value[h - 1] == '\t'))
                throw Error(where() + "'#' after a value: comments must be on their own line");
        if (section.empty()) {
            if (key != "include" || append)
                throw Error(where() + "only 'include' may precede the first section");
            fs::path inc = origin.parent_path() / value;
            if (value.empty() || value.find('/') != std::string::npos ||
                value.find("..") != std::string::npos)
                throw Error(where() + "include must name a file in the same directory");
            Profile base = parse(read_text(inc), inc, depth + 1);
            for (auto &[k, v] : base.values_)
                p.values_[k] = v;
            continue;
        }
        std::string full = section + "." + key;
        if (append) {
            std::string &cur = p.values_[full];
            if (!cur.empty() && !value.empty())
                cur += ' ';
            cur += value;
        } else {
            p.values_[full] = value;
        }
    }
    p.id_ = p.get("profile.id");
    return p;
}

bool Profile::has(std::string_view key) const { return values_.count(std::string(key)) != 0; }

std::string Profile::get(std::string_view key, std::string_view fallback) const
{
    auto it = values_.find(std::string(key));
    return it == values_.end() ? std::string(fallback) : it->second;
}

std::string Profile::require(std::string_view key) const
{
    auto it = values_.find(std::string(key));
    if (it == values_.end())
        throw Error(file_.string() + ": missing " + std::string(key));
    return it->second;
}

std::uint64_t Profile::disk_mmio(std::size_t slot) const
{
    auto base = to_hex(get("board.disk_mmio_base"));
    auto stride = to_hex(get("board.disk_mmio_stride"));
    if (!base || !stride || *stride == 0)
        throw Error(file_.string() + ": board.disk_mmio_base and board.disk_mmio_stride must be "
                                     "0x... hexadecimal");
    if (slot >= 5)
        throw Error("disk slot " + std::to_string(slot) + " out of range");
    return *base + slot * *stride;
}

long Profile::get_int(std::string_view key, long fallback) const
{
    auto it = values_.find(std::string(key));
    if (it == values_.end())
        return fallback;
    long v = 0;
    const std::string &s = it->second;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || p != s.data() + s.size())
        throw Error(file_.string() + ": " + std::string(key) + " is not an integer");
    return v;
}

std::vector<std::string> Profile::get_list(std::string_view key) const
{
    std::vector<std::string> out;
    std::istringstream in(get(key));
    std::string w;
    while (in >> w)
        out.push_back(w);
    return out;
}

std::vector<std::pair<std::string, std::string>> Profile::section(std::string_view name) const
{
    std::vector<std::pair<std::string, std::string>> out;
    std::string prefix = std::string(name) + ".";
    for (auto it = values_.lower_bound(prefix); it != values_.end(); ++it) {
        if (it->first.compare(0, prefix.size(), prefix) != 0)
            break;
        out.emplace_back(it->first.substr(prefix.size()), it->second);
    }
    return out;
}

std::vector<std::string> Profile::validate() const
{
    std::vector<std::string> bad;
    auto need = [&](const char *key) -> std::string {
        if (!has(key)) {
            bad.push_back(std::string("missing ") + key);
            return {};
        }
        return get(key);
    };
    auto check_enum = [&](const char *key, std::initializer_list<std::string_view> allowed) {
        std::string v = need(key);
        if (has(key) && !one_of(v, allowed))
            bad.push_back(std::string(key) + " = '" + v + "' is not allowed");
    };
    auto check_uint = [&](const std::string &key, std::uint64_t min) {
        std::string v = need(key.c_str());
        auto x = to_uint(v);
        if (has(key) && (!x || *x < min))
            bad.push_back(key + " must be an integer >= " + std::to_string(min));
    };

    if (need("profile.id").empty())
        bad.push_back("profile.id is empty");
    std::string api = need("profile.api");
    try {
        if (!api.empty())
            (void)ApiLevel::parse(api);
    } catch (const Error &e) {
        bad.push_back(e.what());
    }
    need("profile.android");
    check_enum("profile.tier", {"0", "1", "2", "3"});
    check_enum("profile.abi", {"arm64-v8a"});
    check_enum("profile.page_size", {"4096"});

    check_enum("boot.props", {"bootconfig", "cmdline"});
    check_enum("boot.initrd", {"ramdisk", "none"});
    if (get("boot.initrd") == "none" && get("boot.root").empty())
        bad.push_back("boot.initrd = none needs boot.root");
    check_enum("boot.dt_fstab", {"none", "vendor"});
    check_enum("boot.selinux", {"enforcing", "permissive"});
    for (const auto &path : get_list("boot.modules_overlay"))
        if (path.empty() || path[0] == '/' || path.find("..") != std::string::npos)
            bad.push_back("boot.modules_overlay path '" + path + "' must be relative");
    if (get("boot.initrd") == "none" && !get("boot.modules_overlay").empty())
        bad.push_back("boot.modules_overlay needs an initrd");
    if (get("boot.initrd") == "none" && get("boot.props") == "bootconfig")
        bad.push_back("bootconfig needs an initrd");

    need("kernel.cmdline");
    std::set<std::string_view> known(known_kernel_features().begin(),
                                     known_kernel_features().end());
    for (const auto &f : get_list("kernel.features"))
        if (!known.count(f))
            bad.push_back("unknown kernel feature '" + f + "'");

    check_enum("transport.pipe", {"vsock", "goldfish_pipe"});
    check_enum("transport.pipe_device", {"goldfish_pipe", "goldfish_pipe_dprctd", "none"});
    check_enum("transport.adb", {"vsock", "qemud"});
    check_enum("transport.binder", {"binderfs", "devices"});
    for (const char *k : kTransportNumbers)
        check_uint(std::string("transport.") + k, 0);
    for (const auto &[k, v] : section("transport")) {
        bool known = false;
        for (const char *t : kTransportStrings)
            known = known || k == t;
        for (const char *t : kTransportNumbers)
            known = known || k == t;
        if (!known)
            bad.push_back("unknown key transport." + k);
    }

    need("board.hardware");
    for (const char *k : {"board.disk_mmio_base", "board.disk_mmio_stride"}) {
        std::string v = need(k);
        auto x = to_hex(v);
        if (has(k) && (!x || *x == 0 || *x > 0xffffffffull))
            bad.push_back(std::string(k) + " must be a non-zero 32-bit 0x... value");
    }

    check_enum("archive.system", {"gpt-super", "gpt-system", "bare-ext4"});
    check_enum("archive.userdata", {"seed", "empty_data_disk"});
    check_enum("archive.vendor", {"image", "none"});
    check_enum("archive.metadata", {"gpt-metadata", "raw"});

    static const char *const slots[] = {"vda", "vdb", "vdc", "vdd", "vde"};
    static const char *const roles[] = {"system", "cache", "userdata", "metadata", "vendor"};
    for (int i = 0; i < 5; i++) {
        std::string k = std::string("disks.") + slots[i];
        if (get(k) != roles[i])
            bad.push_back(k + " must be " + roles[i]);
    }
    if (section("disks").size() != 5)
        bad.push_back("[disks] must list exactly vda..vde");

    check_uint("defaults.ram_mib", 1024);
    check_uint("defaults.userdata_mib", 512);
    check_uint("defaults.cache_mib", 16);
    check_uint("defaults.lcd_density", 120);
    need("defaults.dalvik_heap");
    std::string skin = need("defaults.skin");
    if (!skin.empty()) {
        auto x = skin.find('x');
        if (x == std::string::npos || !is_uint(skin.substr(0, x)) || !is_uint(skin.substr(x + 1)))
            bad.push_back("defaults.skin must be WxH");
    }

    std::set<std::string> names(known_placeholders().begin(), known_placeholders().end());
    for (const auto &[k, v] : section("defaults"))
        names.insert(k);
    for (const auto &[k, v] : values_)
        for (const auto &ph : placeholders_in(v))
            if (!names.count(ph))
                bad.push_back(k + ": unknown placeholder ${" + ph + "}");

    if (get("boot.props") == "bootconfig" && section("props").empty())
        bad.push_back("[props] is empty");
    for (const auto &[k, v] : section("props"))
        if (v.find('"') != std::string::npos && v.find('\'') != std::string::npos)
            bad.push_back("props." + k + " mixes quote characters");
    return bad;
}

ProfileSet ProfileSet::load_dir(const fs::path &dir)
{
    return as_error([&] {
        ProfileSet set;
        set.dir_ = dir;
        std::error_code ec;
        if (!fs::is_directory(dir, ec))
            throw Error("profile directory " + dir.string() + " does not exist");
        std::vector<fs::path> files;
        for (const auto &e : fs::directory_iterator(dir))
            if (e.is_regular_file() && e.path().extension() == ".profile")
                files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (const auto &f : files) {
            Profile p = Profile::load(f);
            if (p.id().empty())
                throw Error(f.string() + ": no profile.id");
            if (set.by_id(p.id()))
                throw Error(f.string() + ": duplicate profile id " + p.id());
            set.profiles_.push_back(std::move(p));
        }
        if (set.profiles_.empty())
            throw Error("no *.profile files in " + dir.string());
        return set;
    });
}

const Profile *ProfileSet::by_id(std::string_view id) const
{
    for (const auto &p : profiles_)
        if (p.id() == id)
            return &p;
    return nullptr;
}

const Profile *ProfileSet::for_api(const ApiLevel &api) const { return for_api(api.major, api.minor); }

const Profile *ProfileSet::for_api(int major, int minor) const
{
    const Profile *below = nullptr;
    int below_minor = -1;
    const Profile *above = nullptr;
    int above_minor = 1 << 30;
    for (const auto &p : profiles_) {
        ApiLevel a;
        try {
            a = ApiLevel::parse(p.api());
        } catch (const Error &) {
            continue;
        }
        if (a.major != major)
            continue;
        if (a.minor == minor)
            return &p;
        if (a.minor < minor && a.minor > below_minor) {
            below = &p;
            below_minor = a.minor;
        }
        if (a.minor > minor && a.minor < above_minor) {
            above = &p;
            above_minor = a.minor;
        }
    }
    return below ? below : above;
}

} // namespace van::images
