// SPDX-License-Identifier: GPL-2.0-or-later
//
// boot.json (BootInputs): the runtime's input, written by prepare(). Key names
// and types are listed in images/README.md, "Boot inputs".
#include <algorithm>
#include <limits>

#include "errors.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "van/images/prepare.hpp"

namespace van::images {

namespace fs = std::filesystem;

namespace {

json::Value pairs_object(const StringPairs &kv)
{
    json::Value o = json::Value::object();
    for (const auto &[k, v] : kv)
        o.set(k, v);
    return o;
}

StringPairs read_pairs(const json::Value &o, const char *what)
{
    if (!o.is_object())
        throw Error(std::string("boot.json: ") + what + " is not an object");
    StringPairs out;
    for (const auto &[k, v] : o.members())
        out.emplace_back(k, v.as_string());
    return out;
}

std::uint64_t read_u64(const json::Value &o, std::string_view key)
{
    std::int64_t v = o.at(key).as_int();
    if (v < 0)
        throw Error("boot.json: " + std::string(key) + " is negative");
    return std::uint64_t(v);
}

std::uint32_t read_u32(const json::Value &o, std::string_view key)
{
    std::uint64_t v = read_u64(o, key);
    if (v > std::numeric_limits<std::uint32_t>::max())
        throw Error("boot.json: " + std::string(key) + " is out of range");
    return std::uint32_t(v);
}

int read_int(const json::Value &o, std::string_view key)
{
    std::int64_t v = o.at(key).as_int();
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max())
        throw Error("boot.json: " + std::string(key) + " is out of range");
    return int(v);
}

const std::string &read_string(const json::Value &o, std::string_view key)
{
    return o.at(key).as_string();
}

} // namespace

std::string BootInputs::to_json() const
{
    json::Value root = json::Value::object();
    root.set("format", format);
    root.set("profile", profile);
    root.set("tier", tier);
    root.set("api_level", api_level);
    root.set("android", android);
    json::Value image = json::Value::object();
    image.set("dir", image_dir.generic_string());
    image.set("package", package);
    image.set("revision", revision);
    image.set("store_id", store_id);
    image.set("license", license);
    root.set("image", std::move(image));
    root.set("serial", serial);
    root.set("ram_mib", ram_mib);
    root.set("kernel_cmdline", kernel_cmdline);
    if (initrd) {
        json::Value in = json::Value::object();
        in.set("path", initrd->path.generic_string());
        in.set("size", initrd->size);
        in.set("ramdisk_size", initrd->ramdisk_size);
        in.set("overlay_offset", initrd->overlay_offset);
        in.set("overlay_size", initrd->overlay_size);
        in.set("bootconfig_offset", initrd->bootconfig_offset);
        in.set("bootconfig_size", initrd->bootconfig_size);
        root.set("initrd", std::move(in));
    } else {
        root.set("initrd", json::Value());
    }
    root.set("props_delivery", props_delivery);
    root.set("androidboot", pairs_object(androidboot));
    root.set("qemud_props", pairs_object(qemud_props));
    json::Value d = json::Value::array();
    for (const auto &disk : disks) {
        json::Value o = json::Value::object();
        o.set("slot", disk.slot);
        o.set("role", disk.role);
        o.set("path", disk.path.generic_string());
        o.set("read_only", disk.read_only);
        o.set("mmio", disk.mmio);
        d.push(std::move(o));
    }
    root.set("disks", std::move(d));
    json::Value dt = json::Value::object();
    dt.set("hardware", dt_hardware);
    dt.set("fstab", pairs_object(dt_fstab));
    root.set("device_tree", std::move(dt));
    json::Value t = json::Value::object();
    t.set("pipe", transport.pipe);
    t.set("pipe_device", transport.pipe_device);
    t.set("adb", transport.adb);
    t.set("binder", transport.binder);
    t.set("vsock_guest_cid", transport.vsock_guest_cid);
    t.set("vsock_host_cid", transport.vsock_host_cid);
    t.set("vsock_pipe_port", transport.vsock_pipe_port);
    t.set("vsock_refused_port", transport.vsock_refused_port);
    t.set("adb_port", transport.adb_port);
    root.set("transport", std::move(t));
    json::Value f = json::Value::array();
    for (const auto &x : kernel_features)
        f.push(x);
    root.set("kernel_features", std::move(f));
    root.set("selinux", selinux);
    return root.dump(2);
}

