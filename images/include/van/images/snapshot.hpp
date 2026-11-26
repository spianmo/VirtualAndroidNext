// SPDX-License-Identifier: GPL-2.0-or-later
//
// Snapshots of an instance's storage (images/README.md, "Snapshots"): the
// instance's own files (its writable disks and its serial number), taken
// while its guest is stopped, as clones in <instance>/snapshots/<id>/ with
// a manifest.json, restored atomically. The instance's lock
// (<instance>/instance.lock) says whether it is in use.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "van/images/common.hpp"

namespace van::images {

inline constexpr const char *kSnapshotsDirName = "snapshots";
inline constexpr const char *kInstanceLockName = "instance.lock";
inline constexpr const char *kSnapshotManifestName = "manifest.json";
inline constexpr int kSnapshotFormat = 1;
// The longest snapshot name, in bytes of UTF-8
inline constexpr std::size_t kSnapshotNameMax = 200;

// The instance is in use: its lock is held (a guest runs it, or another
// snapshot operation, a prepare or a grow of its userdata disk runs)
class InUse : public Error {
public:
    using Error::Error;
};

// The snapshot is of another image or revision than the instance's
class OtherImage : public Error {
public:
    using Error::Error;
};

// The volume has no space left (ENOSPC, EDQUOT) while a snapshot operation
// writes
class DiskFull : public Error {
public:
    using Error::Error;
};

// No snapshot with that id
class NoSuchSnapshot : public Error {
public:
    using Error::Error;
};

// The instance's files a snapshot holds, in order: the writable disks
// prepare makes (userdata.img, cache.img, metadata.img) and the serial
// number (instance.json)
const std::vector<std::string> &snapshot_file_names();

// The instance's lock: flock(2) of <instance>/instance.lock, exclusive,
// never waiting (one open file each: two locks in one process exclude each
// other too). Whoever uses the instance's disks or changes its files holds
// it: the runtime while a start's runs last, prepare(), the snapshot
// operations that change files (create, restore) and the userdata disk's
// grow, retry and cancel (userdata.hpp). [[nodiscard]]: a lock not kept in
// a variable is let go at once, which the warning-clean build refuses.
class [[nodiscard]] InstanceLock {
public:
    // The lock, or nullopt when another holder has it; throws Error when the
    // lock file cannot be opened (no instance directory)
    [[nodiscard]] static std::optional<InstanceLock> try_lock(const std::filesystem::path &instance);

    InstanceLock(InstanceLock &&o) noexcept;
    InstanceLock &operator=(InstanceLock &&o) noexcept;
    InstanceLock(const InstanceLock &) = delete;
    InstanceLock &operator=(const InstanceLock &) = delete;
    ~InstanceLock();

private:
    explicit InstanceLock(int fd) : fd_(fd) {}
    int fd_ = -1;
};

// Whether the instance's lock is held now (false for a missing directory)
bool instance_in_use(const std::filesystem::path &instance);

struct SnapshotFile {
    std::string name;
    std::uint64_t size = 0;       // the file's length
    std::uint64_t allocated = 0;  // bytes allocated to it when the snapshot was taken (sparse)
};

struct Snapshot {
    std::string id;                // "20261126-093012-345-1a2b": its directory's name
    std::string name;              // the user's name
    std::int64_t created = 0;      // seconds since the epoch
    std::string store_id;          // the instance's image (boot.json's image)
    int revision = 0;
    std::string package;
    std::string serial;            // instance.json's serial number
    std::string creator;           // who took it: the caller's text
    int images_api = 0;            // VAN_IMG_API_VERSION of the library that took it
    bool cloned = false;           // every file a clone (shares its blocks until either is written)
    std::vector<SnapshotFile> files;
    std::filesystem::path dir;

    std::uint64_t size() const;       // the files' lengths
    std::uint64_t allocated() const;  // the files' allocated bytes when taken
};

struct SnapshotOptions {
    std::string name;     // empty: the id
    std::string creator;  // e.g. the application and its version
};

// The space a snapshot's files take now
struct SnapshotUsage {
    std::uint64_t allocated = 0;      // allocated bytes of its files
    std::int64_t private_bytes = -1;  // bytes no other file shares (APFS clones); -1: unknown
};

// Takes a snapshot of a stopped instance: refuses (InUse) while its lock is
// held, and (Refused, userdata.hpp) while a grow of its userdata disk is
// pending (userdata-grow.json exists); needs boot.json (the image's
// identity) and userdata.img. Clones on
// APFS (clonefile) and on Linux file systems with FICLONE, else copies
// sparsely; the files go into snapshots/.partial-<id>/ and the directory is
// renamed to <id> once the manifest is written. Progress: stage "snapshot",
// bytes of the files; a cancel leaves nothing.
Snapshot create_snapshot(const std::filesystem::path &instance, const SnapshotOptions &options,
                         const Progress &progress = {});

// The instance's snapshots, newest first; a snapshot directory whose
// manifest cannot be read is left out and described in `problems`
std::vector<Snapshot> list_snapshots(const std::filesystem::path &instance,
                                     std::vector<std::string> *problems = nullptr);

// Replaces the instance's files with clones of the snapshot's: refuses while
// the instance is in use (InUse), while a grow of its userdata disk is
// pending (Refused) and for a snapshot of another image or revision than
// the instance's boot.json (OtherImage); also removes the
// instance's guest-cutout (the record of the replaced userdata). The clones
// go into snapshots/.restore-<id>/ first; a failure or a cancel before the
// swap leaves the instance unchanged, a failure in the swap undoes it, and a
// swap a crash interrupted is completed by the next prepare, snapshot
// operation or grow, retry or cancel of the userdata disk (the journal). Progress: stage "restore", bytes of the files.
void restore_snapshot(const std::filesystem::path &instance, std::string_view id,
                      const Progress &progress = {});

// The checks of restore_snapshot() that need no lock, for a caller to make
// before it stops the guest: no grow of the userdata disk pending (Refused),
// the snapshot there (NoSuchSnapshot), of the instance's image and revision
// (OtherImage), its files there with their manifest's lengths (Error:
// damaged)
void check_snapshot(const std::filesystem::path &instance, std::string_view id);

// A new name (1..kSnapshotNameMax bytes of UTF-8, no control characters,
// not only spaces); also while the instance is in use
void rename_snapshot(const std::filesystem::path &instance, std::string_view id, std::string_view name);

// Deletes the snapshot's clones; also while the instance is in use
void delete_snapshot(const std::filesystem::path &instance, std::string_view id);

SnapshotUsage snapshot_usage(const std::filesystem::path &instance, std::string_view id);

// Completes a restore a crash interrupted (prepare(), create, restore and
// the userdata disk's grow, retry and cancel do so too, under the lock);
// does nothing without one. Throws InUse when one is there and the
// lock is held.
void finish_interrupted_restore(const std::filesystem::path &instance);

} // namespace van::images
