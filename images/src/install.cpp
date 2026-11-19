// SPDX-License-Identifier: GPL-2.0-or-later
//
// Installer: verify, unpack (or import a directory), detect the layout, write
// the manifest, then move the staging directory into place.
#include "van/images/install.hpp"

#include <algorithm>
#include <charconv>
#include <memory>

#include "errors.hpp"
#include "fileio.hpp"
#include "gpt.hpp"
#include "props.hpp"
#include "van/images/hash.hpp"
#include "van/images/profile.hpp"
#include "xml.hpp"
#include "zip.hpp"

namespace van::images {

namespace fs = std::filesystem;

namespace {

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

std::vector<std::string> split_commas(std::string_view s)
{
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        auto c = s.find(',', start);
        std::string part = xml::trim(s.substr(start, c == std::string_view::npos ? std::string_view::npos
                                                                                 : c - start));
        if (!part.empty())
            out.push_back(part);
        if (c == std::string_view::npos)
            break;
        start = c + 1;
    }
    return out;
}

// Common first path component of all entries ("arm64-v8a/"), or "".
std::string common_prefix(const std::vector<zip::Entry> &entries)
{
    std::string prefix;
    for (const auto &e : entries) {
        auto slash = e.name.find('/');
        if (slash == std::string::npos)
            return {};
        std::string first = e.name.substr(0, slash + 1);
        if (prefix.empty())
            prefix = first;
        else if (prefix != first)
            return {};
    }
    return prefix;
}

std::string read_optional(const fs::path &p)
{
    std::error_code ec;
    if (!fs::is_regular_file(p, ec))
        return {};
    return io::read_file(p, 16ull << 20);
}

Layout detect_layout(const fs::path &dir, std::vector<std::string> &notes)
{
    Layout l;
    std::error_code ec;
    fs::path sys = dir / "system.img";
    if (!fs::is_regular_file(sys, ec))
        throw Error("the image has no system.img");
    gpt::Table t = gpt::read(sys);
    if (t.present) {
        for (const auto &p : t.partitions)
            l.system_partitions.push_back(p.name);
        auto has = [&](std::string_view n) {
            return std::find(l.system_partitions.begin(), l.system_partitions.end(), n) !=
                   l.system_partitions.end();
        };
        l.system = has("super") ? "gpt-super" : has("system") ? "gpt-system" : "gpt-other";
    } else {
        l.system = gpt::is_ext4(sys) ? "bare-ext4" : "unknown";
    }
    if (fs::is_regular_file(dir / "data" / "empty_data_disk", ec))
        l.userdata = "empty_data_disk";
    else if (fs::is_regular_file(dir / "userdata.img", ec))
        l.userdata = "seed";
    else
        l.userdata = "none";
    l.vendor = fs::is_regular_file(dir / "vendor.img", ec) ? "image" : "none";
    fs::path key = dir / "encryptionkey.img";
    if (fs::is_regular_file(key, ec)) {
        gpt::Table k = gpt::read(key);
        bool meta = false;
        for (const auto &p : k.partitions)
            meta = meta || p.name == "metadata";
        l.metadata = meta ? "gpt-metadata" : "raw";
    } else {
        l.metadata = "none";
    }
    for (const char *k : {"kernel-ranchu", "kernel-ranchu-64", "kernel-qemu"})
        if (fs::is_regular_file(dir / k, ec)) {
            l.kernel = k;
            break;
        }
    if (!fs::is_regular_file(dir / "ramdisk.img", ec))
        notes.push_back("the image has no ramdisk.img");
    return l;
}

// A catalog-like package description for the support classification.
Package describe(const Manifest &m)
{
    Package p;
    p.path = m.package_path;
    p.abi = m.abi;
    p.api = ApiLevel::parse(m.api_level);
    p.path_tag = m.tag;
    for (const auto &t : m.tags)
        p.tags.push_back({t, {}});
    p.codename = m.codename;
    p.license_id = m.license_id;
    p.revision = m.revision;
    std::vector<std::string> seg;
    for (std::size_t start = 0;;) {
        auto semi = m.package_path.find(';', start);
        seg.push_back(m.package_path.substr(start, semi == std::string::npos ? std::string::npos
                                                                             : semi - start));
        if (semi == std::string::npos)
            break;
        start = semi + 1;
    }
    if (seg.size() == 4) {
        p.platform = seg[1];
        p.path_tag = seg[2];
    }
    return p;
}

// Some archives ship unexpanded build variables in source.properties
// ("AndroidVersion.ExtensionLevel=${PLATFORM_SDK_EXTENSION_VERSION}" on API
// 33): such values count as absent.
int property_int(Manifest &m, const std::map<std::string, std::string> &sp, const char *key)
{
    auto it = sp.find(key);
    if (it == sp.end() || it->second.empty())
        return 0;
    int v = 0;
    const std::string &s = it->second;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || p != s.data() + s.size()) {
        m.notes.push_back(std::string("source.properties: ") + key + " is not a number ('" + s + "')");
        return 0;
    }
    return v;
}

