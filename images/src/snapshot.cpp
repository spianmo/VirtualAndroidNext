// SPDX-License-Identifier: GPL-2.0-or-later
//
// Snapshots of an instance's storage (images/README.md, "Snapshots").
#include "van/images/snapshot.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <random>
#include <system_error>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/attr.h>
#include <sys/clonefile.h>
#elif defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif

#include "errors.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "snapshot_swap.hpp"
#include "van/images.h"
#include "van/images/prepare.hpp"
#include "van/images/userdata.hpp"

namespace van::images {

namespace fs = std::filesystem;
using namespace snapshot_detail;

namespace {

constexpr const char *kPartialPrefix = ".partial-";
constexpr const char *kRestorePrefix = ".restore-";
constexpr const char *kDeletingPrefix = ".deleting-";
constexpr const char *kCutoutRecord = "guest-cutout";

// A system call's failure (with_disk_full() makes a full volume's DiskFull)
[[noreturn]] void sys_fail(const std::string &what, const fs::path &p, int e)
{
    throw io::SysError(what + " " + p.string() + ": " + std::strerror(e), e);
}

bool no_space(int e)
{
    return e == ENOSPC || e == EDQUOT;
}

// An operation whose failure on a full volume (ENOSPC, EDQUOT: of a system
// call here, of the file helpers' or of std::filesystem's) is DiskFull
template <class Fn> decltype(auto) with_disk_full(Fn &&fn)
{
    try {
        return std::forward<Fn>(fn)();
    } catch (const io::SysError &e) {
        if (no_space(e.code()))
            throw DiskFull(e.what());
        throw;
    } catch (const fs::filesystem_error &e) {
        if (e.code() == std::errc::no_space_on_device || e.code() == std::error_condition(EDQUOT, std::generic_category()))
            throw DiskFull(e.what());
        throw;
    }
}

bool starts_with(const std::string &s, const char *prefix)
{
    return s.rfind(prefix, 0) == 0;
}

bool ends_with(const std::string &s, std::string_view suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// A regular file (not following a symbolic link)
bool is_file(const fs::path &p)
{
    struct stat st;
    return ::lstat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool present(const fs::path &p)
{
    struct stat st;
    return ::lstat(p.c_str(), &st) == 0;
}

void sync_dir(const fs::path &dir)
{
    int fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)::fsync(fd);
        ::close(fd);
    }
}

void remove_tree(const fs::path &p)
{
    std::error_code ec;
    fs::remove_all(p, ec);
}

// An id: a letter or digit first, then letters, digits and '-'; at most 64
bool valid_id(std::string_view id)
{
    if (id.empty() || id.size() > 64 || !std::isalnum(static_cast<unsigned char>(id.front())))
        return false;
    return std::all_of(id.begin(), id.end(),
                       [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-'; });
}

bool valid_utf8(std::string_view s)
{
    std::size_t i = 0;
    while (i < s.size()) {
        auto c = static_cast<unsigned char>(s[i]);
        std::size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!n || i + n > s.size() || (n == 2 && c < 0xc2))
            return false;
        std::uint32_t cp = n == 1 ? c : c & (0x7f >> n);
        for (std::size_t k = 1; k < n; k++) {
            auto d = static_cast<unsigned char>(s[i + k]);
            if ((d >> 6) != 2)
                return false;
            cp = (cp << 6) | (d & 0x3f);
        }
        if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10ffff)) ||
            (cp >= 0xd800 && cp <= 0xdfff))
            return false;
        i += n;
    }
    return true;
}

std::string checked_name(std::string_view name)
{
    if (name.size() > kSnapshotNameMax)
        throw Error("a snapshot name has at most " + std::to_string(kSnapshotNameMax) + " bytes");
    if (!valid_utf8(name))
        throw Error("a snapshot name must be UTF-8");
    for (char c : name)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f)
            throw Error("a snapshot name cannot hold control characters");
    if (name.find_first_not_of(' ') == std::string_view::npos)
        throw Error("a snapshot name cannot be empty");
    return std::string(name);
}

fs::path snapshots_dir(const fs::path &instance)
{
    return instance / kSnapshotsDirName;
}

fs::path snapshot_dir(const fs::path &instance, std::string_view id)
{
    if (!valid_id(id))
        throw NoSuchSnapshot("no snapshot " + std::string(id));
    return snapshots_dir(instance) / std::string(id);
}

