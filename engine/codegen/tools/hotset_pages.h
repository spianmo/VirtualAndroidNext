// SPDX-License-Identifier: GPL-2.0-or-later
//
// The pages of a hot set (engine/README.md, "Hot-set files"): its
// file-backed blocks grouped by (file, page), the pages that hold the
// hottest share of the executed words (entries x words), hottest first, and
// a page's bytes from a guest root with its block starts that match the
// recorded content hashes. Shared by van_unit_pages and codegen-hotset-diff.
#pragma once

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "van/engine.h"

namespace van::hotset_pages {

struct Block {
    uint64_t count, hash, file, offset;
    uint32_t nwords;
};

struct Page {
    uint64_t file, offset;       // the page's file and offset (4 KiB aligned)
    std::vector<size_t> blocks;  // indexes into Set::blocks
    double weight = 0;           // entries x words of its blocks
};

struct Set {
    std::unordered_map<uint64_t, std::string> files;
    std::vector<Block> blocks;  // file-backed blocks inside one page
    uint64_t anonymous = 0;
    double weight_all = 0, weight_files = 0;
    std::vector<Page> pages;  // hottest first: those holding share of weight_files
};

// Reads a hot-set file; false when it cannot be read.
inline bool read(const char* path, double share, Set* s) {
    FILE* f = std::fopen(path, "r");
    if (!f) return false;
    static char buf[1 << 20];
    while (std::fgets(buf, sizeof buf, f)) {
        std::string line = buf;
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        if (line.rfind("file ", 0) == 0 && line.size() > 22) {
            s->files[std::strtoull(line.c_str() + 5, nullptr, 16)] = line.substr(22);
        } else if (line.rfind("block ", 0) == 0) {
            char* p = nullptr;
            Block b{};
            b.count = std::strtoull(line.c_str() + 6, &p, 10);
            b.hash = std::strtoull(p, &p, 16);
            b.file = std::strtoull(p, &p, 16);
            while (*p == ' ') ++p;
            if (*p == '-') {  // anonymous: no page to read; its words count in the total
                ++s->anonymous;
                ++p;
                while (*p == ' ') ++p;
                size_t n = 1;
                for (const char* q = p; *q; ++q) n += *q == ',';
                s->weight_all += double(b.count) * double(n);
                continue;
            }
            b.offset = std::strtoull(p, &p, 16);
            while (*p == ' ') ++p;
            if (*p != '@') continue;
            b.nwords = uint32_t(std::strtoul(p + 1, nullptr, 10));
            s->weight_all += double(b.count) * b.nwords;
            if ((b.offset & 0xfff) / 4 + b.nwords > 1024) continue;  // not inside one page
            s->blocks.push_back(b);
            s->weight_files += double(b.count) * b.nwords;
        }
    }
    std::fclose(f);
    std::map<std::pair<uint64_t, uint64_t>, Page> pages;
    for (size_t i = 0; i < s->blocks.size(); ++i) {
        const Block& b = s->blocks[i];
        Page& pg = pages[{b.file, b.offset & ~0xfffull}];
        pg.file = b.file;
        pg.offset = b.offset & ~0xfffull;
        pg.blocks.push_back(i);
        pg.weight += double(b.count) * b.nwords;
    }
    std::vector<size_t> order(s->blocks.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return double(s->blocks[a].count) * s->blocks[a].nwords > double(s->blocks[b].count) * s->blocks[b].nwords;
    });
    std::map<std::pair<uint64_t, uint64_t>, bool> chosen;
    double acc = 0;
    for (size_t i : order) {
        if (acc >= share * s->weight_files) break;
        const Block& b = s->blocks[i];
        acc += double(b.count) * b.nwords;
        chosen[{b.file, b.offset & ~0xfffull}] = true;
    }
    for (auto& [k, pg] : pages)
        if (chosen.count(k)) s->pages.push_back(std::move(pg));
    std::sort(s->pages.begin(), s->pages.end(), [](const Page& a, const Page& b) { return a.weight > b.weight; });
    return true;
}

// The 4096 bytes at offset of file (an id of s.files) from root, zero-filled
// past its end; false when the file cannot be read or the page is past it.
inline bool read_page(const Set& s, uint64_t file, uint64_t offset, const char* root, uint8_t page[4096]) {
    auto it = s.files.find(file);
    if (it == s.files.end()) return false;
    const std::string path = std::string(root) + it->second;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    std::memset(page, 0, 4096);
    const ssize_t got = pread(fd, page, 4096, off_t(offset));
    close(fd);
    return got > 0;
}

// The page's 4096 bytes from root, and its block starts (hottest first)
// whose words match their content hash; *mismatched counts the others.
// False when the file cannot be read.
inline bool load(const Set& s, const Page& pg, const char* root, uint8_t page[4096], std::vector<uint16_t>* starts,
                 uint64_t* mismatched, std::string* name) {
    auto it = s.files.find(pg.file);
    if (it == s.files.end()) return false;
    *name = it->second;
    const std::string path = std::string(root) + it->second;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    std::memset(page, 0, 4096);
    const ssize_t got = pread(fd, page, 4096, off_t(pg.offset));
    close(fd);
    if (got <= 0) return false;
    const uint32_t* words = reinterpret_cast<const uint32_t*>(page);
    std::vector<std::pair<uint64_t, uint16_t>> st;
    for (size_t bi : pg.blocks) {
        const Block& b = s.blocks[bi];
        const uint32_t w0 = uint32_t((b.offset & 0xfff) / 4);
        if (van_code_hash(words + w0, b.nwords) != b.hash) {
            ++*mismatched;
            continue;
        }
        st.push_back({b.count, uint16_t(w0)});
    }
    std::sort(st.rbegin(), st.rend());
    starts->clear();
    for (const auto& x : st) starts->push_back(x.second);
    return true;
}

}  // namespace van::hotset_pages
