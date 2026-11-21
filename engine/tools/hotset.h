// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hot-set files (engine/README.md, "Hot-set files"): the engine's block
// profile as a versioned text file that engine/tools/van_hotset.py merges
// over runs.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "van/engine.h"

namespace van::hotset {

struct File {
    uint64_t id;       // the id declared with van_aspace_map_file()
    std::string name;  // its path (one line, no newline)
};

// The file id of a path: FNV-1a 64 of its bytes (1 if that is 0). Stable
// across runs and hosts, so profiles of the same image merge.
uint64_t path_id(std::string_view path);

// The engine's profile entries with a nonzero count as a version 1 hot-set
// file of one run, files listed first, blocks by decreasing count.
std::string text(van_engine* e, const std::vector<File>& files);

}  // namespace van::hotset
