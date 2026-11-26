// SPDX-License-Identifier: GPL-2.0-or-later
//
// The userdata disk's growth (userdata.hpp). The disk's lock is the one the
// runtime holds while a run has the disk open: an exclusive flock() on
// userdata.img (runtime/README.md, Disks); the instance's lock
// (snapshot.hpp) is the one a start, prepare and the snapshot operations
// hold. Grow, retry and cancel take both, the instance's first, never
// waiting.
#include "van/images/userdata.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/clonefile.h>
#elif defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif

#include "errors.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "snapshot_swap.hpp"
#include "van/images/prepare.hpp"
#include "van/images/snapshot.hpp"

namespace van::images {

namespace fs = std::filesystem;

namespace {

std::string bytes_text(std::uint64_t n)
{
    char buf[64];
    if (n >= (1ull << 30) && n % (1ull << 30) == 0)
        std::snprintf(buf, sizeof buf, "%llu GiB", static_cast<unsigned long long>(n >> 30));
    else
        std::snprintf(buf, sizeof buf, "%llu MiB", static_cast<unsigned long long>((n + (1ull << 20) - 1) >> 20));
    return buf;
}

std::uint64_t round_up_mib(std::uint64_t n)
{
    return (n + kUserdataGrowUnit - 1) / kUserdataGrowUnit * kUserdataGrowUnit;
}

// userdata.img open read-write with the runtime's lock taken; closing it
// gives the lock back
class LockedDisk {
public:
    explicit LockedDisk(const fs::path &path) : path_(path)
    {
        do {
            fd_ = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        } while (fd_ < 0 && errno == EINTR);
        if (fd_ < 0) {
            if (errno == ENOENT)
                throw Refused("the device has no storage yet: it is made at the first start");
            throw Error("cannot open " + path.string() + ": " + std::strerror(errno));
        }
        int rc;
        do {
            rc = ::flock(fd_, LOCK_EX | LOCK_NB);
        } while (rc != 0 && errno == EINTR);
        if (rc != 0) {
            const int e = errno;
            ::close(fd_);
            fd_ = -1;
            if (e == EWOULDBLOCK)
                throw Busy("Android is running on this device: stop it first");
            throw Error("cannot lock " + path.string() + ": " + std::strerror(e));
        }
    }
    ~LockedDisk()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }
    LockedDisk(const LockedDisk &) = delete;
    LockedDisk &operator=(const LockedDisk &) = delete;

    std::uint64_t size() const { return static_cast<std::uint64_t>(stat_().st_size); }

    // Its allocated bytes (the file is sparse)
    std::uint64_t allocated() const { return static_cast<std::uint64_t>(stat_().st_blocks) * 512u; }

    // "<device>:<inode>", the runtime's identity of a userdata disk
    // (runtime/README.md, the guest's overlays' record)
    std::string identity() const
    {
        const struct stat st = stat_();
        return std::to_string(static_cast<unsigned long long>(st.st_dev)) + ":" +
               std::to_string(static_cast<unsigned long long>(st.st_ino));
    }

    void resize(std::uint64_t size)
    {
        int rc;
        do {
            rc = ::ftruncate(fd_, static_cast<off_t>(size));
        } while (rc != 0 && errno == EINTR);
        if (rc != 0)
            throw Error("cannot resize " + path_.string() + ": " + std::strerror(errno));
        if (::fsync(fd_) != 0)
            throw Error("cannot sync " + path_.string() + ": " + std::strerror(errno));
    }

private:
    struct stat stat_() const
    {
        struct stat st {};
        if (::fstat(fd_, &st) != 0)
            throw Error("cannot stat " + path_.string() + ": " + std::strerror(errno));
        return st;
    }

