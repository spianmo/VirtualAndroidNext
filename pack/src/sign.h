// SPDX-License-Identifier: GPL-2.0-or-later
//
// The code signature of a thin arm64 Mach-O image, as Apple's codesign writes
// it for a dylib (TN3126, TN3161; the layout checked byte for byte against
// codesign's output):
//
//   SuperBlob 0xfade0cc0
//     slot 0x0     CodeDirectory 0xfade0c02, version 0x20400, SHA-256,
//                  16 KiB pages (codesign's for arm64), special slots -1
//                  (Info.plist: none) and -2 (the requirements), the
//                  identifier, the team, the executable segment
//     slot 0x2     Requirements 0xfade0c01: none (ad hoc) or the designated
//                  requirement Xcode's signature has for Apple's chain
//     slot 0x10000 BlobWrapper 0xfade0b01: empty (ad hoc) or CMS SignedData
//                  over the CodeDirectory (detached; signed attributes:
//                  content type, signing time, message digest, Apple's
//                  CDHashes 1.2.840.113635.100.9.1 and .2), the chain
//                  (leaf, Apple WWDR intermediate, Apple Root CA)
//
// The private key never reaches this code: an RSA PKCS#1 v1.5 SHA-256
// signature comes from the caller's callback.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "bytes.h"
#include "sha256.h"
#include "x509.h"

namespace van::pack::sign {

constexpr std::uint32_t MAGIC_SUPERBLOB = 0xfade0cc0;
constexpr std::uint32_t MAGIC_CODEDIRECTORY = 0xfade0c02;
constexpr std::uint32_t MAGIC_REQUIREMENTS = 0xfade0c01;
constexpr std::uint32_t MAGIC_REQUIREMENT = 0xfade0c00;
constexpr std::uint32_t MAGIC_BLOBWRAPPER = 0xfade0b01;
constexpr std::uint32_t SLOT_CODEDIRECTORY = 0, SLOT_REQUIREMENTS = 2, SLOT_SIGNATURE = 0x10000;
constexpr std::uint32_t CD_VERSION = 0x20400;
constexpr std::uint32_t CD_FLAG_ADHOC = 0x2;
constexpr std::uint8_t HASH_SHA256 = 2;

// sign `message` (the DER of the signed attributes), whose SHA-256 is
// `digest`, with RSASSA-PKCS1-v1_5 SHA-256; false and `error` on failure
using SignFunction =
    std::function<bool(const Bytes &message, const Digest &digest, Bytes &signature, std::string &error)>;

struct Identity {
    Bytes certificate;             // the leaf, DER
    std::vector<Bytes> chain;      // empty: Apple's intermediate and root by the leaf's issuer
    SignFunction sign;
};

struct Options {
    std::string identifier;        // required
    std::string team_id;           // empty: the leaf's subject OU (an identity's signature)
    std::int64_t signing_time = 0; // Unix seconds
    unsigned page_shift = 0;       // 0: 14, 16 KiB pages (codesign's choice for arm64)
    std::uint64_t exec_seg_flags = 0;
    std::size_t reserve = 0;       // the signature's space; 0: what it needs
};

// Signs `image` (MH_DYLIB or MH_BUNDLE) in place: adds LC_CODE_SIGNATURE when
// it has none (there must be 16 bytes free after the load commands), puts the
// signature at the end of __LINKEDIT (16-byte aligned), sets __LINKEDIT's
// sizes. identity null: ad hoc. An identity without a chain of the caller's
// needs a leaf whose issuer is a bundled Apple CA (apple_chain), else fails.
bool sign_macho(Bytes &image, const Options &options, const Identity *identity, std::string &error);

// ---- pieces (the signer's and the tests') ---------------------------------------------

struct CodeDirectoryParams {
    std::string identifier, team_id;
    std::uint32_t flags = 0;
    std::uint64_t code_limit = 0;
    unsigned page_shift = 12;
    std::uint64_t exec_seg_base = 0, exec_seg_limit = 0, exec_seg_flags = 0;
    Digest requirements_hash{};    // special slot -2
};

Bytes code_directory(const std::uint8_t *image, const CodeDirectoryParams &p);
Bytes empty_requirements();
// designated => identifier "<id>" and anchor apple generic and
//   certificate leaf[subject.CN] = "<cn>" and
//   certificate 1[field.1.2.840.113635.100.6.2.1] /* exists */
Bytes apple_designated_requirement(const std::string &identifier, const std::string &leaf_common_name);
// the cdhashes property list of attribute 1.2.840.113635.100.9.1
std::string cdhashes_plist(const std::vector<Bytes> &truncated_cdhashes);
// the leaf's issuers among the bundled Apple certificates (intermediate,
// root), matched by name (issuer and subject DER; no signature is verified);
// empty when the leaf's issuer is none of them
std::vector<Bytes> apple_chain(const Certificate &leaf);

struct CmsInput {
    Bytes code_directory;
    Certificate leaf;
    std::vector<Bytes> chain;
    std::int64_t signing_time = 0;
};
// the CMS SignedData; `sign` null: a placeholder signature of the key's size
// (for the signature's size)
bool cms_signed_data(const CmsInput &in, const SignFunction *sign, Bytes &out, std::string &error);
// the DER of the signed attributes (what the signature covers)
Bytes cms_signed_attributes(const Bytes &code_directory, std::int64_t signing_time);

// ---- reading -------------------------------------------------------------------------

struct Signature {
    Bytes code_directory, requirements, cms;     // cms empty: ad hoc
    std::uint32_t cd_version = 0, flags = 0, hash_type = 0, page_shift = 0;
    std::uint32_t special_slots = 0, code_slots = 0, code_limit = 0;
    std::uint64_t exec_seg_base = 0, exec_seg_limit = 0, exec_seg_flags = 0;
    std::string identifier, team_id;
    Digest cdhash{};                              // SHA-256 of the CodeDirectory
};

bool read_signature(const Bytes &image, Signature &out, std::string &error);
// the CodeDirectory's hashes against the image's pages and special slot -2
bool verify_hashes(const Bytes &image, const Signature &sig, std::string &error);

} // namespace van::pack::sign
