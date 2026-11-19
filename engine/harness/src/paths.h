// SPDX-License-Identifier: GPL-2.0-or-later
//
// Guest path names of van-user. Without a root the guest sees the host's
// file system unchanged. With a root (--sysroot DIR) DIR acts as the guest's
// "/": every guest path is resolved one component at a time, symbolic links
// included, and an absolute link target restarts at DIR, so an Android tree
// whose links point at /apex/... or /system/... works in place. /dev, /proc
// and /sys stay the host's.
#pragma once

#include <string>
#include <vector>

namespace vu {

class PathMapper {
public:
    // host_root: a directory, or empty (or "/") for the identity mapping.
    // Returns 0 or -errno.
    int set_root(const std::string& host_root);
    bool rooted() const { return !root_.empty(); }
    const std::string& root() const { return root_; }

    struct Resolved {
        int dirfd = -100;   // AT_FDCWD unless the host must resolve relative to a descriptor
        std::string host;   // path for the host *at() call
        std::string guest;  // canonical absolute guest path, or empty when unknown
    };
    // Resolves a guest path for a host *at() call. follow_last: a symbolic
    // link in the final component is followed (a trailing '/' always is).
    int resolve(int dirfd, const std::string& path, bool follow_last, Resolved* out) const;

    // Guest path of a host path; empty when the host path is outside the
    // guest's view.
    std::string to_guest(const std::string& host) const;
    // Host path of a canonical absolute guest path.
    std::string to_host(const std::string& guest) const;

    // Guest working directory (canonical); rooted mode only.
    const std::string& cwd() const { return cwd_; }
    // chdir to a guest path; 0 or -errno.
    int chdir(const std::string& path);
    int fchdir(int fd);
    // getcwd text (guest view).
    std::string getcwd() const;

    static std::vector<std::string> split(const std::string& path);
    static std::string join(const std::vector<std::string>& parts);
    // Lexical normalization of an absolute path ("." and ".." removed).
    static std::string normalize(const std::string& path);

private:
    static bool passthrough(const std::vector<std::string>& parts);
    std::string root_;
    std::string cwd_ = "/";
};

// Host path of an open descriptor (readlink of /proc/self/fd/N), or empty.
std::string fd_host_path(int fd);

}  // namespace vu
