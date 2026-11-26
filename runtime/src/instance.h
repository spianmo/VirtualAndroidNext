// SPDX-License-Identifier: GPL-2.0-or-later
//
// An instance's boot (runtime/README.md, Running Android with van-run):
// from its boot.json (vanimg prepare, format 2) the freestanding kernel's
// command line, and the runtime's option file with the instance's logs.
// van-run and the in-process guest of van/vm.h boot the same way.
#pragma once

#include <string>
#include <vector>

namespace van::runtime {

struct InstanceOptions {
    std::string vm;            // the instance directory (boot.json)
    std::string logs;          // the log directory (made if missing)
    std::string options_file;  // an option file to use as is; empty: <logs>/vanrt.conf is written
    unsigned long long mem_mib = 0;  // 0: boot.json's ram_mib
    unsigned long long adb_port = 0;  // the adb forward on 127.0.0.1 (0: a free port)
    bool use_stdin = false;          // console.input = stdin
    std::string extensions;          // the option file's extensions
    std::vector<std::string> ext;    // "<name>.<key>=<value>": ext.<name>.<key> lines
    std::vector<std::string> option; // "<key>=<value>": further option lines
    std::string working_set;         // empty: <vm>/working-set; "none": none
    std::string append;              // more kernel arguments
};

struct InstancePlan {
    std::string vm, logs;            // absolute
    std::string option_file;         // absolute
    unsigned long long mem_mib = 0;
    // initrd=<path> umlmode=engine mem=<MiB>M vanrt=<option file>
    // console=hvc0 <boot.json's command line> <append>, words of the
    // kernel's command line (a path with whitespace in double quotes,
    // kernel_cmdline.h)
    std::vector<std::string> kernel_args;
    std::string cmdline() const;
};

// Reads boot.json and writes the option file (unless one is given); false
// with the reason
bool plan_instance(const InstanceOptions& options, InstancePlan* plan, std::string* error);

// Guest RAM under a process memory limit (an iPhone's jetsam limit, which
// ends the process: docs/architecture.md, Darwin host on iOS): the
// requested MiB when they and kGuestRamMarginMiB (the renderer, the
// engine's translation cache of at most 256 MiB, the host) fit in
// available_mib, else the most that does in 256 MiB steps; 0 when that is
// less than kMinGuestRamMiB
inline constexpr unsigned long long kGuestRamMarginMiB = 1536, kMinGuestRamMiB = 1024;
unsigned long long fit_guest_ram(unsigned long long requested_mib, unsigned long long available_mib);

// The instance's lock (images/README.md, Snapshots): flock(2) of
// <vm>/instance.lock, exclusive and without waiting, held for as long as a
// start's runs use the instance's disks (the snapshots of the images
// library refuse while it is held). The descriptor (closing it lets go), or
// -1 with the reason ("... is in use ..." when another holder has it)
int lock_instance(const std::string& vm, std::string* error);

// The logs of a boot, emptied: console.log, logcat.log, runtime.log,
// kernel.log (the runtime and the host append to them across reboots)
void empty_logs(const std::string& logs);

// The absolute form of an existing path (as given otherwise)
std::string absolute_path(const std::string& path);

}  // namespace van::runtime
