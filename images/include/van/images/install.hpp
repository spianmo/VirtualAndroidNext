// SPDX-License-Identifier: GPL-2.0-or-later
//
// Installer: verifies an archive by SHA-1, unpacks it (or imports an already
// unpacked SDK directory) into the image store and writes manifest.json.
// Every archive is verified against the SHA-1 of its index entry; installing
// anything unverified (a zip without an expected SHA-1, or a directory) needs
// InstallRequest::allow_unverified, which developer tools set, never the app.
//
// Store layout: <store>/<store-id>-r<revision>/ holds the image files as they
// are in the archive (top-level "arm64-v8a/" removed) plus manifest.json.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "van/images/catalog.hpp"
#include "van/images/common.hpp"

namespace van::images {

class ProfileSet;

inline constexpr int kManifestFormat = 1;
inline constexpr const char *kManifestName = "manifest.json";

struct FileRecord {
    std::string path;          // relative, '/' separated
    std::uint64_t size = 0;
    std::uint32_t crc32 = 0;   // CRC-32 of the content (checked against the zip)
};

// What the archive looks like; detected from the files, compared with the
// profile's [archive] section.
struct Layout {
    std::string system;     // "gpt-super", "gpt-system", "bare-ext4", "unknown"
    std::vector<std::string> system_partitions;   // GPT names of system.img
    std::string userdata;   // "empty_data_disk", "seed" (userdata.img), "none"
    std::string vendor;     // "image" (vendor.img), "none"
    std::string metadata;   // "gpt-metadata", "raw" (encryptionkey.img), "none"
    std::string kernel;     // file name of the stock kernel ("kernel-ranchu")
};

struct Manifest {
    int format = kManifestFormat;
    // Identity: from the catalog when known, else from source.properties.
    std::string package_path;
    std::string store_id;
    int revision = 0;
    std::string api_level;        // as published ("37.0")
    int api_major = 0;
    int api_minor = 0;
    int extension_level = 0;
    std::string tag;              // primary tag id
    std::vector<std::string> tags;
    std::string abi;
    std::uint32_t page_size = 4096;
    std::string codename;
    bool preview = false;
    std::string android;          // release name ("17")
    std::string license_id;
    std::string license_sha1;     // SHA-1 of the licence text the user accepted
    // Source archive.
    std::string source_kind;      // "zip" or "directory"
    std::string source_name;      // file or directory name (no path)
    std::uint64_t source_size = 0;
    std::string source_sha1;      // empty for directories
    bool source_verified = false; // SHA-1 matched the expected value
    // Contents.
    std::string profile;          // profile id, empty when unsupported
    int tier = 0;
    std::string support_reason;
    Layout layout;
    std::vector<FileRecord> files;
    std::map<std::string, std::string> vbmeta;        // size, hash_alg, digest
    std::map<std::string, std::string> build;         // selected build.prop keys
    std::map<std::string, std::string> source_properties;
    std::vector<std::string> advanced_features;       // flags that are "on"
    std::string kernel_cmdline;                       // kernel_cmdline.txt
    std::vector<std::string> notes;                   // layout differences, warnings

    std::string to_json() const;
    static Manifest from_json(std::string_view text);
    static Manifest load(const std::filesystem::path &dir);   // dir/manifest.json
    void save(const std::filesystem::path &dir) const;
    const FileRecord *file(std::string_view path) const;
};

struct InstallRequest {
    std::filesystem::path source;          // zip file or unpacked image directory
    std::filesystem::path store;
    std::optional<Package> package;        // catalog identity, preferred
    std::string expected_sha1;             // required for a zip unless allow_unverified
    std::uint64_t expected_size = 0;       // checked when non-zero (zip only)
    std::string license_sha1;              // recorded in the manifest
    const ProfileSet *profiles = nullptr;  // support classification recorded in the manifest
    bool allow_unverified = false;         // install a zip without expected_sha1, or a directory
    bool replace = false;                  // replace an existing installation
};

struct InstallResult {
    std::filesystem::path dir;
    Manifest manifest;
};

InstallResult install(const InstallRequest &req, const Progress &progress = {});

// The directory install(req) creates, <store>/<store-id>-r<revision>. Reads
// only the identity (the catalog entry, else the source's source.properties)
// and verifies nothing.
std::filesystem::path install_target(const InstallRequest &req);

// Support of an installed image under `profiles`. prepare() uses this, not
// the classification stored in the manifest at install time.
Support classify(const Manifest &m, const ProfileSet *profiles);

// SHA-1 of a whole file, with progress.
std::string sha1_file(const std::filesystem::path &file, const Progress &progress = {});

// Throws Error when the file's size or SHA-1 differs.
void verify_file(const std::filesystem::path &file, std::string_view sha1,
                 std::uint64_t size, const Progress &progress = {});

} // namespace van::images
