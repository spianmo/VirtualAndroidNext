// SPDX-License-Identifier: GPL-2.0-or-later
//
// manifest.json of an installed image.
#include <charconv>
#include <cstdio>

#include "errors.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "van/images/install.hpp"

namespace van::images {

namespace {

json::Value string_map(const std::map<std::string, std::string> &m)
{
    json::Value o = json::Value::object();
    for (const auto &[k, v] : m)
        o.set(k, v);
    return o;
}

json::Value string_list(const std::vector<std::string> &v)
{
    json::Value a = json::Value::array();
    for (const auto &s : v)
        a.push(s);
    return a;
}

std::map<std::string, std::string> read_map(const json::Value &root, std::string_view key)
{
    std::map<std::string, std::string> m;
    if (const json::Value *o = root.find(key))
        for (const auto &[k, v] : o->members())
            m[k] = v.as_string();
    return m;
}

std::vector<std::string> read_list(const json::Value *a)
{
    std::vector<std::string> out;
    if (a)
        for (const auto &v : a->items())
            out.push_back(v.as_string());
    return out;
}

std::string crc_hex(std::uint32_t c)
{
    char buf[9];
    std::snprintf(buf, sizeof buf, "%08x", c);
    return buf;
}

} // namespace

std::string Manifest::to_json() const
{
    json::Value root = json::Value::object();
    root.set("format", format);

    json::Value pkg = json::Value::object();
    pkg.set("path", package_path);
    pkg.set("store_id", store_id);
    pkg.set("revision", revision);
    pkg.set("api_level", api_level);
    pkg.set("api_major", api_major);
    pkg.set("api_minor", api_minor);
    pkg.set("extension_level", extension_level);
    pkg.set("tag", tag);
    pkg.set("tags", string_list(tags));
    pkg.set("abi", abi);
    pkg.set("page_size", page_size);
    pkg.set("codename", codename);
    pkg.set("preview", preview);
    pkg.set("android", android);
    root.set("package", std::move(pkg));

    json::Value lic = json::Value::object();
    lic.set("id", license_id);
    lic.set("text_sha1", license_sha1);
    root.set("license", std::move(lic));

    json::Value src = json::Value::object();
    src.set("kind", source_kind);
    src.set("name", source_name);
    src.set("size", source_size);
    src.set("sha1", source_sha1);
    src.set("verified", source_verified);
    root.set("source", std::move(src));

    json::Value sup = json::Value::object();
    sup.set("profile", profile);
    sup.set("tier", tier);
    sup.set("reason", support_reason);
    root.set("support", std::move(sup));

    json::Value lay = json::Value::object();
    lay.set("system", layout.system);
    lay.set("system_partitions", string_list(layout.system_partitions));
    lay.set("userdata", layout.userdata);
    lay.set("vendor", layout.vendor);
    lay.set("metadata", layout.metadata);
    lay.set("kernel", layout.kernel);
    root.set("layout", std::move(lay));

    json::Value files_v = json::Value::array();
    for (const auto &f : files) {
        json::Value fo = json::Value::object();
        fo.set("path", f.path);
        fo.set("size", f.size);
        fo.set("crc32", crc_hex(f.crc32));
        files_v.push(std::move(fo));
    }
    root.set("files", std::move(files_v));
    root.set("vbmeta", string_map(vbmeta));
    root.set("build", string_map(build));
    root.set("source_properties", string_map(source_properties));
    root.set("advanced_features", string_list(advanced_features));
    root.set("kernel_cmdline", kernel_cmdline);
    root.set("notes", string_list(notes));
    return root.dump(2);
}

Manifest Manifest::from_json(std::string_view text)
{
    json::Value root = json::parse(text);
    Manifest m;
    m.format = int(root.get_int("format"));
    if (m.format != kManifestFormat)
        throw Error("manifest format " + std::to_string(m.format) + " is not supported");
    const json::Value &pkg = root.at("package");
    m.package_path = pkg.get_string("path");
    m.store_id = pkg.get_string("store_id");
    m.revision = int(pkg.get_int("revision"));
    m.api_level = pkg.get_string("api_level");
    m.api_major = int(pkg.get_int("api_major"));
    m.api_minor = int(pkg.get_int("api_minor"));
    m.extension_level = int(pkg.get_int("extension_level"));
    m.tag = pkg.get_string("tag");
    m.tags = read_list(pkg.find("tags"));
    m.abi = pkg.get_string("abi");
    m.page_size = std::uint32_t(pkg.get_int("page_size", 4096));
    m.codename = pkg.get_string("codename");
    m.preview = pkg.get_bool("preview");
    m.android = pkg.get_string("android");
    if (const json::Value *lic = root.find("license")) {
        m.license_id = lic->get_string("id");
        m.license_sha1 = lic->get_string("text_sha1");
    }
    if (const json::Value *src = root.find("source")) {
        m.source_kind = src->get_string("kind");
        m.source_name = src->get_string("name");
        m.source_size = std::uint64_t(src->get_int("size"));
        m.source_sha1 = src->get_string("sha1");
        m.source_verified = src->get_bool("verified");
    }
    if (const json::Value *sup = root.find("support")) {
        m.profile = sup->get_string("profile");
        m.tier = int(sup->get_int("tier"));
        m.support_reason = sup->get_string("reason");
    }
    if (const json::Value *lay = root.find("layout")) {
        m.layout.system = lay->get_string("system");
        m.layout.system_partitions = read_list(lay->find("system_partitions"));
        m.layout.userdata = lay->get_string("userdata");
        m.layout.vendor = lay->get_string("vendor");
        m.layout.metadata = lay->get_string("metadata");
        m.layout.kernel = lay->get_string("kernel");
    }
    if (const json::Value *files = root.find("files")) {
        for (const auto &f : files->items()) {
            FileRecord r;
            r.path = f.get_string("path");
            r.size = std::uint64_t(f.get_int("size"));
            std::string hex = f.get_string("crc32", "0");
            auto [end, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), r.crc32, 16);
            if (ec != std::errc() || end != hex.data() + hex.size())
                throw Error("manifest: bad crc32 '" + hex + "' for " + r.path);
            m.files.push_back(std::move(r));
        }
    }
    m.vbmeta = read_map(root, "vbmeta");
    m.build = read_map(root, "build");
    m.source_properties = read_map(root, "source_properties");
    m.advanced_features = read_list(root.find("advanced_features"));
    m.kernel_cmdline = root.get_string("kernel_cmdline");
    m.notes = read_list(root.find("notes"));
    return m;
}

Manifest Manifest::load(const std::filesystem::path &dir)
{
    return as_error([&] { return from_json(io::read_file(dir / kManifestName)); });
}

void Manifest::save(const std::filesystem::path &dir) const
{
    as_error([&] { io::write_file_atomic(dir / kManifestName, to_json()); });
}

const FileRecord *Manifest::file(std::string_view path) const
{
    for (const auto &f : files)
        if (f.path == path)
            return &f;
    return nullptr;
}

} // namespace van::images