    fs::path path_;
    int fd_ = -1;
};

// The instance's lock, taken before the disk's (no restore, data reset or
// start replaces userdata.img while it is held): Busy while a start (also
// before and between its runs), prepare or a snapshot operation holds it.
// Then a snapshot restore a crash interrupted is completed, as prepare and
// the snapshot operations do: the disk is the one the restore put in place,
// which a record made now is about.
InstanceLock lock_instance(const fs::path &instance)
{
    std::error_code ec;
    if (!fs::is_directory(instance, ec))
        throw Refused("the device has no storage yet: it is made at the first start");
    std::optional<InstanceLock> lock = InstanceLock::try_lock(instance);
    if (!lock)
        throw Busy("the device is in use: Android is running or starting on it, it is being prepared, or a "
                   "snapshot of it is taken or restored");
    snapshot_detail::recover_locked(instance);
    return std::move(*lock);
}

// What grow, retry and cancel hold while they work: the instance's lock,
// then the disk's (the members' order, which -Wreorder keeps)
struct [[nodiscard]] Locked {
    explicit Locked(const fs::path &instance) : lock(lock_instance(instance)), disk(instance / kUserdataImageName) {}
    InstanceLock lock;
    LockedDisk disk;
};

// The volume's bytes free for this user
std::uint64_t available_bytes(const fs::path &dir)
{
    struct statvfs v {};
    if (::statvfs(dir.c_str(), &v) != 0)
        throw Error("cannot read the free space of " + dir.string() + ": " + std::strerror(errno));
    return static_cast<std::uint64_t>(v.f_bavail) * static_cast<std::uint64_t>(v.f_frsize);
}

// A copy-on-write clone of from at to (which must not exist); false with
// errno where the file system cannot clone
bool clone_file(const fs::path &from, const fs::path &to)
{
#if defined(__APPLE__)
    return ::clonefile(from.c_str(), to.c_str(), 0) == 0;
#elif defined(__linux__)
    const int in = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0)
        return false;
    const int out = ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out < 0) {
        const int e = errno;
        ::close(in);
        errno = e;
        return false;
    }
    const bool ok = ::ioctl(out, FICLONE, in) == 0;
    const int e = errno;
    ::close(in);
    ::close(out);
    if (!ok)
        ::unlink(to.c_str());
    errno = e;
    return ok;
#else
    (void)from;
    (void)to;
    errno = ENOTSUP;
    return false;
#endif
}

bool clone_unsupported(int e)
{
    return e == ENOTSUP || e == EOPNOTSUPP || e == EXDEV || e == EINVAL || e == ENOTTY || e == ENOSYS;
}

// The image's /data is a dm-crypt device whose size its footer fixes
// (full-disk encryption, API 28): boot.json's kernel features
bool whole_disk_encryption(const std::optional<BootInputs> &b)
{
    return b && std::find(b->kernel_features.begin(), b->kernel_features.end(), "dm_crypt") !=
                    b->kernel_features.end();
}

// The image has no root access for the runtime's resize2fs: a Google Play
// image (its package's tag names playstore), which is a user build without
// su (runtime/README.md, Growing the userdata filesystem)
bool without_root(const std::optional<BootInputs> &b)
{
    if (!b)
        return false;
    // "system-images;<api>;<tag>;<abi>"
    const std::string &p = b->package;
    const std::size_t a = p.find(';');
    const std::size_t t = a == std::string::npos ? a : p.find(';', a + 1);
    const std::size_t e = t == std::string::npos ? t : p.find(';', t + 1);
    if (e == std::string::npos)
        return false;
    return p.substr(t + 1, e - t - 1).find("playstore") != std::string::npos;
}

std::optional<BootInputs> boot_inputs(const fs::path &instance)
{
    std::error_code ec;
    const fs::path boot = instance / kBootJsonName;
    if (!fs::is_regular_file(boot, ec))
        return std::nullopt;
    try {
        return BootInputs::load(boot);
    } catch (const Error &) {
        return std::nullopt;
    }
}

std::uint64_t uint_member(const json::Value &v, std::string_view key)
{
    const std::int64_t n = v.get_int(key, 0);
    if (n < 0)
        throw Error(std::string(kUserdataGrowName) + ": " + std::string(key) + " is negative");
    return static_cast<std::uint64_t>(n);
}

void write_record(const fs::path &instance, const UserdataGrow &g)
{
    json::Value o = json::Value::object();
    o.set("format", kUserdataGrowFormat);
    o.set("from_bytes", static_cast<std::int64_t>(g.from_bytes));
    o.set("to_bytes", static_cast<std::int64_t>(g.to_bytes));
    o.set("backup", g.backup);
    o.set("requested_at", g.requested_at);
    o.set("attempts", g.attempts);
    o.set("fs_bytes", static_cast<std::int64_t>(g.fs_bytes));
    o.set("resized", g.resized);
    o.set("error", g.error);
    o.set("reason", g.reason);
    io::write_file_atomic(instance / kUserdataGrowName, o.dump(2) + "\n");
}

void remove_quietly(const fs::path &p)
{
    std::error_code ec;
    fs::remove(p, ec);
}

