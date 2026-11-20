// SPDX-License-Identifier: GPL-2.0-or-later
//
// Writes the device tree of the ranchu board, or lists the platform devices'
// sysfs paths as Linux names them (--sysfs). The device set comes from
// BoardOptions::for_api_level(), the tool and test defaults; the runtime
// builds the board from the image profile instead.
//
//   van-devices-dtb --api 37 [--pipe] [--bootargs S] [--initrd START END]
//                   [--memory BASE SIZE] [--dt-fstab NAME.PROP=VALUE ...]
//                   -o board.dtb
//   van-devices-dtb --api 37 [--pipe] --sysfs
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "van/devices/ranchu_board.h"

using namespace van::devices;

namespace {

int usage()
{
    std::fprintf(stderr,
                 "usage: van-devices-dtb --api N [--pipe] [--bootargs S] [--initrd START END]\n"
                 "                       [--memory BASE SIZE] [--dt-fstab NAME.PROP=VALUE ...] -o FILE\n"
                 "       van-devices-dtb --api N [--pipe] --sysfs\n");
    return 2;
}

// "vendor.dev=/dev/block/..." -> entry "vendor", property ("dev", value).
bool add_fstab(const char* spec, std::vector<ranchu::DtFstabEntry>& entries)
{
    const std::string s = spec;
    const size_t dot = s.find('.');
    const size_t eq = s.find('=');
    if (dot == std::string::npos || eq == std::string::npos || dot == 0 || eq < dot + 2) return false;
    const std::string name = s.substr(0, dot);
    ranchu::DtFstabEntry* entry = nullptr;
    for (ranchu::DtFstabEntry& e : entries) {
        if (e.name == name) entry = &e;
    }
    if (!entry) {
        entries.push_back(ranchu::DtFstabEntry{name, {}});
        entry = &entries.back();
    }
    entry->properties.emplace_back(s.substr(dot + 1, eq - dot - 1), s.substr(eq + 1));
    return true;
}

bool parse_u64(const char* s, uint64_t& out)
{
    char* end = nullptr;
    errno = 0;
    out = std::strtoull(s, &end, 0);
    return errno == 0 && end && *end == 0 && end != s;
}

}  // namespace

int main(int argc, char** argv)
{
    int api = 37;
    std::string output;
    std::string bootargs;
    std::optional<ranchu::MemoryRange> memory_node;
    std::vector<ranchu::DtFstabEntry> fstab;
    bool pipe = false;
    uint64_t initrd_start = 0;
    uint64_t initrd_end = 0;
    bool initrd = false;
    bool sysfs = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto next = [&](const char*& v) {
            if (i + 1 >= argc) return false;
            v = argv[++i];
            return true;
        };
        const char* v = nullptr;
        uint64_t n = 0;
        if (a == "--api" && next(v) && parse_u64(v, n)) {
            api = static_cast<int>(n);
        } else if (a == "--bootargs" && next(v)) {
            bootargs = v;
        } else if (a == "--initrd" && i + 2 < argc && parse_u64(argv[i + 1], initrd_start) &&
                   parse_u64(argv[i + 2], initrd_end)) {
            initrd = true;
            i += 2;
        } else if (a == "--memory" && i + 2 < argc) {
            ranchu::MemoryRange m;
            if (!parse_u64(argv[i + 1], m.base) || !parse_u64(argv[i + 2], m.size)) return usage();
            memory_node = m;
            i += 2;
        } else if (a == "--dt-fstab" && next(v) && add_fstab(v, fstab)) {
        } else if (a == "--pipe") {
            pipe = true;
        } else if (a == "--sysfs") {
            sysfs = true;
        } else if (a == "-o" && next(v)) {
            output = v;
        } else {
            return usage();
        }
    }
    if (output.empty() == !sysfs) return usage();

    HostClock clock;
    GuestMemory memory;
    IrqController irqs;
    ranchu::BoardOptions options = ranchu::BoardOptions::for_api_level(api);
    options.clock = &clock;
    options.rtc_utc_seconds_at_zero = 0;
    options.bootargs = bootargs;
    options.memory_node = memory_node;
    options.dt_fstab = fstab;
    options.pipe = options.pipe || pipe;
    // Nothing runs here: no executor, so no pipe services (the DTB and the
    // sysfs paths do not depend on them).
    options.vsock_pipe = false;
    if (initrd) {
        options.initrd_start = initrd_start;
        options.initrd_end = initrd_end;
    }
    std::string error;
    auto board = ranchu::RanchuBoard::create(memory, irqs, options, &error);
    if (!board) {
        std::fprintf(stderr, "van-devices-dtb: %s\n", error.c_str());
        return 1;
    }
    if (sysfs) {
        for (const ranchu::PlatformDevice& d : board->platform_devices()) {
            std::printf("%s\n", d.sysfs_path().c_str());
        }
        return 0;
    }
    const std::vector<uint8_t> dtb = board->dtb();
    FILE* f = std::fopen(output.c_str(), "wb");
    if (!f || std::fwrite(dtb.data(), 1, dtb.size(), f) != dtb.size() || std::fclose(f) != 0) {
        std::fprintf(stderr, "van-devices-dtb: cannot write %s\n", output.c_str());
        return 1;
    }
    return 0;
}
