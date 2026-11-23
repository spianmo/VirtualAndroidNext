// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-kernel: runs the freestanding kernel (runtime/README.md, "The
// freestanding kernel").
//
//   van-kernel [--host-page N] [--vmalloc-mib N] [--vcpus N] [--low-window] <image> [kernel arguments...]
//
// The image is the kernel ELF on Linux and a kernel package on Darwin
// (van/kernel_package.h). The kernel arguments form its command line
// (mem=, initrd= and vanrt= as for the Linux-host kernel), each one word:
// one with whitespace in double quotes (src/kernel_cmdline.h).
// --host-page 16384 makes the bridge refuse every mapping that is not in
// whole 16 KiB pages, as an Apple host does; --vcpus N offers the kernel N
// vCPUs (default 1); --low-window places the window below 2^39 as on an
// iPhone (the kernel's user address space then ends at it).
// The exit status is the kernel's; when the guest asks for a reboot the
// launcher executes itself again with the same arguments, as the
// Linux-host kernel does.
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "kernel_cmdline.h"
#include "kernel_host_platform.h"
#include "van/kernel_bridge.h"
#include "van/kernel_host.h"

namespace {

int usage()
{
    std::fprintf(stderr,
                 "usage: van-kernel [--host-page N] [--vmalloc-mib N] [--vcpus N] [--low-window] <image> "
                 "[kernel arguments...]\n");
    return 2;
}

bool number(const char* s, unsigned long long& out)
{
    char* end = nullptr;
    errno = 0;
    out = std::strtoull(s, &end, 0);
    return errno == 0 && end && *end == 0 && end != s;
}

}  // namespace

int main(int argc, char** argv)
{
    van_kernel_host_options o{};
    o.size = sizeof(o);
    int i = 1;
    for (; i < argc && std::strncmp(argv[i], "--", 2) == 0; i++) {
        unsigned long long v = 0;
        if (std::strcmp(argv[i], "--host-page") == 0 && i + 1 < argc && number(argv[i + 1], v)) {
            o.host_page_size = v;
            i++;
        } else if (std::strcmp(argv[i], "--vmalloc-mib") == 0 && i + 1 < argc && number(argv[i + 1], v)) {
            o.vmalloc_size = v << 20;
            i++;
        } else if (std::strcmp(argv[i], "--low-window") == 0) {
            o.low_window = 1;
        } else if (std::strcmp(argv[i], "--vcpus") == 0 && i + 1 < argc && number(argv[i + 1], v) && v >= 1 &&
                   v <= VAN_BRIDGE_MAX_CPUS) {
            o.vcpus = v;
            i++;
        } else {
            return usage();
        }
    }
    if (i >= argc) return usage();
    o.image = argv[i++];
    // an argument with whitespace is one word (in double quotes); one with a
    // double quote is taken as written
    std::string cmdline, word;
    for (; i < argc; i++) {
        if (!cmdline.empty()) cmdline += ' ';
        cmdline += van::runtime::cmdline_word(argv[i], &word) ? word : std::string(argv[i]);
    }
    o.cmdline = cmdline.c_str();

    char error[512] = {};
    const int64_t rc = van_kernel_host_run(&o, error, sizeof(error));
    if (rc < 0) {
        std::fprintf(stderr, "van-kernel: %s\n", error);
        return 1;
    }
    if (rc == VAN_BRIDGE_REBOOT) {
        // a fresh process for the new boot, as UML executes itself again
        std::fflush(nullptr);
        const std::string self = van::runtime::kernel::platform::self_executable();
        execv(self.c_str(), argv);
        std::fprintf(stderr, "van-kernel: reboot: %s\n", std::strerror(errno));
        return 1;
    }
    return static_cast<int>(rc);
}