// The runtime's record of the guest's overlays (<instance>/guest-cutout,
// "<overlays> userdata=<device>:<inode>", runtime/README.md) names the
// restored disk where it named the disk the clone replaced: the restored
// data has the overlays that were in effect at the grow, and a record of
// another file the runtime takes for a data reset's and drops
void keep_overlay_record(const fs::path &instance, const std::string &was, const std::string &now)
{
    const fs::path record = instance / "guest-cutout";
    std::error_code ec;
    if (!fs::is_regular_file(record, ec))
        return;
    std::string text;
    try {
        text = io::read_file(record, 1 << 16);
    } catch (const Error &) {
        return;
    }
    const std::string key = " userdata=" + was;
    const std::size_t at = text.find(key);
    const std::size_t end = at == std::string::npos ? at : at + key.size();
    if (at == std::string::npos || (end < text.size() && text[end] != '\n'))
        return;
    text.replace(at, key.size(), " userdata=" + now);
    try {
        io::write_file_atomic(record, text);
    } catch (const Error &) {
    }
}

UserdataState state_impl(const fs::path &instance)
{
    UserdataState s;
    const fs::path disk = instance / kUserdataImageName;
    struct stat st {};
    if (::stat(disk.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        s.exists = true;
        s.size = static_cast<std::uint64_t>(st.st_size);
        s.allocated = static_cast<std::uint64_t>(st.st_blocks) * 512u;
    }
    s.grow = read_userdata_grow(instance);
    std::error_code ec;
    if (s.grow && !s.grow->backup.empty())
        s.backup = fs::is_regular_file(instance / s.grow->backup, ec);
    const std::optional<BootInputs> boot = boot_inputs(instance);
    s.fixed = whole_disk_encryption(boot);
    s.no_root = without_root(boot);
    s.available = fs::is_directory(instance, ec) ? available_bytes(instance) : 0;
    if (s.exists) {
        // the guest may write the whole disk: its unallocated part counts
        // against the free space as the growth does
        std::uint64_t most = 0;
        if (!s.fixed && !s.no_root && s.allocated + s.available > kUserdataGrowMargin)
            most = s.allocated + s.available - kUserdataGrowMargin;
        most = std::min(most, kUserdataMaxBytes) / kUserdataGrowUnit * kUserdataGrowUnit;
        s.max_size = std::max(most, s.size);
    }
    return s;
}

std::uint64_t grow_impl(const fs::path &instance, std::uint64_t new_size, const GrowOptions &options)
{
    Locked locked(instance);
    LockedDisk &disk = locked.disk;
    const fs::path disk_path = instance / kUserdataImageName;
    const std::optional<BootInputs> boot = boot_inputs(instance);
    if (whole_disk_encryption(boot))
        throw Refused("this image encrypts its whole data disk, whose size cannot change");
    if (without_root(boot))
        throw Refused("this image has no root access (a Google Play image), which growing its filesystem needs");
    const std::uint64_t size = disk.size();
    if (new_size > kUserdataMaxBytes)
        throw Refused("the storage cannot be larger than " + bytes_text(kUserdataMaxBytes));
    const std::uint64_t target = round_up_mib(new_size);
    if (target <= size)
        throw Refused("storage can only grow: " + bytes_text(target) + " is not larger than " + bytes_text(size));
    const std::uint64_t available = available_bytes(instance);
    // what the guest can still write: the growth and the disk's
    // unallocated part (sparse)
    const std::uint64_t allocated = disk.allocated();
    const std::uint64_t need = (target > allocated ? target - allocated : 0) + options.margin;
    if (available < need)
        throw NoSpace("not enough free space: growing to " + bytes_text(target) + " needs " + bytes_text(need) +
                      " free (" + bytes_text(options.margin) + " of it kept free), " + bytes_text(available) +
                      " are");

    std::optional<UserdataGrow> had = read_userdata_grow(instance);
    UserdataGrow g;
    bool made_backup = false;
    if (had) {
        g = *had;
    } else {
        g.from_bytes = size;
        const fs::path backup = instance / kUserdataBackupName;
        remove_quietly(backup);   // a clone without a record is a leftover
        if (clone_file(disk_path, backup)) {
            g.backup = kUserdataBackupName;
            made_backup = true;
        } else if (!(options.no_backup && clone_unsupported(errno))) {
            throw Error("cannot keep a copy of " + disk_path.string() + " from before the grow: " +
                        std::strerror(errno));
        }
    }
    g.to_bytes = target;
    g.requested_at = static_cast<std::int64_t>(std::time(nullptr));
    // the tries start anew; fs_bytes and resized stay (cancel_size())
    g.attempts = 0;
    g.error.clear();
    g.reason.clear();
    try {
        // the record first: a disk that grew always has one
        write_record(instance, g);
        disk.resize(target);
    } catch (...) {
        if (!had) {
            remove_quietly(instance / kUserdataGrowName);
            if (made_backup)
                remove_quietly(instance / kUserdataBackupName);
        } else {
            try {
                write_record(instance, *had);
            } catch (const Error &) {
            }
        }
        throw;
    }
    return target;
}

void retry_impl(const fs::path &instance)
{
    const Locked locked(instance);
    std::optional<UserdataGrow> g = read_userdata_grow(instance);
    if (!g)
        throw Refused("no grow of the storage is pending");
    // fs_bytes and resized stay (cancel_size())
    g->attempts = 0;
    g->error.clear();
    g->reason.clear();
    write_record(instance, *g);
}

void cancel_impl(const fs::path &instance, bool restore)
{
    Locked locked(instance);
    LockedDisk &disk = locked.disk;
    const fs::path disk_path = instance / kUserdataImageName;
    std::optional<UserdataGrow> g = read_userdata_grow(instance);
    if (!g)
        return;
    std::error_code ec;
    if (restore) {
        const fs::path backup = g->backup.empty() ? fs::path() : instance / g->backup;
        if (backup.empty() || !fs::is_regular_file(backup, ec))
            throw Refused("there is no copy of the storage from before the grow");
        // the clone locked as well: it is the disk once renamed
        LockedDisk restored(backup);
        const std::string was = disk.identity();
        fs::rename(backup, disk_path, ec);
        if (ec)
            throw Error("cannot restore " + disk_path.string() + ": " + ec.message());
        keep_overlay_record(instance, was, restored.identity());
        remove_quietly(instance / kUserdataGrowName);
        return;
    }
    const std::uint64_t keep = g->cancel_size(disk.size());
    if (keep < disk.size())
        disk.resize(keep);
    if (!g->backup.empty())
        remove_quietly(instance / g->backup);
    remove_quietly(instance / kUserdataGrowName);
}

} // namespace

