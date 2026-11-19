// SPDX-License-Identifier: GPL-2.0-or-later
//
// Boot inputs of one instance: <out>/initrd.img, cmdline.txt, bootconfig.txt,
// userdata.img, cache.img, metadata.img, instance.json and boot.json.
// Instance data (userdata, cache, metadata, the serial number) is kept across
// runs unless reset_data is set (the serial number is always kept).
#include "van/images/prepare.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <optional>
#include <random>
#include <set>

#include "bootconfig.hpp"
#include "cpio.hpp"
#include "errors.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "van/images/ext4.hpp"
#include "van/images/hash.hpp"
#include "van/images/install.hpp"
#include "van/images/profile.hpp"
#include "xml.hpp"

namespace van::images {

namespace fs = std::filesystem;

namespace {

using Vars = std::map<std::string, std::string>;

// Expands ${name} (required) and ${name?} (optional: the whole value is
// dropped when name is unset or empty).
std::optional<std::string> expand(const std::string &value, const Vars &vars,
                                  const std::string &where)
{
    std::string out;
    std::size_t i = 0;
    while (i < value.size()) {
        auto at = value.find("${", i);
        if (at == std::string::npos) {
            out.append(value, i, std::string::npos);
            break;
        }
        out.append(value, i, at - i);
        auto end = value.find('}', at);
        if (end == std::string::npos)
            throw Error(where + ": unterminated ${");
        std::string name = value.substr(at + 2, end - at - 2);
        bool optional = !name.empty() && name.back() == '?';
        if (optional)
            name.pop_back();
        auto it = vars.find(name);
        if (it == vars.end() || it->second.empty()) {
            if (optional)
                return std::nullopt;
            throw Error(where + ": ${" + name + "} has no value for this image");
        }
        out += it->second;
        i = end + 1;
    }
    return out;
}

std::string cmdline_arg(const std::string &key, const std::string &value)
{
    if (value.find('"') != std::string::npos || value.find('\n') != std::string::npos)
        throw Error("kernel command line: value of " + key + " cannot be quoted");
    if (value.find_first_of(" \t") != std::string::npos)
        return key + "=\"" + value + "\"";
    return key + "=" + value;
}

void append_words(std::string &cmdline, const std::string &words)
{
    std::string w = xml::trim(words);
    if (w.empty())
        return;
    if (!cmdline.empty())
        cmdline.push_back(' ');
    cmdline += w;
}

bool has_word(const std::string &cmdline, const std::string &word)
{
    std::size_t pos = 0;
    while ((pos = cmdline.find(word, pos)) != std::string::npos) {
        bool start = pos == 0 || cmdline[pos - 1] == ' ';
        bool end = pos + word.size() == cmdline.size() || cmdline[pos + word.size()] == ' ';
        if (start && end)
            return true;
        pos += word.size();
    }
    return false;
}

const char *const kSlots[] = {"vda", "vdb", "vdc", "vdd", "vde"};

bool alnum(const std::string &s)
{
    if (s.empty())
        return false;
    for (char c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)))
            return false;
    return true;
}

// The instance's serial number: generated once, kept in instance.json, so
// that it survives a move of the instance directory.
std::string instance_serial(const fs::path &out_dir)
{
    fs::path file = out_dir / kInstanceJsonName;
    std::error_code ec;
    if (fs::is_regular_file(file, ec)) {
        json::Value v = json::parse(io::read_file(file, 1 << 20));
        std::string serial = v.get_string("serial");
        if (!alnum(serial))
            throw Error(file.string() + ": no valid serial number");
        return serial;
    }
    std::string seed = out_dir.generic_string() + ":" +
                       std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
                       ":" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    try {
        std::random_device rd;
        seed += ":" + std::to_string(rd()) + ":" + std::to_string(rd());
    } catch (const std::exception &) {
        // The time stamps alone still make the value unique enough.
    }
    std::string serial = "VAN" + sha1_hex(seed).substr(0, 12);
    json::Value o = json::Value::object();
    o.set("format", 1);
    o.set("serial", serial);
    io::write_file_atomic(file, o.dump(2));
    return serial;
}

std::uint32_t transport_uint(const Profile &pr, const std::string &key)
{
    long v = pr.get_int("transport." + key, 0);
    if (v < 0 || v > 0xffffffffL)
        throw Error(pr.id() + ": transport." + key + " is out of range");
    return std::uint32_t(v);
}

