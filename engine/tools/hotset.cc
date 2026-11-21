// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hot-set file writer (see hotset.h).
#include "hotset.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <map>

namespace van::hotset {

uint64_t path_id(std::string_view path) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const char ch : path) {
        h ^= uint8_t(ch);
        h *= 0x100000001b3ull;
    }
    return h ? h : 1;
}

std::string text(van_engine* e, const std::vector<File>& files) {
    std::vector<van_profile_entry> v(van_engine_profile_size(e));
    v.resize(van_engine_profile_read(e, 0, v.data(), v.size()));
    v.erase(std::remove_if(v.begin(), v.end(), [](const van_profile_entry& p) { return p.count == 0; }),
            v.end());
    std::sort(v.begin(), v.end(), [](const van_profile_entry& a, const van_profile_entry& b) {
        if (a.count != b.count) return a.count > b.count;
        if (a.hash != b.hash) return a.hash < b.hash;
        if (a.file_id != b.file_id) return a.file_id < b.file_id;
        return a.file_offset < b.file_offset;
    });
    std::map<uint64_t, std::string> names;
    for (const File& f : files)
        if (f.id && f.name.find('\n') == std::string::npos) names.emplace(f.id, f.name);

    std::string out = "van-hotset 1\nruns 1\n";
    char buf[96];
    for (const auto& [id, name] : names) {
        std::snprintf(buf, sizeof buf, "file %016" PRIx64 " ", id);
        out += buf;
        out += name;
        out += '\n';
    }
    for (const van_profile_entry& p : v) {
        if (p.file_id)
            std::snprintf(buf, sizeof buf, "block %" PRIu64 " %016" PRIx64 " %016" PRIx64 " %" PRIx64 " ",
                          p.count, p.hash, p.file_id, p.file_offset);
        else
            std::snprintf(buf, sizeof buf, "block %" PRIu64 " %016" PRIx64 " %016" PRIx64 " - ", p.count,
                          p.hash, uint64_t(0));
        out += buf;
        for (uint32_t i = 0; i < p.nwords; ++i) {
            std::snprintf(buf, sizeof buf, i ? ",%08" PRIx32 : "%08" PRIx32, p.words[i]);
            out += buf;
        }
        out += '\n';
    }
    return out;
}

}  // namespace van::hotset
