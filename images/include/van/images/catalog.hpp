// SPDX-License-Identifier: GPL-2.0-or-later
//
// Catalog of Google's SDK system-image repository: the site list
// (addons_list-N.xml) and the system-image indexes (sys-img2-N.xml, schema
// versions 1 to 5), selection of images and the default image.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "van/images/common.hpp"

namespace van::images {

class ProfileSet;

inline constexpr std::string_view kGoogleRepositoryBase =
    "https://dl.google.com/android/repository/";
inline constexpr std::string_view kDefaultPackagePath =
    "system-images;android-37.0;default;arm64-v8a";
// Newest first: the catalog tries them in order.
inline constexpr std::string_view kSiteLists[] = {
    "addons_list-7.xml", "addons_list-6.xml", "addons_list-5.xml",
    "addons_list-4.xml", "addons_list-3.xml"};

// An API level as published: "28", "37.0", "36.1", "36x" (extension image).
struct ApiLevel {
    std::string text;          // as in the index
    int major = 0;
    int minor = 0;
    bool extension_suffix = false;   // trailing 'x'

    static ApiLevel parse(std::string_view s);   // throws Error when malformed
    std::string canonical() const;               // "37.0" -> "37.0", "28" -> "28"
    bool operator==(const ApiLevel &o) const { return major == o.major && minor == o.minor; }
};
int compare(const ApiLevel &a, const ApiLevel &b);   // by (major, minor)

// "17" for 37.x, "12L" for 32, "5.0" for 21; empty when unknown.
std::string android_release_name(int api_major);

struct Site {
    std::string display_name;
    std::string url;   // absolute
};

// Parses an addons_list-N.xml; only system-image sites are returned. URLs
// are resolved against list_url's directory.
std::vector<Site> parse_site_list(std::string_view xml, std::string_view list_url);

struct Archive {
    std::string host_os;   // "", "linux", "macosx", "windows"
    std::uint64_t size = 0;
    std::string sha1;      // lower-case hex
    std::string url;       // absolute
};

struct Tag {
    std::string id;
    std::string display;
};

struct Package {
    std::string site;        // index directory relative to the base, e.g. "sys-img/android"
    std::string index_url;
    int schema = 0;          // sys-img2 schema version of the index (1..5)

    std::string path;        // "system-images;android-37.0;default;arm64-v8a"
    std::string platform;    // "android-37.0"
    std::string path_tag;    // "default", "google_apis_ps16k", ...
    std::string abi;

    ApiLevel api;
    int extension_level = 0;
    bool base_extension = true;
    std::string codename;          // non-empty for previews
    std::string canary_number;
    std::string beta_api_level;
    int beta_number = 0;
    std::vector<Tag> tags;
    std::string vendor_id;
    std::string vendor_display;
    std::vector<std::string> abis;
    std::vector<std::string> translated_abis;

    int revision = 0;
    std::string display_name;
    std::string license_id;
    std::string channel_ref;       // "channel-0"
    int channel = 0;               // 0 stable, 1 beta, 2 dev, 3 canary
    std::string emulator_min;      // "37.2.11"
    std::vector<Archive> archives;

    bool has_tag(std::string_view id) const;
    std::uint32_t page_size() const;   // 16384 with tag page_size_16kb, else 4096
    bool is_preview() const;           // codename, canary, beta, preview licence or non-stable channel
    std::string tag_id() const;        // primary tag: the first tag that is not page_size_16kb
    std::string store_id() const;      // "android-37.0_default_arm64-v8a"
    const Archive *archive() const;    // preferred archive (no host-os first)
};

// A remotePackage of an index that cannot be used: no type details, a
// malformed API level, or no complete archive with a well-formed SHA-1.
struct SkippedPackage {
    std::string path;
    int revision = 0;
    std::string index_url;
    std::string reason;
};

struct Filter {
    std::string abi = "arm64-v8a";       // empty: any
    std::uint32_t page_size = 4096;      // 0: any
    bool include_previews = false;
    int max_channel = 3;                 // highest channel index allowed
    std::vector<std::string> tags;       // any of these tag ids; empty: any
    std::string api;                     // "37.0" exact, "37" any minor of 37; empty: any
    bool latest_only = true;             // newest revision per path
};

struct Support {
    int tier = 0;                 // 1..3 supported, 0 unsupported
    std::string profile_id;       // empty when unsupported
    std::string reason;           // human-readable
};

class Catalog {
public:
    // Adds one sys-img2-N.xml. index_url is the URL the file was fetched from
    // (its directory resolves relative archive URLs). Later indexes may add
    // revisions of known paths; duplicates (same path and revision) are
    // ignored. A package that cannot be used is skipped and listed in
    // skipped(); a file that is not a system-image index throws Error and
    // leaves the catalog unchanged.
    void add_index(std::string_view xml, std::string_view index_url);

    // Rewrites archive URLs that start with `from` (default: Google's base) to
    // start with `to`. A mirror has the repository's layout.
    void substitute_base(std::string_view to, std::string_view from = kGoogleRepositoryBase);

    const std::vector<Package> &packages() const { return packages_; }
    const std::vector<SkippedPackage> &skipped() const { return skipped_; }
    std::vector<const Package *> select(const Filter &f) const;
    const Package *find(std::string_view path, int revision = 0) const;   // 0: newest

    // The newest stable 4 KiB default-tag arm64-v8a image of API 37.0
    // (Android 17), else the newest supported stable 4 KiB arm64 image,
    // preferring the default tag; nullptr when there is none.
    const Package *default_package(const ProfileSet *profiles = nullptr) const;

    const std::string *license_text(std::string_view id) const;
    const std::map<std::string, std::string> &licenses() const { return licenses_; }

private:
    std::vector<Package> packages_;
    std::vector<SkippedPackage> skipped_;
    std::map<std::string, std::string> licenses_;
};

Support classify(const Package &p, const ProfileSet *profiles);

// Licence handling rules (README): previews are hidden by default; these
// licences restrict where the ARM code may run and need a warning.
bool license_needs_warning(std::string_view license_id);
std::string license_warning(std::string_view license_id);

} // namespace van::images
