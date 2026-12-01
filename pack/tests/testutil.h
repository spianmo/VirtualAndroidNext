// SPDX-License-Identifier: GPL-2.0-or-later
//
// Synthetic inputs for pack/'s unit tests: certificates and profiles built
// with pack/'s own DER writer (their signatures are filler; nothing here is
// verified by pack/).
#pragma once

#include <string>
#include <vector>

#include "bytes.h"

namespace van::pack::test {

struct CertSpec {
    std::string common_name = "Apple Development: Probe Test (ABCDE12345)";
    std::string org_unit = "TESTTEAM01";
    std::string organization = "Probe Test";
    std::string user_id = "TESTUID001";
    Bytes issuer;              // the issuer Name's DER; empty: Apple WWDR G3's subject
    std::int64_t not_before = 1767225600;   // 2026-01-01
    std::int64_t not_after = 1798761600;    // 2027-01-01
    Bytes rsa_modulus;         // empty: 256 bytes of filler with the top bit set
    std::uint64_t serial = 0x1234567890abcdefull;
    bool rsa = true;           // false: an EC key (id-ecPublicKey)
};

Bytes make_certificate(const CertSpec &spec);
// a CMS SignedData of `content` (eContent present), its signer filler
Bytes make_signed_content(const Bytes &content, bool indefinite_and_segmented);
std::string make_profile_plist(const std::string &team, const std::string &expiration_iso,
                               const std::vector<Bytes> &certificates);
Bytes from_hex(const std::string &hex);

} // namespace van::pack::test