// "<UTC yyyymmdd-hhmmss>-<milliseconds>-<4 hex>": ids sort by time
std::string new_id(const fs::path &instance, std::chrono::system_clock::time_point now)
{
    std::random_device rd;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    std::time_t secs = static_cast<std::time_t>(ms / 1000);
    std::tm tm{};
    gmtime_r(&secs, &tm);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    for (int attempt = 0; attempt < 16; attempt++) {
        char id[48];
        std::snprintf(id, sizeof id, "%s-%03d-%04x", stamp, int(ms % 1000), static_cast<unsigned>(rd() & 0xffff));
        if (!present(snapshots_dir(instance) / id) &&
            !present(snapshots_dir(instance) / (kPartialPrefix + std::string(id))))
            return id;
    }
    throw Error("no free snapshot id");
}

struct Identity {
    std::string store_id, package;
    int revision = 0;
};

// The instance's image as its boot.json names it
Identity instance_identity(const fs::path &instance)
{
    fs::path file = instance / kBootJsonName;
    if (!is_file(file))
        throw Error("the instance " + instance.string() + " has not been prepared (no boot.json)");
    json::Value v = json::parse(io::read_file(file, 16 << 20));
    const json::Value *image = v.find("image");
    if (!image || !image->is_object())
        throw Error(file.string() + " names no image");
    Identity id;
    id.store_id = image->get_string("store_id");
    id.package = image->get_string("package");
    id.revision = int(image->get_int("revision"));
    if (id.store_id.empty() || id.revision <= 0)
        throw Error(file.string() + " names no image store id and revision");
    return id;
}

std::string instance_serial(const fs::path &instance)
{
    fs::path file = instance / kInstanceJsonName;
    if (!is_file(file))
        return {};
    try {
        return json::parse(io::read_file(file, 1 << 20)).get_string("serial");
    } catch (const Error &) {
        return {};
    }
}

class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    int get() const { return fd_; }

private:
    int fd_;
};

// snapshot_detail::copy_sparse()
void copy_sparse_impl(const fs::path &from, const fs::path &to, const Progress &progress, std::string_view stage,
                 std::uint64_t done_before, std::uint64_t total)
{
    Fd in(::open(from.c_str(), O_RDONLY | O_CLOEXEC));
    if (in.get() < 0)
        sys_fail("cannot open", from, errno);
    struct stat st;
    if (::fstat(in.get(), &st) != 0)
        sys_fail("cannot stat", from, errno);
    Fd out(::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777));
    if (out.get() < 0)
        sys_fail("cannot create", to, errno);
    const off_t size = st.st_size;
    if (::ftruncate(out.get(), size) != 0)
        sys_fail("cannot resize", to, errno);
    std::vector<unsigned char> buf(1 << 20);
    off_t pos = 0;
    while (pos < size) {
        off_t data = ::lseek(in.get(), pos, SEEK_DATA);
        off_t hole = size;
        if (data < 0) {
            if (errno == ENXIO)
                break;  // only a hole up to the end
            if (errno != EINVAL)
                sys_fail("cannot seek in", from, errno);
            data = pos;  // no SEEK_DATA: every byte counts
        } else {
            hole = ::lseek(in.get(), data, SEEK_HOLE);
            if (hole < 0 || hole > size)
                hole = size;
        }
        for (off_t off = data; off < hole;) {
            std::size_t n = std::size_t(std::min<off_t>(off_t(buf.size()), hole - off));
            ssize_t got = ::pread(in.get(), buf.data(), n, off);
            if (got < 0) {
                if (errno == EINTR)
                    continue;
                sys_fail("cannot read", from, errno);
            }
            if (got == 0)
                break;
            for (std::size_t b = 0; b < std::size_t(got); b += 4096) {
                std::size_t len = std::min<std::size_t>(4096, std::size_t(got) - b);
                if (io::all_zero(buf.data() + b, len))
                    continue;
                for (std::size_t w = 0; w < len;) {
                    ssize_t put = ::pwrite(out.get(), buf.data() + b + w, len - w, off + off_t(b + w));
                    if (put < 0) {
                        if (errno == EINTR)
                            continue;
                        sys_fail("cannot write", to, errno);
                    }
                    w += std::size_t(put);
                }
            }
            off += got;
            report(progress, stage, done_before + std::uint64_t(off), total);
        }
        pos = hole;
    }
    if (::fsync(out.get()) != 0)
        sys_fail("cannot sync", to, errno);
}

