// SPDX-License-Identifier: GPL-2.0-or-later
//
// An instance's boot (instance.h).
#include "instance.h"

#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>

#include "json.h"
#include "kernel_cmdline.h"

namespace van::runtime {
namespace {

bool read_text(const std::string& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

std::vector<std::string> split_words(const std::string& s)
{
    std::vector<std::string> out;
    std::istringstream in(s);
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

bool fail(std::string* error, std::string what)
{
    if (error) *error = std::move(what);
    return false;
}

}  // namespace

std::string absolute_path(const std::string& path)
{
    char buf[PATH_MAX];
    return realpath(path.c_str(), buf) ? std::string(buf) : path;
}

int lock_instance(const std::string& vm, std::string* error)
{
    const std::string path = vm + "/instance.lock";
    int fd;
    do {
        fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        fail(error, "cannot open " + path + ": " + std::strerror(errno));
        return -1;
    }
    int rc;
    do {
        rc = ::flock(fd, LOCK_EX | LOCK_NB);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        const int e = errno;
        ::close(fd);
        fail(error, e == EWOULDBLOCK ? "the instance " + vm +
                                           " is in use (its snapshot is being taken or restored, or another guest "
                                           "runs it)"
                                     : "cannot lock " + path + ": " + std::strerror(e));
        return -1;
    }
    return fd;
}

std::string InstancePlan::cmdline() const
{
    std::string out;
    for (const std::string& a : kernel_args) {
        if (!out.empty()) out += ' ';
        out += a;
    }
    return out;
}

bool plan_instance(const InstanceOptions& o, InstancePlan* plan, std::string* error)
{
    if (o.vm.empty() || o.logs.empty()) return fail(error, "an instance directory and a log directory are needed");
    InstancePlan p;
    p.vm = absolute_path(o.vm);
    mkdir(o.logs.c_str(), 0755);
    p.logs = absolute_path(o.logs);

    // boot.json: guest RAM, the command line and the initrd
    std::string text, why;
    json::Value boot;
    if (!read_text(p.vm + "/boot.json", text)) return fail(error, "no boot.json in " + p.vm + " (run vanimg prepare)");
    if (!json::parse(text, boot, &why)) return fail(error, "boot.json: " + why);
    const auto* format = boot.find("format");
    const auto* ram_mib = boot.find("ram_mib");
    const auto* cmdline = boot.find("kernel_cmdline");
    if (!format || !format->is_int() || format->as_int() != 2 || !ram_mib || !ram_mib->is_int() || !cmdline ||
        !cmdline->is_string())
        return fail(error, "boot.json: format 2 with ram_mib and kernel_cmdline expected");
    std::string initrd;
    if (const auto* ir = boot.find("initrd"); ir && ir->is_object())
        if (const auto* path = ir->find("path"); path && path->is_string()) initrd = path->as_string();
    p.mem_mib = o.mem_mib ? o.mem_mib : static_cast<unsigned long long>(ram_mib->as_int());

    // the runtime's option file
    p.option_file = o.options_file.empty() ? p.logs + "/vanrt.conf" : absolute_path(o.options_file);
    if (o.options_file.empty()) {
        std::ofstream out(p.option_file, std::ios::trunc);
        out << "format = 1\n"
            << "boot_json = " << p.vm << "/boot.json\n"
            << "console.hvc0 = append:" << p.logs << "/console.log\n"
            << "console.hvc1 = append:" << p.logs << "/logcat.log\n"
            << "console.input = " << (o.use_stdin ? "stdin" : "none") << "\n"
            << "adb.forward = 127.0.0.1:" << o.adb_port << "\n"
            << "log = append:" << p.logs << "/runtime.log\n";
        if (!o.extensions.empty()) out << "extensions = " << o.extensions << "\n";
        for (const std::string& e : o.ext) {
            const size_t eq = e.find('=');
            if (eq == std::string::npos || eq == 0) return fail(error, "an extension option is <name>.<key>=<value>");
            out << "ext." << e.substr(0, eq) << " = " << e.substr(eq + 1) << "\n";
        }
        const std::string ws = o.working_set.empty() ? p.vm + "/working-set" : o.working_set;
        if (ws != "none") out << "working_set = " << absolute_path(ws) << "\n";
        for (const std::string& line : o.option) {
            const size_t eq = line.find('=');
            if (eq == std::string::npos || eq == 0) return fail(error, "an option is <key>=<value>");
            out << line.substr(0, eq) << " = " << line.substr(eq + 1) << "\n";
        }
        if (!out) return fail(error, "cannot write " + p.option_file);
    }

    // the kernel's command line: a path with whitespace in double quotes
    std::string word;
    if (!initrd.empty()) {
        if (!cmdline_word("initrd=" + initrd, &word))
            return fail(error, initrd + ": the kernel's command line cannot carry this path");
        p.kernel_args.push_back(word);
    }
    p.kernel_args.push_back("umlmode=engine");
    p.kernel_args.push_back("mem=" + std::to_string(p.mem_mib) + "M");
    if (!cmdline_word("vanrt=" + p.option_file, &word))
        return fail(error, p.option_file + ": the kernel's command line cannot carry this path");
    p.kernel_args.push_back(word);
    p.kernel_args.push_back("console=hvc0");
    for (const std::string& w : split_words(cmdline->as_string())) p.kernel_args.push_back(w);
    for (const std::string& w : split_words(o.append)) p.kernel_args.push_back(w);
    *plan = std::move(p);
    return true;
}

unsigned long long fit_guest_ram(unsigned long long requested_mib, unsigned long long available_mib)
{
    if (available_mib < kGuestRamMarginMiB + kMinGuestRamMiB) return 0;
    const unsigned long long most = available_mib - kGuestRamMarginMiB;
    if (requested_mib <= most) return requested_mib;
    const unsigned long long fit = most & ~255ull;
    return fit < kMinGuestRamMiB ? 0 : fit;
}

void empty_logs(const std::string& logs)
{
    for (const char* name : {"console.log", "logcat.log", "runtime.log", "kernel.log"})
        std::ofstream(logs + "/" + name, std::ios::trunc);
}

}  // namespace van::runtime
