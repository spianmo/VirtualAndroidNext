// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's files of the in-process guest (van/vm.h, van_vm_files_*,
// van_vm_install_apk): the Android extension's operations through the
// guest's adbd (android/guest_files.h), which reach the run in progress.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "guest_files.h"
#include "van/vm.h"

#define VAN_VM_EXPORT extern "C" __attribute__((visibility("default")))

namespace {

namespace files = van::runtime::android::files;

int failed(char* error, size_t size, const std::string& why)
{
    if (error && size) std::snprintf(error, size, "%s", why.c_str());
    return -1;
}

van_vm_file to_c(const files::Entry& e)
{
    van_vm_file f{};
    f.name = e.name.c_str();
    f.name_len = static_cast<uint32_t>(e.name.size());
    f.type = static_cast<uint32_t>(e.type);
    f.mode = e.mode;
    f.symlink = e.symlink ? 1 : 0;
    f.size = e.size;
    f.mtime = e.mtime;
    return f;
}

// the phases pass as their values
static_assert(static_cast<uint32_t>(files::Phase::Copy) == VAN_VM_FILES_COPY);
static_assert(static_cast<uint32_t>(files::Phase::Install) == VAN_VM_FILES_INSTALL);
static_assert(static_cast<uint32_t>(files::Phase::Queued) == VAN_VM_FILES_QUEUED);

files::Progress progress_of(van_vm_files_progress fn, void* opaque)
{
    if (!fn) return {};
    return [fn, opaque](files::Phase phase, uint64_t done, uint64_t total) {
        return fn(opaque, static_cast<uint32_t>(phase), done, total) == 0;
    };
}

void copy(char* dst, size_t size, const std::string& src) { std::snprintf(dst, size, "%s", src.c_str()); }

}  // namespace

VAN_VM_EXPORT int van_vm_files_list(van_vm* vm, const char* dir, void (*entry)(void*, const van_vm_file*),
                                    void* opaque, char* error, size_t error_size)
{
    if (!vm || !dir || !entry) return failed(error, error_size, "bad arguments");
    std::vector<files::Entry> entries;
    std::string why;
    if (!files::list(dir, &entries, &why)) return failed(error, error_size, why);
    for (const files::Entry& e : entries) {
        const van_vm_file f = to_c(e);
        entry(opaque, &f);
    }
    return 0;
}

VAN_VM_EXPORT int van_vm_files_stat(van_vm* vm, const char* path, van_vm_file* out, char* error, size_t error_size)
{
    if (!vm || !path || !out) return failed(error, error_size, "bad arguments");
    // the name stays valid until the next stat on this thread
    thread_local files::Entry e;
    std::string why;
    const int rc = files::stat(path, &e, &why);
    if (rc < 0) return failed(error, error_size, why);
    *out = rc ? to_c(e) : van_vm_file{};
    return rc;
}

VAN_VM_EXPORT int van_vm_files_space(van_vm* vm, const char* path, uint64_t* available, uint64_t* total, char* error,
                                     size_t error_size)
{
    if (!vm || !path || !available || !total) return failed(error, error_size, "bad arguments");
    std::string why;
    return files::space(path, available, total, &why) ? 0 : failed(error, error_size, why);
}

VAN_VM_EXPORT int van_vm_files_mkdir(van_vm* vm, const char* path, char* error, size_t error_size)
{
    if (!vm || !path) return failed(error, error_size, "bad arguments");
    std::string why;
    return files::make_dir(path, &why) ? 0 : failed(error, error_size, why);
}

VAN_VM_EXPORT int van_vm_files_rename(van_vm* vm, const char* from, const char* to, char* error, size_t error_size)
{
    if (!vm || !from || !to) return failed(error, error_size, "bad arguments");
    std::string why;
    return files::rename(from, to, &why) ? 0 : failed(error, error_size, why);
}

VAN_VM_EXPORT int van_vm_files_remove(van_vm* vm, const char* path, char* error, size_t error_size)
{
    if (!vm || !path) return failed(error, error_size, "bad arguments");
    std::string why;
    return files::remove(path, &why) ? 0 : failed(error, error_size, why);
}

VAN_VM_EXPORT int van_vm_files_push(van_vm* vm, const char* host_path, const char* guest_path,
                                    van_vm_files_progress progress, void* opaque, char* error, size_t error_size)
{
    if (!vm || !host_path || !guest_path) return failed(error, error_size, "bad arguments");
    std::string why;
    return files::push(host_path, guest_path, progress_of(progress, opaque), &why) ? 0
                                                                                   : failed(error, error_size, why);
}

VAN_VM_EXPORT int van_vm_files_pull(van_vm* vm, const char* guest_path, const char* host_path,
                                    van_vm_files_progress progress, void* opaque, char* error, size_t error_size)
{
    if (!vm || !host_path || !guest_path) return failed(error, error_size, "bad arguments");
    std::string why;
    return files::pull(guest_path, host_path, progress_of(progress, opaque), &why) ? 0
                                                                                   : failed(error, error_size, why);
}

VAN_VM_EXPORT int van_vm_install_apk(van_vm* vm, const char* host_path, const char* guest_path, uint32_t flags,
                                     van_vm_files_progress progress, void* opaque, van_vm_install_result* result)
{
    if (!result || result->size < sizeof(*result)) return -1;
    const uint64_t size = result->size;
    std::memset(result, 0, sizeof(*result));
    result->size = size;
    if (!vm || (!host_path) == (!guest_path)) {
        copy(result->message, sizeof(result->message), "bad arguments (a host path or a guest path)");
        return -1;
    }
    files::InstallResult r;
    const bool ok = files::install(host_path ? host_path : "", guest_path ? guest_path : "",
                                   flags & VAN_VM_INSTALL_VERIFY ? files::kInstallVerify : 0,
                                   progress_of(progress, opaque), &r);
    copy(result->package, sizeof(result->package), r.package);
    copy(result->version, sizeof(result->version), r.version);
    copy(result->code, sizeof(result->code), r.code);
    copy(result->message, sizeof(result->message), r.message);
    copy(result->dexopt, sizeof(result->dexopt), r.dexopt);
    return ok ? 0 : -1;
}
