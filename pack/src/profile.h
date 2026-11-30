// SPDX-License-Identifier: GPL-2.0-or-later
//
// A provisioning profile (embedded.mobileprovision): a CMS SignedData whose
// content is a property list (TN3125). The fields the renewal check uses; the
// CMS signature is not verified (iOS verified the profile at install).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "bytes.h"
#include "sha256.h"

namespace van::pack {

struct Profile {
    std::string name, uuid, app_id_name, team_name;
    std::vector<std::string> team_identifiers;
    std::string application_identifier;   // Entitlements.application-identifier
    std::int64_t creation = 0, expiration = 0;   // Unix seconds
    bool get_task_allow = false;
    std::vector<std::string> platforms;
    std::vector<Bytes> developer_certificates;   // DER
    std::vector<Digest> developer_certificate_sha256;

    bool has_certificate(const Digest &sha256) const;
};

// the content of a CMS SignedData (ContentInfo), primitive or segmented
bool cms_content(const std::uint8_t *data, std::size_t len, Bytes &content, std::string &error);
std::optional<Profile> parse_profile(const std::uint8_t *data, std::size_t len, std::string &error);

} // namespace van::pack
