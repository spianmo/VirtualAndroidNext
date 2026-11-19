// SPDX-License-Identifier: GPL-2.0-or-later
//
// Image store: installed images, licences.json, staging directories.
#include "van/images/store.hpp"

#include <algorithm>
#include <ctime>

#include "errors.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "van/images/catalog.hpp"

namespace van::images {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kPartialPrefix = ".partial-";

bool is_hex40(std::string_view s)
{
    return s.size() == 40 && s.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

json::Value read_licenses(const fs::path &file)
{
    std::error_code ec;
    if (!fs::is_regular_file(file, ec))
        return json::Value::object();
    json::Value root = json::parse(io::read_file(file, 4 << 20));
    if (!root.is_object())
        throw Error(file.string() + " is not a JSON object");
    return root;
}

} // namespace

std::vector<InstalledImage> list_installed(const fs::path &store, std::vector<std::string> *problems)
{
    return as_error([&] {
        std::vector<InstalledImage> out;
        std::error_code ec;
        if (!fs::is_directory(store, ec))
            return out;
        for (const auto &e : fs::directory_iterator(store)) {
            std::string name = e.path().filename().string();
            if (!e.is_directory() || name.rfind(kPartialPrefix, 0) == 0)
                continue;
            if (!fs::is_regular_file(e.path() / kManifestName, ec))
                continue;
            try {
                out.push_back({e.path(), Manifest::load(e.path())});
            } catch (const std::exception &x) {
                if (problems)
                    problems->push_back(e.path().string() + ": " + x.what());
            }
        }
        std::sort(out.begin(), out.end(), [](const InstalledImage &a, const InstalledImage &b) {
            if (a.manifest.api_major != b.manifest.api_major)
                return a.manifest.api_major > b.manifest.api_major;
            if (a.manifest.api_minor != b.manifest.api_minor)
                return a.manifest.api_minor > b.manifest.api_minor;
            if (a.manifest.store_id != b.manifest.store_id)
                return a.manifest.store_id < b.manifest.store_id;
            return a.manifest.revision > b.manifest.revision;
        });
        return out;
    });
}

void remove_installed(const fs::path &store, const fs::path &dir)
{
    as_error([&] {
        fs::path s = fs::weakly_canonical(store);
        fs::path d = fs::weakly_canonical(dir);
        if (d.parent_path() != s || d.filename().empty())
            throw Error(dir.string() + " is not an image directory of the store " + store.string());
        std::error_code ec;
        if (!fs::is_regular_file(d / kManifestName, ec))
            throw Error(dir.string() + " is not an installed image (no " + kManifestName + ")");
        // The manifest goes first: a half-removed directory no longer counts
        // as installed.
        fs::remove(d / kManifestName);
        fs::remove_all(d);
    });
}

std::size_t clean_partials(const fs::path &store)
{
    return as_error([&] {
        std::size_t n = 0;
        std::error_code ec;
        if (!fs::is_directory(store, ec))
            return n;
        std::vector<fs::path> partials;
        for (const auto &e : fs::directory_iterator(store))
            if (e.path().filename().string().rfind(kPartialPrefix, 0) == 0)
                partials.push_back(e.path());
        for (const auto &p : partials) {
            fs::remove_all(p);
            n++;
        }
        return n;
    });
}

void record_license(const fs::path &store, std::string_view id, std::string_view text_sha1)
{
    as_error([&] {
        if (id.empty())
            throw Error("no licence id");
        if (!is_hex40(text_sha1))
            throw Error("licence text SHA-1 must be 40 lower-case hex digits");
        fs::create_directories(store);
        fs::path file = store / kLicensesName;
        json::Value root = read_licenses(file);
        json::Value entry = json::Value::object();
        entry.set("text_sha1", std::string(text_sha1));
        entry.set("accepted_at", std::int64_t(std::time(nullptr)));
        root.set(std::string(id), std::move(entry));
        io::write_file_atomic(file, root.dump(2));
    });
}

std::optional<LicenseAcceptance> license_acceptance(const fs::path &store, std::string_view id)
{
    return as_error([&]() -> std::optional<LicenseAcceptance> {
        json::Value root = read_licenses(store / kLicensesName);
        const json::Value *e = root.find(id);
        if (!e || !e->is_object())
            return std::nullopt;
        LicenseAcceptance a;
        a.id = std::string(id);
        a.text_sha1 = e->get_string("text_sha1");
        a.accepted_at = e->get_int("accepted_at");
        return a;
    });
}

bool license_accepted(const fs::path &store, std::string_view id, std::string_view text_sha1)
{
    auto a = license_acceptance(store, id);
    return a && !text_sha1.empty() && a->text_sha1 == text_sha1;
}

} // namespace van::images