// A clone of `from` at `to` (which must not exist) where the file system
// makes one, else a sparse copy; true for a clone
bool clone_or_copy(const fs::path &from, const fs::path &to, const Progress &progress, std::string_view stage,
                   std::uint64_t done_before, std::uint64_t total)
{
#if defined(__APPLE__)
    if (::clonefile(from.c_str(), to.c_str(), CLONE_NOFOLLOW) == 0)
        return true;
    int e = errno;
    if (e != ENOTSUP && e != EXDEV && e != ENOSYS)
        sys_fail("cannot clone " + from.string() + " to", to, e);
#elif defined(__linux__)
    {
        Fd in(::open(from.c_str(), O_RDONLY | O_CLOEXEC));
        if (in.get() < 0)
            sys_fail("cannot open", from, errno);
        struct stat st;
        if (::fstat(in.get(), &st) != 0)
            sys_fail("cannot stat", from, errno);
        Fd out(::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777));
        if (out.get() < 0)
            sys_fail("cannot create", to, errno);
        if (::ioctl(out.get(), FICLONE, in.get()) == 0) {
            // durable before the manifest or the journal names it, as a copy is
            if (::fsync(out.get()) != 0)
                sys_fail("cannot sync", to, errno);
            return true;
        }
        int e = errno;
        if (e != EOPNOTSUPP && e != ENOTTY && e != EXDEV && e != EINVAL && e != ENOSYS && e != EPERM)
            sys_fail("cannot clone " + from.string() + " to", to, e);
    }
    ::unlink(to.c_str());
#endif
    copy_sparse_impl(from, to, progress, stage, done_before, total);
    return false;
}

std::uint64_t allocated_of(const fs::path &p)
{
    struct stat st;
    if (::lstat(p.c_str(), &st) != 0)
        return 0;
    return std::uint64_t(st.st_blocks) * 512;
}

// The bytes of a file no other file shares (APFS); -1 where the system
// does not tell
std::int64_t private_bytes_of([[maybe_unused]] const fs::path &p)
{
#if defined(__APPLE__)
    struct attrlist al{};
    al.bitmapcount = ATTR_BIT_MAP_COUNT;
    al.commonattr = ATTR_CMN_RETURNED_ATTRS;
    al.forkattr = ATTR_CMNEXT_PRIVATESIZE;
    struct __attribute__((packed)) {
        std::uint32_t length;
        attribute_set_t returned;
        off_t private_size;
    } buf{};
    if (::getattrlist(p.c_str(), &al, &buf, sizeof buf, FSOPT_ATTR_CMN_EXTENDED | FSOPT_NOFOLLOW) != 0)
        return -1;
    if (!(buf.returned.forkattr & ATTR_CMNEXT_PRIVATESIZE))
        return -1;
    return std::int64_t(buf.private_size);
#else
    return -1;
#endif
}

json::Value manifest_json(const Snapshot &s)
{
    json::Value o = json::Value::object();
    o.set("format", kSnapshotFormat);
    o.set("id", s.id);
    o.set("name", s.name);
    o.set("created", static_cast<long long>(s.created));
    json::Value image = json::Value::object();
    image.set("store_id", s.store_id);
    image.set("revision", s.revision);
    image.set("package", s.package);
    o.set("image", std::move(image));
    o.set("serial", s.serial);
    o.set("creator", s.creator);
    o.set("images_api", s.images_api);
    o.set("cloned", s.cloned);
    json::Value files = json::Value::array();
    for (const auto &f : s.files) {
        json::Value e = json::Value::object();
        e.set("name", f.name);
        e.set("size", static_cast<unsigned long long>(f.size));
        e.set("allocated", static_cast<unsigned long long>(f.allocated));
        files.push(std::move(e));
    }
    o.set("files", std::move(files));
    return o;
}

