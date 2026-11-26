// SPDX-License-Identifier: GPL-2.0-or-later
//
// The swap of a snapshot restore (snapshot.cpp): the restored files, cloned
// into the staging directory snapshots/.restore-<id>/ and named in its
// journal.json, are renamed into the instance, each old file to <name>.old
// in the staging, the names to remove to removed-<name>. Running the swap
// again after a crash completes it: which of a file's renames are done
// follows from the files there are (not their inode numbers, which a copy
// of the instance changes); a failure undoes the part done. The renames are
// a parameter so the tests can fail one. Also the sparse copy of a file
// system that cannot clone.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "van/images/common.hpp"

namespace van::images::snapshot_detail {

inline constexpr const char *kJournalName = "journal.json";

struct RestoreEntry {
    std::string name;  // a file the snapshot has: its clone in the staging directory
};

struct RestoreJournal {
    std::string id;                    // the snapshot
    std::vector<RestoreEntry> files;   // in the staging directory
    std::vector<std::string> remove;   // instance files the restore removes

    std::string to_json() const;
    static RestoreJournal from_json(std::string_view text);
};

using Renamer = std::function<void(const std::filesystem::path &from, const std::filesystem::path &to)>;

// A swap that failed and could not be undone: the journal stays, and the
// next finish_interrupted_restore() completes the swap
class SwapIncomplete : public Error {
public:
    using Error::Error;
};

// rename(2); Error with the reason
void rename_file(const std::filesystem::path &from, const std::filesystem::path &to);

// The swap (roll forward). On a failure it undoes what it did and rethrows;
// when the undo fails too it throws SwapIncomplete naming both. A state no
// swap leaves (a restored file neither in the instance nor in the staging,
// or in both and as <name>.old) is refused before any rename (Error).
void swap_in(const std::filesystem::path &instance, const std::filesystem::path &staging,
             const RestoreJournal &journal, const Renamer &rename);

// restore_snapshot() with the swap's renames given (the tests')
void restore_snapshot_with(const std::filesystem::path &instance, std::string_view id, const Progress &progress,
                           const Renamer &rename);

// With the instance's lock held: removes what interrupted snapshot
// operations left and completes an interrupted restore's swap
// (prepare() calls it under its own lock). A restore's directory with the
// device's earlier files and no journal (no restore leaves one) is kept:
// Error.
void recover_locked(const std::filesystem::path &instance);

// Copies `from` into the new file `to` (made, exclusive): the data regions
// the file system reports (SEEK_DATA), all-zero 4 KiB blocks left as holes,
// the length and permissions kept; progress in bytes of the offset
void copy_sparse(const std::filesystem::path &from, const std::filesystem::path &to, const Progress &progress,
                 std::string_view stage, std::uint64_t done_before, std::uint64_t total);

} // namespace van::images::snapshot_detail
