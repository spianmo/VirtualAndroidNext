// SPDX-License-Identifier: GPL-2.0-or-later
//
// The native-code packs of an instance (README.md, Native code): the
// directory <instance>/native/<image key>/ with the packs of the instance's
// image (pack-<sequence>.dylib, written atomically) and state.json (each
// pack's last use, the next sequence number, the last generation). The
// packs' own headers are what counts; state.json only orders them.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "van/pack.h"

namespace van::runtime::native {

using Log = std::function<void(const std::string& line)>;

struct PackFile {
    std::string name;                 // pack-<sequence>.dylib
    uint64_t sequence = 0;
    uint64_t bytes = 0;
    uint64_t header_offset = 0;
    uint32_t units = 0;
    uint64_t code_bytes = 0;
    int64_t created = 0;
    int64_t last_used = 0;            // its units last found hot (or its creation)
    std::array<uint8_t, 32> certificate{};
};

// The directory of an image's packs: the first 16 hex digits of
// van_code_hash() of the fingerprint's bytes
std::string image_key(const std::string& fingerprint);

class Store {
public:
    // Opens <root>/<image key> for expect's fingerprint (made if missing):
    // deletes the directories of other images and leftovers (*.tmp); a pack
    // with a load marker (<pack>.attempt: a dlopen or page check that ended
    // the process) is deleted, counted in killed(); a pack whose header
    // cannot be read, or differs from expect in anything but the
    // certificate, is deleted with the reason in the log.
    bool open(const std::string& root, const van_pack_native_info& expect, int64_t now, const Log& log,
              std::string* error);
    bool is_open() const { return !dir_.empty(); }
    const std::string& dir() const { return dir_; }

    const std::vector<PackFile>& packs() const { return packs_; }
    const PackFile* find(const std::string& name) const;
    std::string path(const std::string& name) const { return dir_ + "/" + name; }
    uint64_t bytes() const;
    uint32_t killed() const { return killed_; }

    // the next pack number, above at_least (the highest this process loaded)
    uint64_t next_sequence(uint64_t at_least = 0);
    int64_t last_generation() const { return last_generation_; }
    void set_last_generation(int64_t t) { last_generation_ = t; }

    // Writes a pack as pack-<info.sequence>.dylib (a temporary file, fsync,
    // rename, the directory's fsync); refused when the file system would keep
    // less than reserve bytes free afterwards
    bool add(const uint8_t* data, size_t len, const van_pack_native_info& info, uint64_t header_offset,
             int64_t now, uint64_t reserve, std::string* error);
    // Replaces a pack's file in the same way (signed again)
    bool replace(const std::string& name, const uint8_t* data, size_t len, const std::array<uint8_t, 32>& certificate,
                 std::string* error);
    bool read(const std::string& name, std::vector<uint8_t>* out, std::string* error) const;
    void remove(const std::string& name);
    void touch(const std::string& name, int64_t now);

    // The marker a pack holds while it is being loaded (its absence after a
    // crash clears it)
    bool mark(const std::string& name);
    void unmark(const std::string& name);

    // The least recently used packs (oldest first) whose removal brings the
    // image's packs to at most budget bytes
    std::vector<std::string> over_budget(uint64_t budget) const;

    bool save(std::string* error) const;
    // Deletes every image's packs under root (the store stays open, empty)
    void forget(const Log& log);

private:
    std::string root_, dir_, fingerprint_;
    std::vector<PackFile> packs_;
    uint64_t next_sequence_ = 1;
    int64_t last_generation_ = 0;
    uint32_t killed_ = 0;
};

// Deletes everything under root (every image's packs)
void forget_all(const std::string& root, const Log& log);

// Free bytes of the file system that holds path (0 when unknown)
uint64_t free_bytes(const std::string& path);

// Writes a file atomically: <path>.tmp, fsync, rename, the directory's fsync
bool write_atomically(const std::string& path, const uint8_t* data, size_t len, std::string* error);

}  // namespace van::runtime::native