Snapshot load_manifest(const fs::path &dir)
{
    fs::path file = dir / kSnapshotManifestName;
    json::Value v = json::parse(io::read_file(file, 1 << 20));
    if (v.get_int("format") != kSnapshotFormat)
        throw Error(file.string() + ": not a snapshot manifest of format " + std::to_string(kSnapshotFormat));
    Snapshot s;
    s.dir = dir;
    s.id = v.get_string("id");
    if (s.id != dir.filename().string())
        throw Error(file.string() + ": its id is not its directory's name");
    s.name = v.get_string("name");
    s.created = v.get_int("created");
    if (const json::Value *image = v.find("image"); image && image->is_object()) {
        s.store_id = image->get_string("store_id");
        s.revision = int(image->get_int("revision"));
        s.package = image->get_string("package");
    }
    s.serial = v.get_string("serial");
    s.creator = v.get_string("creator");
    s.images_api = int(v.get_int("images_api"));
    s.cloned = v.get_bool("cloned");
    const json::Value *files = v.find("files");
    if (!files || !files->is_array())
        throw Error(file.string() + ": no files");
    const auto &names = snapshot_file_names();
    for (const auto &e : files->items()) {
        SnapshotFile f;
        f.name = e.get_string("name");
        if (std::find(names.begin(), names.end(), f.name) == names.end())
            throw Error(file.string() + ": a file the snapshot cannot hold: " + f.name);
        f.size = std::uint64_t(e.get_int("size"));
        f.allocated = std::uint64_t(e.get_int("allocated"));
        s.files.push_back(std::move(f));
    }
    if (std::none_of(s.files.begin(), s.files.end(), [](const SnapshotFile &f) { return f.name == "userdata.img"; }))
        throw Error(file.string() + ": no userdata.img");
    if (s.store_id.empty() || s.revision <= 0)
        throw Error(file.string() + ": no image store id and revision");
    return s;
}

Snapshot find_snapshot(const fs::path &instance, std::string_view id)
{
    fs::path dir = snapshot_dir(instance, id);
    if (!is_file(dir / kSnapshotManifestName))
        throw NoSuchSnapshot("no snapshot " + std::string(id) + " in " + instance.string());
    return load_manifest(dir);
}

// The device's files from before a restore in its staging directory
// (<name>.old, removed-<name>)
std::vector<fs::path> earlier_files(const fs::path &staging)
{
    std::vector<fs::path> out;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(staging, ec)) {
        std::string n = e.path().filename().string();
        if (ends_with(n, ".old") || starts_with(n, "removed-"))
            out.push_back(e.path());
    }
    return out;
}

// The end of a restore whose swap is done or undone: the device's earlier
// files first, then the journal, then the staging directory (so a staging
// directory without a journal never holds earlier files)
void finish_staging(const fs::path &staging)
{
    for (const auto &p : earlier_files(staging))
        ::unlink(p.c_str());
    sync_dir(staging);
    ::unlink((staging / kJournalName).c_str());
    sync_dir(staging);
    remove_tree(staging);
}

// The snapshot a restore can take: of the instance's image and revision,
// its files there with their manifest's lengths
Snapshot restorable(const fs::path &instance, std::string_view id)
{
    Snapshot s = find_snapshot(instance, id);
    Identity identity = instance_identity(instance);
    if (identity.store_id != s.store_id || identity.revision != s.revision)
        throw OtherImage("the snapshot " + s.id + " is of " + s.store_id + " r" + std::to_string(s.revision) +
                         ", the instance runs " + identity.store_id + " r" + std::to_string(identity.revision));
    for (const auto &f : s.files) {
        fs::path p = s.dir / f.name;
        if (!is_file(p))
            throw Error("the snapshot " + s.id + " is damaged: " + f.name + " is missing");
        std::uint64_t size = std::uint64_t(fs::file_size(p));
        if (size != f.size)
            throw Error("the snapshot " + s.id + " is damaged: " + f.name + " has " + std::to_string(size) +
                        " bytes, its manifest " + std::to_string(f.size));
    }
    return s;
}

} // namespace

// Under the lock: what interrupted operations left in snapshots/ (an
// unfinished create or delete, a restore before its swap: removed; a
// restore in its swap: completed)
void snapshot_detail::recover_locked(const fs::path &instance)
{
    fs::path dir = snapshots_dir(instance);
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
        return;
    std::vector<fs::path> entries;
    for (const auto &e : fs::directory_iterator(dir, ec))
        entries.push_back(e.path());
    for (const auto &p : entries) {
        std::string n = p.filename().string();
        if (starts_with(n, kPartialPrefix) || starts_with(n, kDeletingPrefix)) {
            remove_tree(p);
        } else if (starts_with(n, kRestorePrefix)) {
            fs::path journal = p / kJournalName;
            if (is_file(journal)) {
                RestoreJournal j = RestoreJournal::from_json(io::read_file(journal, 1 << 20));
                swap_in(instance, p, j, rename_file);
                sync_dir(instance);
                finish_staging(p);
            } else if (auto earlier = earlier_files(p); !earlier.empty()) {
                // no restore leaves this: kept, and nothing is done
                throw Error("the restore's directory " + p.string() + " holds the device's earlier file " +
                            earlier.front().filename().string() +
                            " but no journal: it is kept, and the instance cannot be used until it is removed");
            } else {
                remove_tree(p);  // a restore before its swap: its clones
            }
        }
    }
}