// Creates `path` through a temporary file so that a cancelled or failed run
// leaves no half-made disk behind.
template <class Fn> void make_atomically(const fs::path &path, Fn &&fn)
{
    fs::path tmp = path;
    tmp += ".tmp";
    std::error_code ec;
    fs::remove(tmp, ec);
    try {
        fn(tmp);
        fs::rename(tmp, path);
    } catch (...) {
        fs::remove(tmp, ec);
        throw;
    }
}

PrepareResult prepare_impl(const fs::path &installed_dir_in, const fs::path &out_dir_in,
                           const ProfileSet &profiles, const PrepareSettings &settings,
                           const Progress &progress)
{
    std::error_code ec;
    const fs::path installed_dir = fs::absolute(installed_dir_in);
    const fs::path out_dir = fs::absolute(out_dir_in);
    Manifest m = Manifest::load(installed_dir);

    // Classified again with the profiles at hand; the manifest's own support
    // fields record the profiles present at install time.
    Support support = classify(m, &profiles);
    if (support.tier <= 0)
        throw Error("the image is not supported: " + support.reason);
    const Profile *pr = profiles.by_id(support.profile_id);
    if (!pr)
        throw Error("profile " + support.profile_id + " is not in " + profiles.dir().string());
    if (auto bad = pr->validate(); !bad.empty())
        throw Error("profile " + support.profile_id + " is invalid: " + bad.front());

    fs::create_directories(out_dir, ec);
    if (ec)
        throw Error("cannot create " + out_dir.string() + ": " + ec.message());

    PrepareResult r;
    r.out_dir = out_dir;
    BootInputs &b = r.boot;
    b.profile = pr->id();
    b.tier = pr->tier();
    b.api_level = m.api_level;
    b.android = m.android;
    b.image_dir = installed_dir;
    b.package = m.package_path;
    b.revision = m.revision;
    b.store_id = m.store_id;
    b.license = m.license_id;

    // Variables for ${...}.
    Vars vars;
    for (const auto &[k, v] : pr->section("defaults"))
        vars[k] = v;
    b.serial = settings.serial.empty() ? instance_serial(out_dir) : settings.serial;
    if (!alnum(b.serial))
        throw Error("serial number must be alphanumeric");
    vars["serial"] = b.serial;
    vars["avd_name"] = settings.avd_name.empty() ? out_dir.filename().string() : settings.avd_name;
    if (!settings.skin.empty())
        vars["skin"] = settings.skin;
    if (settings.lcd_density)
        vars["lcd_density"] = std::to_string(settings.lcd_density);
    b.ram_mib = settings.ram_mib ? settings.ram_mib : std::uint32_t(pr->get_int("defaults.ram_mib", 0));
    if (b.ram_mib < 1024)
        throw Error("RAM must be at least 1024 MiB");
    vars["ram_mib"] = std::to_string(b.ram_mib);
    vars["adb_pubkey"] = xml::trim(settings.adb_pubkey);
    vars["timezone"] = settings.timezone;
    for (const auto &[k, v] : m.vbmeta)
        vars["vbmeta." + k] = v;
    for (std::size_t i = 0; i < 5; i++) {
        char hex[24];
        std::snprintf(hex, sizeof hex, "%llx", static_cast<unsigned long long>(pr->disk_mmio(i)));
        vars[std::string("mmio.") + kSlots[i]] = hex;
    }

    // androidboot.* properties.
    std::map<std::string, std::string> props;
    for (const auto &[k, v] : pr->section("props"))
        if (auto e = expand(v, vars, pr->id() + " props." + k); e && !e->empty())
            props[k] = *e;
    if (pr->get("boot.selinux") == "permissive" && !props.count("selinux"))
        props["selinux"] = "permissive";
    for (const auto &[k, v] : settings.props) {
        std::string key = k.rfind("androidboot.", 0) == 0 ? k.substr(12) : k;
        if (v.empty())
            props.erase(key);
        else
            props[key] = v;
    }
    for (const auto &[k, v] : props)
        b.androidboot.emplace_back("androidboot." + k, v);

    // Kernel command line.
    b.props_delivery = pr->get("boot.props");
    const bool has_initrd = pr->get("boot.initrd") == "ramdisk";
    std::string cmdline;
    if (auto e = expand(pr->get("kernel.cmdline"), vars, pr->id() + " kernel.cmdline"))
        append_words(cmdline, *e);
    {
        // The archive's kernel_cmdline.txt (8250.nr_uarts=1 on 35+).
        std::string extra = m.kernel_cmdline;
        std::string word;
        for (std::size_t i = 0; i <= extra.size(); i++) {
            if (i == extra.size() || extra[i] == ' ' || extra[i] == '\n' || extra[i] == '\t') {
                if (!word.empty() && !has_word(cmdline, word))
                    append_words(cmdline, word);
                word.clear();
            } else {
                word.push_back(extra[i]);
            }
        }
    }
    if (!has_initrd)
        append_words(cmdline, "root=" + pr->get("boot.root") + " rootwait ro init=/init");
    for (const auto &[k, v] : pr->section("cmdline_props"))
        if (auto e = expand(v, vars, pr->id() + " cmdline_props." + k); e && !e->empty())
            append_words(cmdline, cmdline_arg(k, *e));
    StringPairs bootconfig;
    if (b.props_delivery == "cmdline") {
        for (const auto &[k, v] : b.androidboot)
            append_words(cmdline, cmdline_arg(k, v));
    } else {
        append_words(cmdline, "bootconfig");
        bootconfig = b.androidboot;
    }
    if (cmdline.size() + 1 > kMaxCmdline)
        throw Error("kernel command line is " + std::to_string(cmdline.size()) +
                    " bytes; the limit is " + std::to_string(kMaxCmdline - 1));
    b.kernel_cmdline = cmdline;

    // qemud "boot-properties" service.
    for (const auto &[k, v] : pr->section("qemud_props"))
        if (auto e = expand(v, vars, pr->id() + " qemud_props." + k); e && !e->empty())
            b.qemud_props.emplace_back(k, *e);

    // initrd = stock ramdisk [+ zero padding + modules.load overlay] [+ bootconfig].
    if (has_initrd) {
        fs::path ramdisk = installed_dir / "ramdisk.img";
        BootInitrd in;
        in.path = out_dir / "initrd.img";
        make_atomically(in.path, [&](const fs::path &tmp) {
            io::File src(ramdisk, io::File::Mode::Read);
            io::File out(tmp, io::File::Mode::Create);
            in.ramdisk_size = src.size();
            std::string buf(std::size_t(in.ramdisk_size), '\0');
            if (!buf.empty())
                src.read_at(0, buf.data(), buf.size());
            std::uint64_t pos = 0;
            out.write_at(pos, buf.data(), buf.size());
            pos += buf.size();
            report(progress, "initrd", 1, 3);

            std::vector<std::string> overlay = pr->get_list("boot.modules_overlay");
            if (!overlay.empty()) {
                // At least 4 zero bytes end an LZ4-legacy stream (the kernel's
                // unlz4 stops at a zero chunk size); the cpio must start on a
                // 4-byte boundary.
                std::string pad(4 + (4 - pos % 4) % 4, '\0');
                out.write_at(pos, pad.data(), pad.size());
                pos += pad.size();
                std::set<std::string> dirs;
                std::vector<cpio::Entry> entries;
                for (const auto &path : overlay) {
                    for (std::size_t s = path.find('/'); s != std::string::npos; s = path.find('/', s + 1))
                        dirs.insert(path.substr(0, s));
                }
                for (const auto &d : dirs)
                    entries.push_back({d, 040755, {}, 0, 0});
                for (const auto &path : overlay)
                    entries.push_back({path, 0100644, {}, 0, 0});
                std::string archive = cpio::write_newc(entries);
                in.overlay_offset = pos;
                in.overlay_size = archive.size();
                out.write_at(pos, archive.data(), archive.size());
                pos += archive.size();
            }
            report(progress, "initrd", 2, 3);
            if (b.props_delivery == "bootconfig") {
                std::string blob = bootconfig::trailer(bootconfig::format(bootconfig), pos);
                in.bootconfig_offset = pos;
                in.bootconfig_size = blob.size();
                out.write_at(pos, blob.data(), blob.size());
                pos += blob.size();
            }
            out.truncate(pos);
            out.sync();
            out.close();
            in.size = pos;
            report(progress, "initrd", 3, 3);
        });
        b.initrd = in;
    } else {
        fs::remove(out_dir / "initrd.img", ec);
    }

    // Disks in virtio-mmio order.
    for (std::size_t i = 0; i < 5; i++) {
        BootDisk d;
        d.slot = kSlots[i];
        d.role = pr->require(std::string("disks.") + kSlots[i]);
        d.mmio = pr->disk_mmio(i);
        bool created = false;
        if (d.role == "system") {
            d.path = installed_dir / "system.img";
            d.read_only = true;
            if (!fs::is_regular_file(d.path, ec))
                throw Error("the image has no system.img");
        } else if (d.role == "vendor") {
            d.read_only = true;
            d.path = installed_dir / "vendor.img";
            if (!fs::is_regular_file(d.path, ec)) {
                d.path = out_dir / "vendor-placeholder.img";
                if (!fs::exists(d.path, ec)) {
                    make_atomically(d.path, [](const fs::path &tmp) {
                        io::File f(tmp, io::File::Mode::Create);
                        f.truncate(1 << 20);
                        f.close();
                    });
                    created = true;
                }
            }
        } else if (d.role == "userdata" || d.role == "cache") {
            bool user = d.role == "userdata";
            d.path = out_dir / (user ? "userdata.img" : "cache.img");
            if (settings.reset_data || !fs::exists(d.path, ec)) {
                Ext4Options o;
                std::uint64_t mib = user ? (settings.userdata_mib ? settings.userdata_mib
                                                                  : std::uint64_t(pr->get_int("defaults.userdata_mib", 0)))
                                         : std::uint64_t(pr->get_int("defaults.cache_mib", 0));
                o.size_bytes = mib << 20;
                o.label = user ? "" : "cache";
                make_atomically(d.path, [&](const fs::path &tmp) {
                    make_ext4(tmp, o, [&](std::string_view, std::uint64_t done, std::uint64_t total) {
                        return !progress || progress(d.role, done, total);
                    });
                });
                created = true;
            }
        } else if (d.role == "metadata") {
            d.path = out_dir / "metadata.img";
            fs::path src = installed_dir / "encryptionkey.img";
            if (settings.reset_data || !fs::exists(d.path, ec)) {
                make_atomically(d.path, [&](const fs::path &tmp) {
                    if (fs::is_regular_file(src, ec)) {
                        io::copy_file_sparse(src, tmp, progress, "metadata");
                    } else {
                        io::File f(tmp, io::File::Mode::Create);
                        f.truncate(1 << 20);
                        f.close();
                    }
                });
                created = true;
            }
        } else {
            throw Error("unknown disk role " + d.role);
        }
        if (created)
            r.created.push_back(d.role);
        b.disks.push_back(std::move(d));
    }

    // Device tree, transport, kernel.
    b.dt_hardware = pr->get("board.hardware", "ranchu");
    if (pr->get("boot.dt_fstab") != "none")
        for (const auto &[k, v] : pr->section("dt_fstab"))
            if (auto e = expand(v, vars, pr->id() + " dt_fstab." + k); e && !e->empty())
                b.dt_fstab.emplace_back(k, *e);
    b.transport.pipe = pr->get("transport.pipe");
    b.transport.pipe_device = pr->get("transport.pipe_device");
    b.transport.adb = pr->get("transport.adb");
    b.transport.binder = pr->get("transport.binder");
    b.transport.vsock_guest_cid = transport_uint(*pr, "vsock_guest_cid");
    b.transport.vsock_host_cid = transport_uint(*pr, "vsock_host_cid");
    b.transport.vsock_pipe_port = transport_uint(*pr, "vsock_pipe_port");
    b.transport.vsock_refused_port = transport_uint(*pr, "vsock_refused_port");
    b.transport.adb_port = transport_uint(*pr, "adb_port");
    b.kernel_features = pr->get_list("kernel.features");
    b.selinux = pr->get("boot.selinux");

    // Human-readable copies and boot.json.
    io::write_file_atomic(out_dir / "cmdline.txt", cmdline + "\n");
    if (!bootconfig.empty())
        io::write_file_atomic(out_dir / "bootconfig.txt", bootconfig::format(bootconfig));
    else
        fs::remove(out_dir / "bootconfig.txt", ec);
    r.boot_json = out_dir / kBootJsonName;
    io::write_file_atomic(r.boot_json, b.to_json());
    return r;
}

} // namespace

bool PrepareResult::was_created(std::string_view role) const
{
    return std::find(created.begin(), created.end(), role) != created.end();
}

PrepareResult prepare(const fs::path &installed_dir, const fs::path &out_dir,
                      const ProfileSet &profiles, const PrepareSettings &settings,
                      const Progress &progress)
{
    return as_error([&] { return prepare_impl(installed_dir, out_dir, profiles, settings, progress); });
}

} // namespace van::images
