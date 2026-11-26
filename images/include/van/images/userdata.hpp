// SPDX-License-Identifier: GPL-2.0-or-later
//
// An instance's userdata disk and its growth (images/README.md, "Growing the
// userdata disk"): the disk file grows while no run holds it, and the
// runtime grows the guest's filesystem at the next boot. The pending grow is
// recorded in <instance>/userdata-grow.json, which the runtime updates and
// removes; a copy-on-write clone of the disk from before the grow is kept
// until the filesystem grew.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#include "van/images/common.hpp"

namespace van::images {

inline constexpr const char *kUserdataImageName = "userdata.img";
inline constexpr const char *kUserdataGrowName = "userdata-grow.json";
inline constexpr const char *kUserdataBackupName = "userdata.img.before-grow";
inline constexpr int kUserdataGrowFormat = 1;
// The runtime's tries of one grow before it gives up (a new grow, or a
// retry, starts again)
inline constexpr int kUserdataGrowAttempts = 3;
// Space the volume keeps free beyond the growth
inline constexpr std::uint64_t kUserdataGrowMargin = 2ull << 30;
// Sizes are whole MiB
inline constexpr std::uint64_t kUserdataGrowUnit = 1ull << 20;
// The largest userdata disk
inline constexpr std::uint64_t kUserdataMaxBytes = 1ull << 40;

// The disk is in use: a run holds its lock (Android is running on it)
class Busy : public Error {
public:
    using Error::Error;
};

// The volume has too little free space
class NoSpace : public Error {
public:
    using Error::Error;
};

// A request the instance refuses (not larger, no disk, ...)
class Refused : public Error {
public:
    using Error::Error;
};

// The record of a pending grow (userdata-grow.json)
struct UserdataGrow {
    std::uint64_t from_bytes = 0;    // the disk's size before the first grow of the record
    std::uint64_t to_bytes = 0;      // the disk's size the filesystem grows to
    std::string backup;              // the clone's name in the instance; empty: none
    std::int64_t requested_at = 0;   // seconds since the epoch
    int attempts = 0;                // the runtime's tries so far
    std::uint64_t fs_bytes = 0;      // the filesystem's size after the last try; 0: not measured
    std::string error;               // the last try's failure

    bool failed() const { return attempts >= kUserdataGrowAttempts; }
};

struct UserdataState {
    bool exists = false;             // userdata.img exists (the first prepare makes it)
    std::uint64_t size = 0;          // its length
    std::uint64_t allocated = 0;     // its allocated bytes (the file is sparse)
    std::optional<UserdataGrow> grow;
    bool backup = false;             // the record's clone exists
    bool fixed = false;              // the image cannot grow it (whole-disk encryption)
    std::uint64_t available = 0;     // the volume's free bytes
    std::uint64_t max_size = 0;      // the largest size grow_userdata() accepts now
};

UserdataState userdata_state(const std::filesystem::path &instance);

// The pending grow; nullopt without one. A record that cannot be read
// throws.
std::optional<UserdataGrow> read_userdata_grow(const std::filesystem::path &instance);

struct GrowOptions {
    bool no_backup = false;          // go on where the file system cannot clone the disk
    std::uint64_t margin = kUserdataGrowMargin;
};

// Grows <instance>/userdata.img to new_size rounded up to a whole MiB and
// records the filesystem's grow for the runtime; returns the new size.
// Refused (Refused) when the disk does not exist, the size is not larger
// or over kUserdataMaxBytes, or the image encrypts the whole disk; Busy
// while a run holds the disk; NoSpace when the volume would keep less
// than the margin free. The first grow of a record clones the disk
// (clonefile, FICLONE) into kUserdataBackupName; where that is impossible
// it fails unless options.no_backup. A grow while one is pending keeps the
// record's from_bytes and clone, raises to_bytes and starts its tries
// anew.
std::uint64_t grow_userdata(const std::filesystem::path &instance, std::uint64_t new_size,
                            const GrowOptions &options = {});

// The record's tries start anew (attempts 0, no error); Busy while a run
// holds the disk, Refused without a record.
void retry_userdata_grow(const std::filesystem::path &instance);

// Drops the pending grow. restore: the clone replaces the disk (the data
// goes back to the time of the grow; Refused without a clone). Otherwise
// the disk shrinks back to the size the filesystem can have used (from_bytes
// before any try; after tries the measured filesystem size, at least
// from_bytes; unmeasured: unchanged) and the clone is deleted. No record:
// nothing. Busy while a run holds the disk.
void cancel_userdata_grow(const std::filesystem::path &instance, bool restore);

// Deletes the record and the clone (a data reset; prepare calls it).
void forget_userdata_grow(const std::filesystem::path &instance);

} // namespace van::images
