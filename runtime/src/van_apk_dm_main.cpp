// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-apk-dm: the dex metadata the runtime's install makes of an APK's
// baseline profile (android/apk_profile.h; README.md, The guest's files)
//
//   van-apk-dm <apk> <api level> [<out.dm>]
//
// prints what the profile holds (or why the APK gets none) and writes the
// .dm when a path is given. Exit status: 0 with a .dm, 1 without one, 2 on
// usage or an unreadable file.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "apk_profile.h"

namespace prof = van::runtime::android::profile;

int main(int argc, char** argv)
{
    if (argc < 3 || argc > 4) {
        std::fprintf(stderr, "usage: van-apk-dm <apk> <api level> [<out.dm>]\n");
        return 2;
    }
    char* end = nullptr;
    const long api = std::strtol(argv[2], &end, 10);
    if (!end || *end != '\0' || api < 1 || api > 1000) {
        std::fprintf(stderr, "van-apk-dm: not an API level: %s\n", argv[2]);
        return 2;
    }
    const int fd = ::open(argv[1], O_RDONLY | O_CLOEXEC);
    struct stat st {};
    if (fd < 0 || ::fstat(fd, &st) != 0) {
        std::fprintf(stderr, "van-apk-dm: %s: %s\n", argv[1], std::strerror(errno));
        return 2;
    }
    const prof::Reader read = [fd](uint64_t offset, void* buf, size_t len) {
        size_t got = 0;
        while (got < len) {
            const ssize_t n = ::pread(fd, static_cast<char*>(buf) + got, len - got, static_cast<off_t>(offset + got));
            if (n <= 0) return false;
            got += static_cast<size_t>(n);
        }
        return true;
    };
    const prof::DexMetadata dm = prof::make_dm(read, static_cast<uint64_t>(st.st_size), static_cast<int>(api));
    ::close(fd);
    if (dm.dm.empty()) {
        std::printf("no .dm: %s\n", dm.reason.c_str());
        return 1;
    }
    std::printf("profile %03d: %u dex files, %u hot methods, %u startup, %u post-startup, %u classes; .dm %zu bytes\n",
                dm.version, dm.dexes, dm.hot, dm.startup, dm.post_startup, dm.classes, dm.dm.size());
    if (argc == 4) {
        FILE* f = std::fopen(argv[3], "wb");
        if (!f || std::fwrite(dm.dm.data(), 1, dm.dm.size(), f) != dm.dm.size() || std::fclose(f) != 0) {
            std::fprintf(stderr, "van-apk-dm: %s: %s\n", argv[3], std::strerror(errno));
            return 2;
        }
    }
    return 0;
}
