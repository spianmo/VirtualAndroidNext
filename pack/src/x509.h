// SPDX-License-Identifier: GPL-2.0-or-later
//
// The fields of an X.509 certificate (RFC 5280 section 4.1) the signer and the
// renewal check need: names, validity, serial number, the RSA key's size and
// the certificate's SHA-256. Nothing is verified here.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "bytes.h"
#include "sha256.h"

namespace van::pack {

struct Name {
    Bytes der;                  // the Name's whole encoding
    std::string common_name;    // CN (2.5.4.3)
    std::string org_unit;       // OU (2.5.4.11): Apple's code-signing certificates' Team ID
    std::string organization;   // O (2.5.4.10)
    std::string user_id;        // UID (0.9.2342.19200300.100.1.1)
    std::string country;        // C (2.5.4.6)
};

struct Certificate {
    Bytes der;
    Digest sha256{};
    Bytes serial;               // the serialNumber INTEGER's encoding
    Name issuer, subject;
    std::int64_t not_before = 0, not_after = 0;   // Unix seconds
    std::string key_algorithm;  // OID, e.g. 1.2.840.113549.1.1.1 (rsaEncryption)
    std::size_t rsa_modulus_bytes = 0;   // 0 when the key is not RSA
    bool is_ca = false;          // basicConstraints cA
};

constexpr const char *OID_RSA_ENCRYPTION = "1.2.840.113549.1.1.1";

std::optional<Certificate> parse_certificate(const std::uint8_t *der, std::size_t len, std::string &error);
inline std::optional<Certificate> parse_certificate(const Bytes &der, std::string &error)
{
    return parse_certificate(der.data(), der.size(), error);
}

} // namespace van::pack
