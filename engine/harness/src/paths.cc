// SPDX-License-Identifier: GPL-2.0-or-later
//
// Guest path names of van-user (see paths.h).
#include "paths.h"

#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <deque>

namespace vu {

namespace {

constexpr int kMaxLinks = 40;

std::string read_link(const std::string& path) {
    std::string buf(PATH_MAX, '\0');
    const ssize_t n = ::readlink(path.c_str(), buf.data(), buf.size());
    if (n < 0) return {};
    buf.resize(size_t(n));
    return buf;
}

}  // namespace

std::string fd_host_path(int fd) {
    return read_link("/proc/self/fd/" + std::to_string(fd));
}

std::vector<std::string> PathMapper::split(const std::string& path) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < path.size()) {
        const size_t j = path.find('/', i);
        const size_t end = j == std::string::npos ? path.size() : j;
        if (end > i) out.push_back(path.substr(i, end - i));
        i = end + 1;
    }
    return out;
}

std::string PathMapper::join(const std::vector<std::string>& parts) {
    if (parts.empty()) return "/";
    std::string s;
    for (const std::string& p : parts) {
        s += '/';
        s += p;
    }
    return s;
}

std::string PathMapper::normalize(const std::string& path) {
    std::vector<std::string> out;
    for (const std::string& c : split(path)) {
        if (c == ".") continue;
        if (c == "..") {
            if (!out.empty()) out.pop_back();
            continue;
        }
        out.push_back(c);
    }
    return join(out);
}

bool PathMapper::passthrough(const std::vector<std::string>& parts) {
    if (parts.empty()) return false;
    const std::string& first = parts[0];
    if (first == "proc" || first == "sys") return true;
    if (first != "dev") return false;
    return parts.size() < 2 || (parts[1] != "socket" && parts[1] != "__properties__");
}

int PathMapper::set_root(const std::string& host_root) {
    if (host_root.empty() || host_root == "/") {
        root_.clear();
        return 0;
    }
    char* real = ::realpath(host_root.c_str(), nullptr);
    if (!real) return -errno;
    root_ = real;
    std::free(real);
    if (root_ == "/") root_.clear();
    struct stat st {};
    if (!root_.empty() && (::stat(root_.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))) return -ENOTDIR;
    cwd_ = "/";
    return 0;
}

std::string PathMapper::to_host(const std::string& guest) const {
    if (root_.empty()) return guest;
    const std::vector<std::string> parts = split(guest);
    if (passthrough(parts)) return join(parts);
    return parts.empty() ? root_ : root_ + join(parts);
}

std::string PathMapper::to_guest(const std::string& host) const {
    if (host.empty() || host[0] != '/') return {};
    if (root_.empty()) return host;
    if (host == root_) return "/";
    if (host.compare(0, root_.size(), root_) == 0 && host[root_.size()] == '/')
        return host.substr(root_.size());
    const std::vector<std::string> parts = split(host);
    if (passthrough(parts)) return host;
    return {};
}

int PathMapper::resolve(int dirfd, const std::string& path, bool follow_last, Resolved* out) const {
    if (path.empty()) return -ENOENT;
    if (root_.empty()) {
        out->dirfd = dirfd;
        out->host = path;
        if (path[0] == '/') {
            out->guest = normalize(path);
        } else if (dirfd == AT_FDCWD) {
            out->guest = normalize(getcwd() + "/" + path);
        } else {
            const std::string base = fd_host_path(dirfd);
            out->guest = base.empty() || base[0] != '/' ? std::string() : normalize(base + "/" + path);
        }
        return 0;
    }

    std::string base;
    if (path[0] == '/') {
        base = "/";
    } else if (dirfd == AT_FDCWD) {
        base = cwd_;
    } else {
        const std::string h = fd_host_path(dirfd);
        if (h.empty()) return -EBADF;
        base = to_guest(h);
        if (base.empty()) {
            // A descriptor outside the guest's view: let the host resolve.
            out->dirfd = dirfd;
            out->host = path;
            out->guest.clear();
            return 0;
        }
    }
    const bool trailing_slash = path.back() == '/';
    std::deque<std::string> rest;
    for (const std::string& c : split(base)) rest.push_back(c);
    for (const std::string& c : split(path)) rest.push_back(c);
    std::vector<std::string> stack;
    int links = 0;
    while (!rest.empty()) {
        std::string c = std::move(rest.front());
        rest.pop_front();
        if (c == ".") continue;
        if (c == "..") {
            if (!stack.empty()) stack.pop_back();
            continue;
        }
        stack.push_back(std::move(c));
        if (passthrough(stack)) continue;  // the host resolves /proc, /sys and most of /dev
        const bool last = rest.empty();
        if (last && !follow_last && !trailing_slash) break;
        const std::string h = to_host(join(stack));
        struct stat st {};
        if (::lstat(h.c_str(), &st) != 0) {
            // Missing (or unreadable): the host call reports it, or creates it.
            while (!rest.empty()) {
                stack.push_back(std::move(rest.front()));
                rest.pop_front();
            }
            break;
        }
        if (!S_ISLNK(st.st_mode)) continue;
        if (++links > kMaxLinks) return -ELOOP;
        const std::string target = read_link(h);
        stack.pop_back();
        if (target.empty()) return -ENOENT;
        if (target[0] == '/') stack.clear();
        const std::vector<std::string> tc = split(target);
        rest.insert(rest.begin(), tc.begin(), tc.end());
    }
    out->dirfd = AT_FDCWD;
    out->guest = join(stack);
    out->host = to_host(out->guest);
    if (trailing_slash && out->host.back() != '/') out->host += '/';
    return 0;
}

std::string PathMapper::getcwd() const {
    if (!root_.empty()) return cwd_;
    std::string buf(PATH_MAX, '\0');
    if (!::getcwd(buf.data(), buf.size())) return "/";
    buf.resize(std::char_traits<char>::length(buf.c_str()));
    return buf;
}

int PathMapper::chdir(const std::string& path) {
    if (root_.empty()) return ::chdir(path.c_str()) == 0 ? 0 : -errno;
    Resolved r;
    if (const int e = resolve(AT_FDCWD, path, true, &r)) return e;
    struct stat st {};
    if (::stat(r.host.c_str(), &st) != 0) return -errno;
    if (!S_ISDIR(st.st_mode)) return -ENOTDIR;
    if (::access(r.host.c_str(), X_OK) != 0) return -errno;
    if (::chdir(r.host.c_str()) != 0) return -errno;
    cwd_ = normalize(r.guest);
    return 0;
}

int PathMapper::fchdir(int fd) {
    if (root_.empty()) return ::fchdir(fd) == 0 ? 0 : -errno;
    const std::string h = fd_host_path(fd);
    if (h.empty()) return -EBADF;
    const std::string g = to_guest(h);
    if (g.empty()) return -EACCES;  // outside the guest's root
    if (::fchdir(fd) != 0) return -errno;
    cwd_ = g;
    return 0;
}

}  // namespace vu
