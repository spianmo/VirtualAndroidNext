// SPDX-License-Identifier: GPL-2.0-or-later
//
// Making, signing and loading native-code packs (README.md, Native code):
// units from a page's bytes (van_codegen), the pack's dylib (pack/), its
// signature with the host's identity (or ad hoc), and a pack loaded with
// dlopen and checked (every page of its code read once while a marker says
// so, every unit checked) before its units are registered.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "van/engine.h"
#include "van/pack.h"

struct van_codegen_unit;

namespace van::runtime::native {

// The signing identity: the host's (van_vm_host version 9) or a test's
class Identity {
public:
    virtual ~Identity() = default;
    // the leaf certificate (DER); false: there is none now
    virtual bool certificate(std::vector<uint8_t>* der) = 0;
    // RSASSA-PKCS1-v1_5 SHA-256 of message (digest: its SHA-256) into *signature
    virtual bool sign(const uint8_t* message, size_t len, const uint8_t digest[32], std::vector<uint8_t>* signature) = 0;
};

// What a certificate says (van_pack_certificate_*)
struct CertificateFacts {
    bool valid = false;
    std::array<uint8_t, 32> sha256{};
    int64_t not_before = 0, not_after = 0;
    uint32_t rsa_bits = 0;
    bool apple_chain = false;
};
CertificateFacts certificate_facts(const std::vector<uint8_t>& der);

// The generator's identity: the units' ABI version, van_codegen_version()
// (the emitted code's version) and the build of the
// image holding van_codegen (its LC_UUID; on Linux its GNU build id, else a
// hash of its executable segments' file bytes), so
// packs of another build of the generator are made again
const std::string& generator_identity();

// The header a pack of this engine, map and image must have
van_pack_native_info expected_info(uint32_t map, const std::string& fingerprint);

// The platform packs are made for: VAN_PACK_PLATFORM_IOS or _MACOS; 0 where
// this build cannot load a pack (Linux, the iOS Simulator)
uint32_t pack_platform();

// A unit made from a page's bytes
struct Generated {
    van_codegen_unit* unit = nullptr;
    uint64_t index = 0;
    std::array<uint8_t, 16> digest{};
    uint32_t covered = 0;   // words
};
// nullptr-unit and err (VAN_CODEGEN_E_*) when the generator made nothing
Generated generate_unit(const uint8_t page[4096], const std::vector<uint16_t>& hints, uint32_t map, int* err);
void free_units(std::vector<Generated>& units);

// What a unit adds to its pack's file at most (its code, its entry table,
// record, links, exits and relocations, and the code signature's hashes of them), and a
// pack's fixed part at most (the Mach-O header and load commands, under
// 16 KiB of padding of __TEXT, the 512-byte header, __LINKEDIT's tables and
// the signature's other blobs with a CMS of the leaf and Apple's chain:
// about 24 KiB): a batch is held to the budget with them, so a pack never
// outgrows it
uint64_t pack_unit_bytes(const Generated& g);
constexpr uint64_t kPackFixedBytes = uint64_t(32) << 10;

// The signed pack of the units: info's header (its certificate set from the
// identity's), signed with identity (nullptr: ad hoc)
bool make_pack(const std::vector<Generated>& units, van_pack_native_info info, const std::string& key,
               Identity* identity, int64_t now, std::vector<uint8_t>* out, uint64_t* header_offset,
               std::string* error);
// The same of units read from loaded packs (a compaction); the code goes in
// the order given, hottest first
bool make_pack(const std::vector<van_pack_unit>& units, van_pack_native_info info, const std::string& key,
               Identity* identity, int64_t now, std::vector<uint8_t>* out, uint64_t* header_offset,
               std::string* error);
// A pack file signed again (its header's certificate rewritten first)
bool sign_again(std::vector<uint8_t>* file, const std::string& key, uint64_t sequence, Identity* identity,
                int64_t now, std::array<uint8_t, 32>* certificate, std::string* error);

// A loaded pack: its handle (never closed while an engine may run its code),
// its header and its units as the engine registers them
struct Loaded {
    std::string name;
    void* handle = nullptr;
    van_pack_native_info info{};
    std::vector<van_unit> units;
    std::vector<van_pack_unit> views;   // the same units as pack/ reads them
    uint64_t registration = 0;          // the engine's handle (0: not registered)
};

// dlopen and check: false with *error; *refused when the system refused the
// file (its signature), not the pack's contents
bool load_pack(const std::string& path, const van_pack_native_info& expect, Loaded* out, bool* refused,
               std::string* error);
void close_pack(Loaded* pack);

}  // namespace van::runtime::native