void fill_identity_from_properties(Manifest &m, const std::map<std::string, std::string> &sp)
{
    auto get = [&](const char *k) {
        auto it = sp.find(k);
        return it == sp.end() ? std::string() : it->second;
    };
    m.api_level = get("AndroidVersion.ApiLevel");
    if (m.api_level.empty())
        throw Error("source.properties has no AndroidVersion.ApiLevel; pass the package identity");
    m.abi = get("SystemImage.Abi");
    m.tags = split_commas(get("SystemImage.TagId"));
    if (m.tags.empty())
        m.tags.push_back("default");
    m.tag = m.tags.front();
    if (m.tag == "page_size_16kb" && m.tags.size() > 1)
        m.tag = m.tags[1];
    m.revision = property_int(m, sp, "Pkg.Revision");
    m.codename = get("AndroidVersion.CodeName");
    m.extension_level = property_int(m, sp, "AndroidVersion.ExtensionLevel");
    bool ps16k = std::find(m.tags.begin(), m.tags.end(), "page_size_16kb") != m.tags.end();
    std::string api = ApiLevel::parse(m.api_level).canonical();
    m.package_path = "system-images;android-" + api + ";" + m.tag + (ps16k ? "_ps16k" : "") + ";" + m.abi;
    m.page_size = ps16k ? 16384 : 4096;
}

void finish_identity(Manifest &m)
{
    ApiLevel a = ApiLevel::parse(m.api_level);
    m.api_major = a.major;
    m.api_minor = a.minor;
    m.android = android_release_name(a.major);
    Package p = describe(m);
    m.store_id = p.store_id();
    m.preview = p.is_preview();
}

void compare_with_profile(Manifest &m, const Profile &pr)
{
    auto cmp = [&](const char *key, const std::string &have) {
        std::string want = pr.get(key);
        if (!want.empty() && want != have)
            m.notes.push_back(std::string("layout: ") + key + " is '" + have + "', profile " +
                              pr.id() + " expects '" + want + "'");
    };
    cmp("archive.system", m.layout.system);
    cmp("archive.userdata", m.layout.userdata);
    cmp("archive.vendor", m.layout.vendor);
    cmp("archive.metadata", m.layout.metadata);
}

void analyse(Manifest &m, const fs::path &dir, const ProfileSet *profiles)
{
    m.layout = detect_layout(dir, m.notes);
    std::string vbp = read_optional(dir / "VerifiedBootParams.textproto");
    if (!vbp.empty()) {
        for (const auto &[k, v] : props::parse_verified_boot_params(vbp)) {
            const std::string prefix = "androidboot.vbmeta.";
            if (starts_with(k, prefix))
                m.vbmeta[k.substr(prefix.size())] = v;
            else
                m.notes.push_back("VerifiedBootParams: unexpected parameter " + k);
        }
    }
    std::string bp = read_optional(dir / "build.prop");
    for (const auto &[k, v] : props::parse_build_prop(bp))
        if (starts_with(k, "ro.build.") || starts_with(k, "ro.system.build.version.") ||
            starts_with(k, "ro.product.cpu.abilist") || k == "ro.zygote")
            m.build[k] = v;
    m.advanced_features = props::parse_advanced_features(read_optional(dir / "advancedFeatures.ini"));
    m.kernel_cmdline = xml::trim(read_optional(dir / "kernel_cmdline.txt"));

    if (m.abi.empty())
        throw Error("unknown ABI");
    Support s = classify(describe(m), profiles);
    m.profile = s.profile_id;
    m.tier = s.tier;
    m.support_reason = s.reason;
    if (profiles) {
        if (const Profile *pr = !s.profile_id.empty() ? profiles->by_id(s.profile_id)
                                                      : profiles->for_api(m.api_major, m.api_minor))
            compare_with_profile(m, *pr);
    }
}

void remove_all_quiet(const fs::path &p)
{
    std::error_code ec;
    fs::remove_all(p, ec);
}

// The opened source: a zip (central directory read) or a directory, and its
// source.properties.
struct Source {
    bool is_dir = false;
    std::unique_ptr<zip::Reader> zip;
    std::string prefix;   // "arm64-v8a/" in the zip
    fs::path dir;         // directory sources: the directory holding the files
    std::map<std::string, std::string> sp;
};