BootInputs BootInputs::from_json(std::string_view text)
{
    return as_error([&] {
        json::Value root = json::parse(text);
        if (!root.is_object())
            throw Error("boot.json is not an object");
        BootInputs b;
        b.format = read_int(root, "format");
        if (b.format != kBootJsonFormat)
            throw Error("boot.json format " + std::to_string(b.format) + " is not supported (expected " +
                        std::to_string(kBootJsonFormat) + ")");
        b.profile = read_string(root, "profile");
        b.tier = read_int(root, "tier");
        b.api_level = read_string(root, "api_level");
        b.android = read_string(root, "android");
        const json::Value &image = root.at("image");
        b.image_dir = read_string(image, "dir");
        b.package = read_string(image, "package");
        b.revision = read_int(image, "revision");
        b.store_id = read_string(image, "store_id");
        b.license = read_string(image, "license");
        b.serial = read_string(root, "serial");
        b.ram_mib = read_u32(root, "ram_mib");
        b.kernel_cmdline = read_string(root, "kernel_cmdline");
        const json::Value &in = root.at("initrd");
        if (!in.is_null()) {
            BootInitrd i;
            i.path = read_string(in, "path");
            i.size = read_u64(in, "size");
            i.ramdisk_size = read_u64(in, "ramdisk_size");
            i.overlay_offset = read_u64(in, "overlay_offset");
            i.overlay_size = read_u64(in, "overlay_size");
            i.bootconfig_offset = read_u64(in, "bootconfig_offset");
            i.bootconfig_size = read_u64(in, "bootconfig_size");
            b.initrd = i;
        }
        b.props_delivery = read_string(root, "props_delivery");
        if (b.props_delivery != "bootconfig" && b.props_delivery != "cmdline")
            throw Error("boot.json: props_delivery '" + b.props_delivery + "' is unknown");
        b.androidboot = read_pairs(root.at("androidboot"), "androidboot");
        b.qemud_props = read_pairs(root.at("qemud_props"), "qemud_props");
        for (const auto &o : root.at("disks").items()) {
            BootDisk d;
            d.slot = read_string(o, "slot");
            d.role = read_string(o, "role");
            d.path = read_string(o, "path");
            d.read_only = o.at("read_only").as_bool();
            d.mmio = read_u64(o, "mmio");
            b.disks.push_back(std::move(d));
        }
        const json::Value &dt = root.at("device_tree");
        b.dt_hardware = read_string(dt, "hardware");
        b.dt_fstab = read_pairs(dt.at("fstab"), "device_tree.fstab");
        const json::Value &t = root.at("transport");
        b.transport.pipe = read_string(t, "pipe");
        b.transport.pipe_device = read_string(t, "pipe_device");
        b.transport.adb = read_string(t, "adb");
        b.transport.binder = read_string(t, "binder");
        b.transport.vsock_guest_cid = read_u32(t, "vsock_guest_cid");
        b.transport.vsock_host_cid = read_u32(t, "vsock_host_cid");
        b.transport.vsock_pipe_port = read_u32(t, "vsock_pipe_port");
        b.transport.vsock_refused_port = read_u32(t, "vsock_refused_port");
        b.transport.adb_port = read_u32(t, "adb_port");
        for (const auto &x : root.at("kernel_features").items())
            b.kernel_features.push_back(x.as_string());
        b.selinux = read_string(root, "selinux");
        return b;
    });
}

BootInputs BootInputs::load(const fs::path &file)
{
    return as_error([&] { return from_json(io::read_file(file, 16ull << 20)); });
}

} // namespace van::images