std::uint64_t UserdataGrow::cancel_size(std::uint64_t size) const
{
    // the filesystem is unmeasured since a resize2fs started: it may fill
    // the disk
    if (resized && fs_bytes == 0)
        return size;
    return std::min(size, std::max(from_bytes, round_up_mib(fs_bytes)));
}

std::optional<UserdataGrow> read_userdata_grow(const fs::path &instance)
{
    return as_error([&]() -> std::optional<UserdataGrow> {
        const fs::path file = instance / kUserdataGrowName;
        std::error_code ec;
        if (!fs::is_regular_file(file, ec))
            return std::nullopt;
        const json::Value v = json::parse(io::read_file(file, 1 << 16));
        if (!v.is_object() || v.get_int("format", 0) != kUserdataGrowFormat)
            throw Error(file.string() + ": not a grow record of format " + std::to_string(kUserdataGrowFormat));
        UserdataGrow g;
        g.from_bytes = uint_member(v, "from_bytes");
        g.to_bytes = uint_member(v, "to_bytes");
        g.backup = v.get_string("backup");
        g.requested_at = v.get_int("requested_at", 0);
        g.attempts = static_cast<int>(std::clamp<std::int64_t>(v.get_int("attempts", 0), 0, 1000));
        g.fs_bytes = uint_member(v, "fs_bytes");
        // a record from before the member: any try may have resized
        const json::Value *resized = v.find("resized");
        g.resized = resized ? v.get_bool("resized") : (g.attempts > 0 || g.fs_bytes > 0);
        g.error = v.get_string("error");
        g.reason = v.get_string("reason");
        if (g.backup.find('/') != std::string::npos || g.backup == "." || g.backup == "..")
            throw Error(file.string() + ": backup is not a file name");
        return g;
    });
}

UserdataState userdata_state(const fs::path &instance)
{
    return as_error([&] { return state_impl(instance); });
}

std::uint64_t grow_userdata(const fs::path &instance, std::uint64_t new_size, const GrowOptions &options)
{
    return as_error([&] { return grow_impl(instance, new_size, options); });
}

void retry_userdata_grow(const fs::path &instance)
{
    as_error([&] { retry_impl(instance); });
}

void cancel_userdata_grow(const fs::path &instance, bool restore)
{
    as_error([&] { cancel_impl(instance, restore); });
}

void forget_userdata_grow(const fs::path &instance)
{
    as_error([&] {
        std::optional<UserdataGrow> g;
        try {
            g = read_userdata_grow(instance);
        } catch (const Error &) {
        }
        if (g && !g->backup.empty())
            remove_quietly(instance / g->backup);
        remove_quietly(instance / kUserdataBackupName);
        remove_quietly(instance / kUserdataGrowName);
    });
}

} // namespace van::images
