// SPDX-License-Identifier: GPL-2.0-or-later
//
// The dex metadata (.dm) of an APK's baseline profile (runtime/README.md,
// The guest's files: baseline profiles). An APK built by the Android
// Gradle plugin carries its startup code's profile as
// assets/dexopt/baseline.prof in ART's profile format 010 (Android 9's),
// which androidx's ProfileInstaller rewrites on the device for the device's
// ART at the app's first start. The host does that rewrite before the
// install instead: the profile, checked against the APK's own classes*.dex
// (the zip entry's CRC-32 is ART's location checksum, the dex header gives
// the type and method ids), written in the version the guest's ART reads
// (010 on API 28-30, 015 from API 31; ART accepts no other), as the one
// entry "primary.prof" of a zip that goes into the install session beside
// the APK as base.dm. The package manager then makes it the package's
// reference profile and the install's dexopt compiles with speed-profile.
// The format's layouts: AOSP art/libprofile/profile/profile_compilation_info.cc
// (015) and androidx profileinstaller's ProfileTranscoder.java (010).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace van::runtime::android::profile {

// ---- zip archives (an APK, a .dm) ----

struct ZipEntry {
    std::string name;
    uint16_t method = 0;  // 0 stored, 8 deflated
    uint32_t crc = 0;
    uint64_t compressed = 0;
    uint64_t size = 0;
    uint64_t header = 0;  // its local header's offset
};

// len bytes at offset of the archive; false when it cannot read them all
using Reader = std::function<bool(uint64_t offset, void* buf, size_t len)>;

// The archive's central directory (ZIP64 records too); false with the
// reason for a file that is no zip archive or whose records point outside it
bool zip_directory(const Reader& read, uint64_t file_size, std::vector<ZipEntry>* out, std::string* why);
// The first `limit` bytes of an entry's data (all of it when it is shorter),
// stored or deflated; false for another method or a damaged entry
bool zip_read(const Reader& read, uint64_t file_size, const ZipEntry& entry, size_t limit, std::string* out,
              std::string* why);
// A zip archive of one stored entry
std::string zip_one(std::string_view name, std::string_view data);
// zlib's CRC-32
uint32_t crc32(std::string_view data);

// ---- ART profiles ----

// The profile of one dex file: its checksum (the APK entry's CRC-32), its
// type and method ids, its classes, and per method its flags
struct DexProfile {
    std::string key;  // the profile key ("classes.dex", "base.apk!classes2.dex")
    uint32_t checksum = 0;
    uint32_t type_ids = 0;    // 0 in a 010 profile: it does not store them
    uint32_t method_ids = 0;
    std::vector<uint16_t> classes;  // type indexes, ascending
    // per method index (method_ids of them): kHot | kStartup | kPostStartup
    std::vector<uint8_t> flags;
};

inline constexpr uint8_t kHot = 1;
inline constexpr uint8_t kStartup = 2;
inline constexpr uint8_t kPostStartup = 4;

struct Profile {
    std::vector<DexProfile> dexes;
};

// The profile versions of ART's format ("pro\0" then "010\0" or "015\0")
inline constexpr int kVersionP = 10;
inline constexpr int kVersionS = 15;

// The version a guest of an API level reads: 010 on 28-30, 015 from 31;
// 0 before 28, which has no dex metadata
int version_for_api(int api);
// A profile of version 010 (an APK's baseline.prof); false with the reason
// (another version, a damaged one, inline caches with types)
bool parse(std::string_view bytes, Profile* out, std::string* why);
// The profile in version 010 or 015 (015 needs each dex's type ids); the
// keys as given
std::string write(const Profile& profile, int version);

// ---- an APK's dex metadata ----

inline constexpr const char* kBaselineEntry = "assets/dexopt/baseline.prof";
inline constexpr const char* kDmEntry = "primary.prof";

struct DexMetadata {
    std::string dm;      // the .dm's bytes; empty when the APK gets none
    std::string reason;  // why it gets none
    int version = 0;     // the profile's version in it
    unsigned dexes = 0;  // dex files the profile has data of
    unsigned classes = 0;
    unsigned hot = 0;
    unsigned startup = 0;
    unsigned post_startup = 0;
};

// The .dm of the APK (read through `read`, size bytes) for a guest of API
// level `api`: its baseline profile checked against its dex files, each
// profile dex matched by checksum and method ids (as ART's profman
// matches them) and its classes and methods within the dex's ids, the
// keys ART gives an installed APK's dex files (base.apk, then
// base.apk!classesN.dex); none (reason set) for an APK without a profile,
// one that matches none of its code, an unreadable one, or an API level
// without dex metadata
DexMetadata make_dm(const Reader& read, uint64_t size, int api);

}  // namespace van::runtime::android::profile
