// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-run's kernel process holds the instance's lock (instance.h,
// lock_instance()) too: van-run's spawn puts a copy of its lock's
// descriptor on kKernelLockFd (a dup2, which clears close-on-exec, so it
// also stays across the kernel's exec at a guest reboot). flock(2) locks
// the open file description both share, so the instance stays in use until
// both have closed it, also when van-run itself is killed
// (runtime/README.md, The instance's lock). Inline: only van-run and its
// test use it.
#pragma once

#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>

namespace van::runtime {

// The kernel process's descriptor of the instance's lock
inline constexpr int kKernelLockFd = 10;

// Adds the lock `fd` (lock_instance()'s) to a spawn's file actions, on
// kKernelLockFd; `fd` is moved off kKernelLockFd first when it is that one
// (a dup2 onto itself would keep close-on-exec). The descriptor the caller
// keeps (fd or its move), or -1 with the reason (the lock then let go)
inline int add_lock_to_spawn(posix_spawn_file_actions_t* fa, int fd, std::string* error)
{
    if (fd == kKernelLockFd) {
        const int moved = ::fcntl(fd, F_DUPFD_CLOEXEC, kKernelLockFd + 1);
        if (moved < 0) {
            if (error) *error = std::string("cannot move the instance's lock: ") + std::strerror(errno);
            ::close(fd);
            return -1;
        }
        ::close(fd);
        fd = moved;
    }
    const int rc = ::posix_spawn_file_actions_adddup2(fa, fd, kKernelLockFd);
    if (rc != 0) {
        if (error) *error = std::string("cannot pass the instance's lock to the kernel: ") + std::strerror(rc);
        ::close(fd);
        return -1;
    }
    return fd;
}

}  // namespace van::runtime