namespace {

InstanceLock lock_or_refuse(const fs::path &instance, const char *what)
{
    std::error_code ec;
    if (!fs::is_directory(instance, ec))
        throw Error("no instance directory " + instance.string());
    auto lock = InstanceLock::try_lock(instance);
    if (!lock)
        throw InUse(std::string("cannot ") + what + ": the instance " + instance.filename().string() +
                    " is in use (its guest runs, or another snapshot operation, a prepare or a storage resize)");
    return std::move(*lock);
}

// A grow of the userdata disk waits for the next boot (userdata.hpp): its
// record and clone are of the disk as it is now, which a snapshot would
// take without them and a restore would replace under them
void refuse_pending_grow(const fs::path &instance, const char *what)
{
    if (present(instance / kUserdataGrowName))
        throw Refused(std::string("cannot ") + what +
                      ": a storage resize is pending: try again once it has applied (at a start, after a retry "
                      "where the runtime gave up on it) or has been cancelled");
}

// The lock of a create or a restore, then the refusal of a pending grow,
// in this order: a grow holds the lock while it writes its record, so
// under the lock none starts between the check and the work
InstanceLock lock_unless_growing(const fs::path &instance, const char *what)
{
    InstanceLock lock = lock_or_refuse(instance, what);
    refuse_pending_grow(instance, what);
    return lock;
}

Snapshot create_impl(const fs::path &instance_in, const SnapshotOptions &options, const Progress &progress)
{
    const fs::path instance = fs::absolute(instance_in);
    std::string name = options.name.empty() ? std::string() : checked_name(options.name);
    const InstanceLock lock = lock_unless_growing(instance, "take a snapshot");
    recover_locked(instance);
    Identity identity = instance_identity(instance);
    if (!is_file(instance / "userdata.img"))
        throw Error("the instance " + instance.filename().string() + " has no userdata.img");

    Snapshot s;
    const auto now = std::chrono::system_clock::now();
    s.id = new_id(instance, now);
    s.name = name.empty() ? s.id : name;
    s.created = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    s.store_id = identity.store_id;
    s.revision = identity.revision;
    s.package = identity.package;
    s.serial = instance_serial(instance);
    s.creator = options.creator;
    s.images_api = VAN_IMG_API_VERSION;
    s.cloned = true;

    std::vector<fs::path> sources;
    std::uint64_t total = 0;
    for (const auto &n : snapshot_file_names()) {
        fs::path p = instance / n;
        if (!is_file(p))
            continue;
        sources.push_back(p);
        total += std::uint64_t(fs::file_size(p));
    }

    fs::path dir = snapshots_dir(instance);
    fs::create_directories(dir);
    fs::path partial = dir / (kPartialPrefix + s.id);
    fs::create_directory(partial);
    try {
        std::uint64_t done = 0;
        report(progress, "snapshot", 0, total);
        for (const auto &src : sources) {
            fs::path dst = partial / src.filename();
            std::uint64_t size = std::uint64_t(fs::file_size(src));
            bool cloned = clone_or_copy(src, dst, progress, "snapshot", done, total);
            s.cloned = s.cloned && cloned;
            done += size;
            report(progress, "snapshot", done, total);
            s.files.push_back({src.filename().string(), size, allocated_of(dst)});
        }
        io::write_file_atomic(partial / kSnapshotManifestName, manifest_json(s).dump(2) + "\n");
        sync_dir(partial);
        fs::path final_dir = dir / s.id;
        if (::rename(partial.c_str(), final_dir.c_str()) != 0)
            sys_fail("cannot rename " + partial.string() + " to", final_dir, errno);
        sync_dir(dir);
        s.dir = final_dir;
    } catch (...) {
        remove_tree(partial);
        throw;
    }
    return s;
}

void restore_impl(const fs::path &instance_in, std::string_view id, const Progress &progress, const Renamer &mv)
{
    const fs::path instance = fs::absolute(instance_in);
    const InstanceLock lock = lock_unless_growing(instance, "restore a snapshot");
    recover_locked(instance);
    Snapshot s = restorable(instance, id);
    const std::uint64_t total = s.size();

    fs::path staging = snapshots_dir(instance) / (kRestorePrefix + s.id);
    remove_tree(staging);
    fs::create_directory(staging);
    RestoreJournal journal;
    journal.id = s.id;
    try {
        std::uint64_t done = 0;
        report(progress, "restore", 0, total);
        for (const auto &f : s.files) {
            fs::path dst = staging / f.name;
            clone_or_copy(s.dir / f.name, dst, progress, "restore", done, total);
            done += f.size;
            report(progress, "restore", done, total);
            journal.files.push_back({f.name});
        }
        // the instance's files the snapshot does not have, and the cutout
        // record of the userdata replaced
        for (const auto &n : snapshot_file_names())
            if (std::none_of(s.files.begin(), s.files.end(), [&](const SnapshotFile &f) { return f.name == n; }))
                journal.remove.push_back(n);
        journal.remove.push_back(kCutoutRecord);
        // (the last progress call above is the last moment a cancel leaves
        // the instance as it was)
        io::write_file_atomic(staging / kJournalName, journal.to_json());
        sync_dir(staging);
    } catch (...) {
        remove_tree(staging);
        throw;
    }
    // committed: the swap completes; a failure in it is undone (the
    // journal goes with the staging), one that cannot be undone keeps the
    // journal for the next prepare or snapshot operation, as a crash does
    try {
        swap_in(instance, staging, journal, mv);
    } catch (const SwapIncomplete &) {
        throw;
    } catch (...) {
        finish_staging(staging);
        throw;
    }
    sync_dir(instance);
    finish_staging(staging);
}

} // namespace

