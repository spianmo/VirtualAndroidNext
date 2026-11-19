// SPDX-License-Identifier: GPL-2.0-or-later
//
// The image store (images/README.md, "Image store"): the installed images,
// the accepted licences (licenses.json) and the staging directories that an
// interrupted install leaves behind.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "van/images/install.hpp"

namespace van::images {

inline constexpr const char *kLicensesName = "licenses.json";

struct InstalledImage {
    std::filesystem::path dir;
    Manifest manifest;
};

// Installed images: the store's subdirectories that hold a manifest.json,
// newest API level first, then by store id and revision. A directory whose
// manifest cannot be read is left out and described in `problems`.
std::vector<InstalledImage> list_installed(const std::filesystem::path &store,
                                           std::vector<std::string> *problems = nullptr);

// Removes one installed image. `dir` must be a direct subdirectory of the
// store that holds a manifest.json.
void remove_installed(const std::filesystem::path &store, const std::filesystem::path &dir);

// Removes the ".partial-*" staging directories of installs that did not
// finish (killed process); returns how many. Call it while no install into
// this store runs.
std::size_t clean_partials(const std::filesystem::path &store);

struct LicenseAcceptance {
    std::string id;
    std::string text_sha1;      // SHA-1 of the accepted text
    std::int64_t accepted_at = 0;   // seconds since the epoch
};

// Records that the user accepted licence `id` with the text whose SHA-1 is
// `text_sha1` (licenses.json in the store; replaces an earlier acceptance).
void record_license(const std::filesystem::path &store, std::string_view id,
                    std::string_view text_sha1);
std::optional<LicenseAcceptance> license_acceptance(const std::filesystem::path &store,
                                                    std::string_view id);
// True when `id` was accepted with exactly this text; a changed text must be
// shown and accepted again.
bool license_accepted(const std::filesystem::path &store, std::string_view id,
                      std::string_view text_sha1);

} // namespace van::images
