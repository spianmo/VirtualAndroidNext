// SPDX-License-Identifier: GPL-2.0-or-later
//
// An instance's userdata disk and its growth (images/README.md, "Growing the
// userdata disk"): the disk file grows while no run holds it, and the
// runtime grows the guest's filesystem at the next boot. The pending grow is
// recorded in <instance>/userdata-grow.json, which the runtime updates and
// removes; a copy-on-write clone of the disk from before the grow is kept
// until the filesystem grew. Grow, retry and cancel hold the instance's lock
// (snapshot.hpp) while they work and first complete a snapshot restore a
// crash interrupted; snapshots refuse while a grow is pending.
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

// The disk is in use: a run holds its lock (Android is running on it), or
// another holder has the instance's lock (a start, prepare, a snapshot
// operation)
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
    int attempts = 0;                // the runtime's tries so far (a retry or a new grow: 0)
    std::uint64_t fs_bytes = 0;      // the filesystem's size the runtime measured last; 0: not
                                     // measured since its last resize2fs started
    bool resized = false;            // a resize2fs of the runtime started under this record (kept
                                     // by a retry and a new grow)
    std::string error;               // the last try's failure
    std::string reason;              // its kind (kUserdataReason*); empty: none or unknown

    bool failed() const { return attempts >= kUserdataGrowAttempts; }
    // The disk's size a cancel (without restore) leaves for a disk of size:
    // what the filesystem can have used (from_bytes while no resize2fs
    // started, else the measured fs_bytes, at least from_bytes; size while
    // the filesystem is unmeasured since a resize2fs started)
    std::uint64_t cancel_size(std::uint64_t size) const;
};

// The kinds of a try's failure the runtime records (reason)
inline constexpr const char *kUserdataReasonNoSu = "no_su";              // the image has no su
inline constexpr const char *kUserdataReasonNoRoot = "no_root";          // su gave no root
inline constexpr const char *kUserdataReasonNoAnswer = "no_answer";      // the guest did not answer
inline constexpr const char *kUserdataReasonUnsupported = "unsupported"; // /data cannot grow there
inline constexpr const char *kUserdataReasonInterrupted = "interrupted"; // the run ended in resize2fs
inline constexpr const char *kUserdataReasonResize = "resize_failed";    // resize2fs failed

struct UserdataState {
    bool exists = false;             // userdata.img exists (the first prepare makes it)
    std::uint64_t size = 0;          // its length
    std::uint64_t allocated = 0;     // its allocated bytes (the file is sparse)
    std::optional<UserdataGrow> grow;
    bool backup = false;             // the record's clone exists
    bool fixed = false;              // the image cannot grow it (whole-disk encryption)
    bool no_root = false;            // the image has no root access for the runtime's resize2fs
                                     // (a Google Play image, a user build without su)
    std::uint64_t available = 0;     // the volume's free bytes
    std::uint64_t max_size = 0;      // the largest size grow_userdata() accepts now: the disk's
                                     // allocated bytes plus the free space less the margin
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
// or over kUserdataMaxBytes, or the image encrypts the whole disk or has
// no root access (no_root); Busy while a run holds the disk or another
// holder has the instance's lock (snapshot.hpp); NoSpace when
// the volume would keep less than the margin free once the guest wrote the
// whole disk (the growth and the disk's unallocated part, the file being
// sparse). The first grow of a record clones the disk
// (clonefile, FICLONE) into kUserdataBackupName; where that is impossible
// it fails unless options.no_backup. A grow while one is pending keeps the
// record's from_bytes and clone, raises to_bytes and starts its tries
// anew.
std::uint64_t grow_userdata(const std::filesystem::path &instance, std::uint64_t new_size,
                            const GrowOptions &options = {});

// The record's tries start anew (attempts 0, no error); Busy while a run
// holds the disk or another holder has the instance's lock, Refused without
// a record.
void retry_userdata_grow(const std::filesystem::path &instance);

// Drops the pending grow. restore: the clone replaces the disk (the data
// goes back to the time of the grow; Refused without a clone), and the
// runtime's record of the guest's overlays for the disk (guest-cutout)
// names the restored file. Otherwise the disk shrinks back to the size the
// filesystem can have used (UserdataGrow::cancel_size()) and the clone is
// deleted. No record: nothing. Busy while a run holds the disk or another
// holder has the instance's lock.
void cancel_userdata_grow(const std::filesystem::path &instance, bool restore);

// Deletes the record and the clone (a data reset; prepare calls it under
// its lock: this takes none).
void forget_userdata_grow(const std::filesystem::path &instance);

} // namespace van::images