const std::vector<std::string> &snapshot_file_names()
{
    static const std::vector<std::string> names = {"userdata.img", "cache.img", "metadata.img", kInstanceJsonName};
    return names;
}

std::optional<InstanceLock> InstanceLock::try_lock(const fs::path &instance)
{
    fs::path p = instance / kInstanceLockName;
    int fd;
    do {
        fd = ::open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
        sys_fail("cannot open", p, errno);
    int rc;
    do {
        rc = ::flock(fd, LOCK_EX | LOCK_NB);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0) {
        int e = errno;
        ::close(fd);
        if (e == EWOULDBLOCK)
            return std::nullopt;
        sys_fail("cannot lock", p, e);
    }
    return InstanceLock(fd);
}

InstanceLock::InstanceLock(InstanceLock &&o) noexcept : fd_(o.fd_) { o.fd_ = -1; }

InstanceLock &InstanceLock::operator=(InstanceLock &&o) noexcept
{
    if (this != &o) {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = o.fd_;
        o.fd_ = -1;
    }
    return *this;
}

InstanceLock::~InstanceLock()
{
    if (fd_ >= 0)
        ::close(fd_);
}

std::uint64_t Snapshot::size() const
{
    std::uint64_t n = 0;
    for (const auto &f : files)
        n += f.size;
    return n;
}

std::uint64_t Snapshot::allocated() const
{
    std::uint64_t n = 0;
    for (const auto &f : files)
        n += f.allocated;
    return n;
}

Snapshot create_snapshot(const fs::path &instance, const SnapshotOptions &options, const Progress &progress)
{
    return as_error([&] { return with_disk_full([&] { return create_impl(instance, options, progress); }); });
}

std::vector<Snapshot> list_snapshots(const fs::path &instance, std::vector<std::string> *problems)
{
    return as_error([&] {
        std::vector<Snapshot> out;
        fs::path dir = snapshots_dir(instance);
        std::error_code ec;
        if (!fs::is_directory(dir, ec))
            return out;
        for (const auto &e : fs::directory_iterator(dir)) {
            std::string n = e.path().filename().string();
            if (n.empty() || n.front() == '.' || !e.is_directory(ec))
                continue;
            try {
                if (!valid_id(n))
                    throw Error(e.path().string() + ": not a snapshot id");
                out.push_back(load_manifest(e.path()));
            } catch (const Error &x) {
                if (problems)
                    problems->push_back(x.what());
            }
        }
        std::sort(out.begin(), out.end(), [](const Snapshot &a, const Snapshot &b) {
            return a.created != b.created ? a.created > b.created : a.id > b.id;
        });
        return out;
    });
}

void restore_snapshot(const fs::path &instance, std::string_view id, const Progress &progress)
{
    as_error([&] { with_disk_full([&] { restore_impl(instance, id, progress, rename_file); }); });
}

void snapshot_detail::restore_snapshot_with(const fs::path &instance, std::string_view id, const Progress &progress,
                                            const Renamer &rename)
{
    as_error([&] { with_disk_full([&] { restore_impl(instance, id, progress, rename); }); });
}

void check_snapshot(const fs::path &instance, std::string_view id)
{
    as_error([&] {
        const fs::path dir = fs::absolute(instance);
        refuse_pending_grow(dir, "restore a snapshot");
        (void)restorable(dir, id);
    });
}

void rename_snapshot(const fs::path &instance, std::string_view id, std::string_view name)
{
    as_error([&] {
        with_disk_full([&] {
            std::string checked = checked_name(name);
            Snapshot s = find_snapshot(fs::absolute(instance), id);
            s.name = checked;
            io::write_file_atomic(s.dir / kSnapshotManifestName, manifest_json(s).dump(2) + "\n");
        });
    });
}

void delete_snapshot(const fs::path &instance, std::string_view id)
{
    as_error([&] {
        fs::path dir = snapshot_dir(fs::absolute(instance), id);
        if (!present(dir))
            throw NoSuchSnapshot("no snapshot " + std::string(id) + " in " + instance.string());
        std::random_device rd;
        char suffix[16];
        std::snprintf(suffix, sizeof suffix, "-%08x", static_cast<unsigned>(rd()));
        fs::path gone = dir.parent_path() / (kDeletingPrefix + std::string(id) + suffix);
        if (::rename(dir.c_str(), gone.c_str()) != 0)
            sys_fail("cannot delete", dir, errno);
        sync_dir(dir.parent_path());
        std::error_code ec;
        fs::remove_all(gone, ec);
        if (ec)
            throw Error("cannot delete " + gone.string() + ": " + ec.message());
    });
}

SnapshotUsage snapshot_usage(const fs::path &instance, std::string_view id)
{
    return as_error([&] {
        Snapshot s = find_snapshot(fs::absolute(instance), id);
        SnapshotUsage u;
        std::int64_t priv = 0;
        for (const auto &f : s.files) {
            fs::path p = s.dir / f.name;
            u.allocated += allocated_of(p);
            std::int64_t b = s.cloned ? private_bytes_of(p) : std::int64_t(allocated_of(p));
            priv = (priv < 0 || b < 0) ? -1 : priv + b;
        }
        u.private_bytes = priv;
        return u;
    });
}

void finish_interrupted_restore(const fs::path &instance_in)
{
    as_error([&] {
        const fs::path instance = fs::absolute(instance_in);
        fs::path dir = snapshots_dir(instance);
        std::error_code ec;
        if (!fs::is_directory(dir, ec))
            return;
        bool pending = false;
        for (const auto &e : fs::directory_iterator(dir, ec))
            if (starts_with(e.path().filename().string(), kRestorePrefix) && is_file(e.path() / kJournalName))
                pending = true;
        if (!pending)
            return;
        auto lock = InstanceLock::try_lock(instance);
        if (!lock)
            throw InUse("the instance " + instance.filename().string() + " is in use (a snapshot is restored)");
        with_disk_full([&] { recover_locked(instance); });
    });
}

// ---- the swap (snapshot_swap.hpp) ----

namespace snapshot_detail {

std::string RestoreJournal::to_json() const
{
    json::Value o = json::Value::object();
    o.set("format", 1);
    o.set("snapshot", id);
    json::Value fl = json::Value::array();
    for (const auto &f : files) {
        json::Value e = json::Value::object();
        e.set("name", f.name);
        fl.push(std::move(e));
    }
    o.set("files", std::move(fl));
    json::Value rm = json::Value::array();
    for (const auto &n : remove)
        rm.push(n);
    o.set("remove", std::move(rm));
    return o.dump(2) + "\n";
}

RestoreJournal RestoreJournal::from_json(std::string_view text)
{
    json::Value v = json::parse(text);
    if (v.get_int("format") != 1)
        throw Error("a restore journal of another format");
    RestoreJournal j;
    j.id = v.get_string("snapshot");
    const auto &names = snapshot_file_names();
    auto allowed = [&](const std::string &n) {
        return n == kCutoutRecord || std::find(names.begin(), names.end(), n) != names.end();
    };
    for (const auto &e : v.at("files").items()) {
        RestoreEntry r;
        r.name = e.get_string("name");  // (other members, e.g. an earlier format's file ids, are ignored)
        if (!allowed(r.name))
            throw Error("a restore journal names " + r.name);
        j.files.push_back(std::move(r));
    }
    for (const auto &e : v.at("remove").items()) {
        if (!allowed(e.as_string()))
            throw Error("a restore journal names " + e.as_string());
        j.remove.push_back(e.as_string());
    }
    if (j.files.empty())
        throw Error("a restore journal without files");
    return j;
}

void copy_sparse(const fs::path &from, const fs::path &to, const Progress &progress, std::string_view stage,
                 std::uint64_t done_before, std::uint64_t total)
{
    copy_sparse_impl(from, to, progress, stage, done_before, total);
}

void rename_file(const fs::path &from, const fs::path &to)
{
    if (::rename(from.c_str(), to.c_str()) != 0)
        sys_fail("cannot rename " + from.string() + " to", to, errno);
}

namespace {

enum class Step { Pending, Between, Done };

// Where a restored file is in the swap, from the files there are (not
// their identities, which a copy of the instance or another mount changes).
// The journal is written once every clone is in the staging directory, and
// a file's swap is two renames (the instance's file, where it has one, to
// <name>.old; the clone into the instance), which its undo reverses:
//   the clone  <name>.old  the instance's  step
//   yes        no          yes or no       Pending
//   yes        yes         no              Between
//   no         yes or no   yes             Done
// No swap or undo leaves anything else (a file in neither place, or in all
// three): Error, and nothing is renamed.
Step step_of(const fs::path &instance, const fs::path &staging, const RestoreJournal &j, const std::string &name)
{
    const bool fresh = present(staging / name), old = present(staging / (name + ".old")),
               live = present(instance / name);
    if (fresh && !old)
        return Step::Pending;
    if (fresh && !live)
        return Step::Between;
    if (!fresh && live)
        return Step::Done;
    throw Error("the restore of " + j.id + " cannot be completed: " + name +
                (fresh ? " is in the instance, in " + staging.string() + " and as its " + name + ".old"
                       : " is neither in the instance nor in " + staging.string()) +
                "; nothing was renamed, and " + staging.string() + " is kept with the device's earlier files");
}

void undo(const fs::path &instance, const fs::path &staging, const RestoreJournal &j, const Renamer &mv)
{
    for (auto n = j.remove.rbegin(); n != j.remove.rend(); ++n) {
        fs::path moved = staging / ("removed-" + *n);
        if (present(moved) && !present(instance / *n))
            mv(moved, instance / *n);
    }
    for (auto f = j.files.rbegin(); f != j.files.rend(); ++f) {
        fs::path live = instance / f->name, fresh = staging / f->name, old = staging / (f->name + ".old");
        switch (step_of(instance, staging, j, f->name)) {
        case Step::Done:
            mv(live, fresh);
            if (present(old))
                mv(old, live);
            break;
        case Step::Between: mv(old, live); break;
        case Step::Pending: break;
        }
    }
}

} // namespace

void swap_in(const fs::path &instance, const fs::path &staging, const RestoreJournal &j, const Renamer &mv)
{
    std::vector<Step> steps;
    for (const auto &f : j.files)
        steps.push_back(step_of(instance, staging, j, f.name));  // before any rename
    try {
        for (std::size_t i = 0; i < j.files.size(); i++) {
            const std::string &n = j.files[i].name;
            fs::path live = instance / n, fresh = staging / n, old = staging / (n + ".old");
            if (steps[i] == Step::Done)
                continue;  // in place (an earlier swap's)
            if (steps[i] == Step::Pending && present(live))
                mv(live, old);
            mv(fresh, live);
        }
        for (const auto &n : j.remove)
            if (present(instance / n))
                mv(instance / n, staging / ("removed-" + n));
    } catch (const std::exception &e) {
        std::string first = e.what();
        try {
            undo(instance, staging, j, mv);
        } catch (const std::exception &u) {
            throw SwapIncomplete("the restore of " + j.id + " failed (" + first + ") and could not be undone (" +
                                 u.what() + "); the next prepare or snapshot operation completes it");
        }
        throw;
    }
}

} // namespace snapshot_detail

} // namespace van::images