Source open_source(const fs::path &source)
{
    std::error_code ec;
    Source s;
    s.is_dir = fs::is_directory(source, ec);
    if (!s.is_dir) {
        s.zip = std::make_unique<zip::Reader>(source);
        s.prefix = common_prefix(s.zip->entries());
        if (const zip::Entry *e = s.zip->find(s.prefix + "source.properties"))
            s.sp = props::parse_properties(s.zip->read(*e));
    } else {
        s.dir = source;
        if (!fs::is_regular_file(s.dir / "source.properties", ec) &&
            fs::is_regular_file(s.dir / "arm64-v8a" / "source.properties", ec))
            s.dir /= "arm64-v8a";
        std::string text = read_optional(s.dir / "source.properties");
        if (!text.empty())
            s.sp = props::parse_properties(text);
    }
    return s;
}

// Package identity: the catalog entry (checked against source.properties
// when the archive has one), else source.properties.
void fill_identity(Manifest &m, const InstallRequest &req, const std::map<std::string, std::string> &sp)
{
    if (req.package) {
        const Package &p = *req.package;
        m.package_path = p.path;
        m.revision = p.revision;
        m.api_level = p.api.text;
        m.extension_level = p.extension_level;
        m.tag = p.tag_id();
        for (const auto &t : p.tags)
            m.tags.push_back(t.id);
        m.abi = p.abi;
        m.page_size = p.page_size();
        m.codename = p.codename;
        m.license_id = p.license_id;
        if (!sp.empty()) {
            auto it = sp.find("AndroidVersion.ApiLevel");
            if (it != sp.end() && ApiLevel::parse(it->second).major != p.api.major)
                throw Error("the archive is API " + it->second + ", the package is API " + p.api.text);
            it = sp.find("SystemImage.Abi");
            if (it != sp.end() && it->second != p.abi)
                throw Error("the archive is " + it->second + ", the package is " + p.abi);
            it = sp.find("Pkg.Revision");
            if (it != sp.end() && it->second != std::to_string(p.revision))
                m.notes.push_back("source.properties says revision " + it->second +
                                  ", the index says " + std::to_string(p.revision));
        }
    } else {
        if (sp.empty())
            throw Error("no source.properties in " + req.source.string() +
                        "; pass the package identity");
        fill_identity_from_properties(m, sp);
        m.notes.push_back("identity from source.properties (no catalog entry)");
    }
    finish_identity(m);
}

fs::path target_of(const fs::path &store, const Manifest &m)
{
    return store / (m.store_id + "-r" + std::to_string(m.revision));
}

InstallResult install_impl(const InstallRequest &req, const Progress &progress)
{
    std::error_code ec;
    if (!fs::exists(req.source, ec))
        throw Error(req.source.string() + " does not exist");
    const bool is_dir = fs::is_directory(req.source, ec);
    if (is_dir && !req.allow_unverified)
        throw Error(req.source.string() +
                    ": an unpacked directory cannot be verified against the index; "
                    "importing it needs allow_unverified");
    if (!is_dir && req.expected_sha1.empty() && !req.allow_unverified)
        throw Error(req.source.string() +
                    ": no expected SHA-1 (from the catalog entry or given); installing it "
                    "unverified needs allow_unverified");
    fs::create_directories(req.store, ec);
    if (ec)
        throw Error("cannot create the store " + req.store.string() + ": " + ec.message());

    Manifest m;
    m.license_sha1 = req.license_sha1;
    m.source_name = req.source.filename().string();
    m.source_kind = is_dir ? "directory" : "zip";

    // The archive is verified before anything in it is read.
    if (!is_dir) {
        m.source_size = fs::file_size(req.source);
        if (req.expected_size && m.source_size != req.expected_size)
            throw Error(req.source.string() + ": size " + std::to_string(m.source_size) +
                        ", the index says " + std::to_string(req.expected_size));
        m.source_sha1 = sha1_file(req.source, progress);
        if (!req.expected_sha1.empty()) {
            if (m.source_sha1 != req.expected_sha1)
                throw Error(req.source.string() + ": SHA-1 " + m.source_sha1 +
                            " does not match the index (" + req.expected_sha1 + ")");
            m.source_verified = true;
        }
    }
    Source src = open_source(req.source);
    m.source_properties = src.sp;
    fill_identity(m, req, src.sp);
    if (!m.source_verified)
        m.notes.push_back("not verified: no SHA-1 from the index was given");

    fs::path final_dir = target_of(req.store, m);
    fs::path staging = req.store / (".partial-" + m.store_id + "-r" + std::to_string(m.revision));
    if (fs::exists(final_dir, ec) && !req.replace)
        throw Error(final_dir.string() + " is already installed");
    remove_all_quiet(staging);
    fs::create_directories(staging, ec);
    if (ec)
        throw Error("cannot create " + staging.string() + ": " + ec.message());

    try {
        if (src.zip) {
            const zip::Reader &zr = *src.zip;
            const std::string &prefix = src.prefix;
            std::uint64_t total = 0;
            for (const auto &e : zr.entries())
                total += e.compressed_size;
            std::uint64_t done = 0;
            for (const auto &e : zr.entries()) {
                std::string rel = zip::safe_relative_path(std::string_view(e.name).substr(prefix.size()));
                if (rel.empty() && !e.is_dir())
                    throw Error("unsafe path in archive: " + e.name);
                if (e.is_dir() || rel.empty()) {
                    done += e.compressed_size;
                    continue;
                }
                std::uint32_t mode = e.external_attr >> 16;
                if ((mode & 0170000) == 0120000)
                    throw Error("symbolic link in archive: " + e.name);
                if (rel == kManifestName)
                    throw Error("the archive contains a " + std::string(kManifestName));
                fs::path out = staging / rel;
                fs::create_directories(out.parent_path());
                io::File f(out, io::File::Mode::Create);
                std::uint64_t pos = 0;
                zr.extract(
                    e,
                    [&](const unsigned char *d, std::size_t n) {
                        f.write_sparse_at(pos, d, n);
                        pos += n;
                    },
                    progress, "extract", done, total);
                f.truncate(pos);
                f.close();
                m.files.push_back({rel, e.size, e.crc32});
                done += e.compressed_size;
            }
        } else {
            std::vector<std::pair<fs::path, std::string>> list;
            std::uint64_t total = 0;
            for (auto it = fs::recursive_directory_iterator(src.dir); it != fs::recursive_directory_iterator(); ++it) {
                if (it->is_symlink() || !it->is_regular_file())
                    continue;
                std::string rel = fs::relative(it->path(), src.dir).generic_string();
                if (rel == kManifestName)
                    continue;
                list.emplace_back(it->path(), rel);
                total += it->file_size();
            }
            std::sort(list.begin(), list.end(),
                      [](const auto &a, const auto &b) { return a.second < b.second; });
            m.source_size = total;
            std::uint64_t done = 0;
            for (const auto &[path, rel] : list) {
                fs::path out = staging / rel;
                fs::create_directories(out.parent_path());
                std::uint64_t size = fs::file_size(path);
                std::uint32_t crc = io::copy_file_sparse(path, out, progress, "copy", done, total);
                m.files.push_back({rel, size, crc});
                done += size;
            }
        }
        std::sort(m.files.begin(), m.files.end(),
                  [](const FileRecord &a, const FileRecord &b) { return a.path < b.path; });
        analyse(m, staging, req.profiles);
        m.save(staging);
        if (fs::exists(final_dir, ec))
            fs::remove_all(final_dir);
        fs::rename(staging, final_dir);
    } catch (...) {
        remove_all_quiet(staging);
        throw;
    }
    return {final_dir, std::move(m)};
}

} // namespace

std::string sha1_file(const fs::path &file, const Progress &progress)
{
    return as_error([&] {
        io::File f(file, io::File::Mode::Read);
        std::uint64_t size = f.size();
        std::vector<unsigned char> buf(1 << 20);
        Sha1 h;
        for (std::uint64_t off = 0; off < size;) {
            std::size_t n = std::size_t(std::min<std::uint64_t>(buf.size(), size - off));
            f.read_at(off, buf.data(), n);
            h.update(buf.data(), n);
            off += n;
            report(progress, "verify", off, size);
        }
        return h.hex_digest();
    });
}

void verify_file(const fs::path &file, std::string_view sha1, std::uint64_t size,
                 const Progress &progress)
{
    std::error_code ec;
    std::uint64_t actual = fs::file_size(file, ec);
    if (ec)
        throw Error(file.string() + ": " + ec.message());
    if (size && actual != size)
        throw Error(file.string() + ": size " + std::to_string(actual) + ", expected " +
                    std::to_string(size));
    std::string got = sha1_file(file, progress);
    if (!sha1.empty() && got != sha1)
        throw Error(file.string() + ": SHA-1 " + got + ", expected " + std::string(sha1));
}

InstallResult install(const InstallRequest &req, const Progress &progress)
{
    return as_error([&] { return install_impl(req, progress); });
}

fs::path install_target(const InstallRequest &req)
{
    return as_error([&] {
        std::error_code ec;
        if (!fs::exists(req.source, ec))
            throw Error(req.source.string() + " does not exist");
        Manifest m;
        if (req.package) {
            fill_identity(m, req, {});
        } else {
            Source src = open_source(req.source);
            fill_identity(m, req, src.sp);
        }
        return target_of(req.store, m);
    });
}

Support classify(const Manifest &m, const ProfileSet *profiles)
{
    return as_error([&] { return classify(describe(m), profiles); });
}

} // namespace van::images
