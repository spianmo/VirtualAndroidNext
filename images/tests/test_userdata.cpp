// SPDX-License-Identifier: GPL-2.0-or-later
//
// The userdata disk's growth (userdata.hpp) on prepared synthetic instances:
// the grow, its refusals, the rounding, the sparse file, the pending record,
// the clone, retry, cancel and restore, the disk's lock, a data reset, and
// the C API's codes.
#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/clonefile.h>
#elif defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif

#include "check.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "testutil.hpp"
#include "van/images.h"
#include "van/images/hash.hpp"
#include "van/images/install.hpp"
#include "van/images/prepare.hpp"
#include "van/images/profile.hpp"
#include "van/images/userdata.hpp"

using namespace van::images;
namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t kMiB = 1ull << 20;

const ProfileSet &profiles()
{
    static ProfileSet set = ProfileSet::load_dir(vt::profiles_dir());
    return set;
}

// An instance of a synthetic image, prepared with a userdata of mib MiB
fs::path instance(const std::string &name, vt::Layout layout = vt::Layout::Api37, std::uint64_t mib = 64)
{
    fs::path dir = vt::scratch(name);
    fs::path zip = dir / "a.zip";
    vt::write_zip(zip, vt::stock_image(layout));
    InstallRequest req;
    req.source = zip;
    req.store = dir / "store";
    req.profiles = &profiles();
    req.expected_sha1 = sha1_file(zip);
    req.expected_size = fs::file_size(zip);
    InstallResult inst = install(req);
    PrepareSettings s;
    s.userdata_mib = mib;
    prepare(inst.dir, dir / "vm", profiles(), s);
    return dir / "vm";
}

std::uint64_t allocated(const fs::path &p)
{
    struct stat st {};
    CHECK(::stat(p.c_str(), &st) == 0);
    return static_cast<std::uint64_t>(st.st_blocks) * 512u;
}

// Whether the scratch volume clones files (APFS; on Linux btrfs or XFS)
bool volume_clones(const fs::path &dir)
{
    fs::path a = dir / "clone-probe", b = dir / "clone-probe-copy";
    io::write_file_atomic(a, "x");
    bool ok;
#if defined(__APPLE__)
    ok = ::clonefile(a.c_str(), b.c_str(), 0) == 0;
#elif defined(__linux__)
    const int in = ::open(a.c_str(), O_RDONLY | O_CLOEXEC);
    const int out = ::open(b.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    ok = in >= 0 && out >= 0 && ::ioctl(out, FICLONE, in) == 0;
    if (in >= 0)
        ::close(in);
    if (out >= 0)
        ::close(out);
#else
    ok = false;
#endif
    fs::remove(a);
    fs::remove(b);
    return ok;
}

GrowOptions options_for(const fs::path &vm)
{
    GrowOptions o;
    o.no_backup = !volume_clones(vm);
    return o;
}

void write_bytes(const fs::path &p, std::uint64_t off, const std::string &data)
{
    io::File f(p, io::File::Mode::ReadWrite);
    f.write_at(off, data.data(), data.size());
    f.close();
}

std::string read_bytes(const fs::path &p, std::uint64_t off, std::size_t n)
{
    io::File f(p, io::File::Mode::Read);
    std::string s(n, '\0');
    f.read_at(off, s.data(), n);
    return s;
}

// What the runtime writes after a try (runtime/README.md, Growing the
// userdata disk)
void runtime_try(const fs::path &vm, int attempts, std::uint64_t fs_bytes, const std::string &error)
{
    json::Value v = json::parse(io::read_file(vm / kUserdataGrowName));
    v.set("attempts", attempts);
    v.set("fs_bytes", static_cast<std::int64_t>(fs_bytes));
    v.set("error", error);
    io::write_file_atomic(vm / kUserdataGrowName, v.dump(2));
}

// The runtime's lock on the disk while a run holds it
class RunLock {
public:
    explicit RunLock(const fs::path &disk) : fd_(::open(disk.c_str(), O_RDWR | O_CLOEXEC))
    {
        CHECK(fd_ >= 0);
        CHECK(::flock(fd_, LOCK_EX | LOCK_NB) == 0);
    }
    ~RunLock() { ::close(fd_); }

private:
    int fd_;
};

} // namespace

TEST(userdata, grow_rounds_up_stays_sparse_and_records)
{
    fs::path vm = instance("userdata-grow");
    const fs::path disk = vm / kUserdataImageName;
    CHECK_EQ(fs::file_size(disk), 64 * kMiB);
    CHECK(!read_userdata_grow(vm).has_value());
    const std::uint64_t before = allocated(disk);
    const GrowOptions o = options_for(vm);
    // 100 MiB and a byte: a whole MiB more
    CHECK_EQ(grow_userdata(vm, 100 * kMiB + 1, o), 101 * kMiB);
    CHECK_EQ(fs::file_size(disk), 101 * kMiB);
    // sparse: the new part allocates nothing
    CHECK(allocated(disk) <= before + 64 * 1024);
    auto g = read_userdata_grow(vm);
    CHECK(g.has_value());
    CHECK_EQ(g->from_bytes, 64 * kMiB);
    CHECK_EQ(g->to_bytes, 101 * kMiB);
    CHECK_EQ(g->attempts, 0);
    CHECK_EQ(g->fs_bytes, std::uint64_t(0));
    CHECK(g->error.empty());
    CHECK(g->requested_at > 0);
    CHECK(!g->failed());
    json::Value raw = json::parse(io::read_file(vm / kUserdataGrowName));
    CHECK_EQ(raw.get_int("format"), std::int64_t(kUserdataGrowFormat));
    if (o.no_backup) {
        CHECK(g->backup.empty());
    } else {
        CHECK_EQ(g->backup, std::string(kUserdataBackupName));
        CHECK_EQ(fs::file_size(vm / kUserdataBackupName), 64 * kMiB);
    }
    UserdataState st = userdata_state(vm);
    CHECK(st.exists);
    CHECK_EQ(st.size, 101 * kMiB);
    CHECK(st.grow.has_value());
    CHECK_EQ(st.backup, !o.no_backup);
    CHECK(!st.fixed);
    CHECK(st.max_size >= st.size);
    CHECK_EQ(st.max_size % kMiB, std::uint64_t(0));

    // a second grow while pending: from and the clone stay, the tries start anew
    runtime_try(vm, 2, 64 * kMiB, "resize2fs failed");
    CHECK_EQ(grow_userdata(vm, 128 * kMiB, o), 128 * kMiB);
    g = read_userdata_grow(vm);
    CHECK_EQ(g->from_bytes, 64 * kMiB);
    CHECK_EQ(g->to_bytes, 128 * kMiB);
    CHECK_EQ(g->attempts, 0);
    CHECK(g->error.empty());
    CHECK_EQ(g->backup.empty(), o.no_backup);
}

TEST(userdata, refusals)
{
    fs::path vm = instance("userdata-refusals");
    const GrowOptions o = options_for(vm);
    // only larger: the same size, a smaller one, one that rounds to the same
    CHECK_THROWS_WITH(grow_userdata(vm, 64 * kMiB, o), "can only grow");
    CHECK_THROWS_WITH(grow_userdata(vm, 32 * kMiB, o), "can only grow");
    CHECK_THROWS_WITH(grow_userdata(vm, 64 * kMiB - 1, o), "can only grow");
    CHECK_THROWS_WITH(grow_userdata(vm, kUserdataMaxBytes + kMiB, o), "cannot be larger");
    // too little free space: a margin no volume has
    GrowOptions big = o;
    big.margin = 1ull << 62;
    CHECK_THROWS_WITH(grow_userdata(vm, 65 * kMiB, big), "not enough free space");
    try {
        grow_userdata(vm, 65 * kMiB, big);
        CHECK(false);
    } catch (const NoSpace &) {
    }
    // a run holds the disk
    {
        RunLock run(vm / kUserdataImageName);
        try {
            grow_userdata(vm, 65 * kMiB, o);
            CHECK(false);
        } catch (const Busy &e) {
            CHECK(std::string(e.what()).find("running") != std::string::npos);
        }
        CHECK_THROWS(retry_userdata_grow(vm));
        CHECK_THROWS(cancel_userdata_grow(vm, false));
    }
    // nothing changed by the refusals
    CHECK_EQ(fs::file_size(vm / kUserdataImageName), 64 * kMiB);
    CHECK(!read_userdata_grow(vm).has_value());
    CHECK(!fs::exists(vm / kUserdataBackupName));
    // no disk yet
    fs::path empty = vt::scratch("userdata-none");
    try {
        grow_userdata(empty, 128 * kMiB, o);
        CHECK(false);
    } catch (const Refused &e) {
        CHECK(std::string(e.what()).find("first start") != std::string::npos);
    }
    CHECK(!userdata_state(empty).exists);
    CHECK_EQ(userdata_state(empty).max_size, std::uint64_t(0));
    // retry without a record
    try {
        retry_userdata_grow(vm);
        CHECK(false);
    } catch (const Refused &) {
    }
    // cancel without a record: nothing
    cancel_userdata_grow(vm, false);
    // a malformed record
    io::write_file_atomic(vm / kUserdataGrowName, "{\"format\": 9}");
    CHECK_THROWS_WITH(read_userdata_grow(vm), "format");
    io::write_file_atomic(vm / kUserdataGrowName,
                          "{\"format\": 1, \"from_bytes\": 1, \"to_bytes\": 2, \"backup\": \"../x\"}");
    CHECK_THROWS_WITH(read_userdata_grow(vm), "not a file name");
    fs::remove(vm / kUserdataGrowName);
}

TEST(userdata, whole_disk_encryption_is_fixed)
{
    // API 28 encrypts /data with dm-crypt, whose footer fixes its size
    fs::path vm = instance("userdata-fde", vt::Layout::Api28);
    UserdataState st = userdata_state(vm);
    CHECK(st.exists);
    CHECK(st.fixed);
    CHECK_EQ(st.max_size, st.size);
    CHECK_THROWS_WITH(grow_userdata(vm, 128 * kMiB, options_for(vm)), "whole data disk");
    CHECK_EQ(fs::file_size(vm / kUserdataImageName), 64 * kMiB);
}

TEST(userdata, cancel_shrinks_to_what_the_filesystem_used)
{
    fs::path vm = instance("userdata-cancel");
    const fs::path disk = vm / kUserdataImageName;
    const GrowOptions o = options_for(vm);
    // no try yet: back to the size before
    grow_userdata(vm, 256 * kMiB, o);
    cancel_userdata_grow(vm, false);
    CHECK_EQ(fs::file_size(disk), 64 * kMiB);
    CHECK(!read_userdata_grow(vm).has_value());
    CHECK(!fs::exists(vm / kUserdataBackupName));
    // a try that measured the filesystem: its size, rounded up to a MiB
    grow_userdata(vm, 256 * kMiB, o);
    runtime_try(vm, 1, 100 * kMiB + 4096, "resize2fs was interrupted");
    cancel_userdata_grow(vm, false);
    CHECK_EQ(fs::file_size(disk), 101 * kMiB);
    // a try that measured nothing: the size stays
    grow_userdata(vm, 256 * kMiB, o);
    runtime_try(vm, 1, 0, "the run ended during the grow");
    cancel_userdata_grow(vm, false);
    CHECK_EQ(fs::file_size(disk), 256 * kMiB);
    CHECK(!read_userdata_grow(vm).has_value());
    // never below the size before the record
    grow_userdata(vm, 300 * kMiB, o);
    runtime_try(vm, 3, 10 * kMiB, "x");
    CHECK(read_userdata_grow(vm)->failed());
    CHECK(userdata_state(vm).grow->failed());
    cancel_userdata_grow(vm, false);
    CHECK_EQ(fs::file_size(disk), 256 * kMiB);
}

TEST(userdata, retry_and_restore)
{
    fs::path vm = instance("userdata-restore");
    const fs::path disk = vm / kUserdataImageName;
    const GrowOptions o = options_for(vm);
    write_bytes(disk, 40 * kMiB, "before the grow");
    grow_userdata(vm, 96 * kMiB, o);
    write_bytes(disk, 40 * kMiB, "after the grow!");
    runtime_try(vm, 3, 64 * kMiB, "resize2fs: no space");
    CHECK(read_userdata_grow(vm)->failed());
    retry_userdata_grow(vm);
    CHECK_EQ(read_userdata_grow(vm)->attempts, 0);
    CHECK(read_userdata_grow(vm)->error.empty());
    CHECK_EQ(read_userdata_grow(vm)->to_bytes, 96 * kMiB);
    if (o.no_backup) {
        // without a clone there is nothing to restore
        CHECK_THROWS_WITH(cancel_userdata_grow(vm, true), "no copy");
        cancel_userdata_grow(vm, false);
        return;
    }
    cancel_userdata_grow(vm, true);
    CHECK_EQ(fs::file_size(disk), 64 * kMiB);
    CHECK_EQ(read_bytes(disk, 40 * kMiB, 15), std::string("before the grow"));
    CHECK(!fs::exists(vm / kUserdataBackupName));
    CHECK(!read_userdata_grow(vm).has_value());
}

TEST(userdata, clone_needed_unless_no_backup)
{
    fs::path vm = instance("userdata-clone");
    if (volume_clones(vm)) {
        // a leftover clone without a record is replaced
        io::write_file_atomic(vm / kUserdataBackupName, "stale");
        grow_userdata(vm, 80 * kMiB);
        CHECK_EQ(fs::file_size(vm / kUserdataBackupName), 64 * kMiB);
        return;
    }
    CHECK_THROWS_WITH(grow_userdata(vm, 80 * kMiB), "cannot keep a copy");
    CHECK_EQ(fs::file_size(vm / kUserdataImageName), 64 * kMiB);
    CHECK(!read_userdata_grow(vm).has_value());
    GrowOptions o;
    o.no_backup = true;
    CHECK_EQ(grow_userdata(vm, 80 * kMiB, o), 80 * kMiB);
    CHECK(read_userdata_grow(vm)->backup.empty());
}

TEST(userdata, data_reset_forgets_the_grow)
{
    fs::path vm = instance("userdata-reset");
    grow_userdata(vm, 128 * kMiB, options_for(vm));
    CHECK(read_userdata_grow(vm).has_value());
    // prepare with reset_data makes a new disk of the settings' size
    fs::path store = vm.parent_path() / "store";
    fs::path image;
    for (const auto &e : fs::directory_iterator(store))
        if (fs::is_regular_file(e.path() / "manifest.json"))
            image = e.path();
    PrepareSettings s;
    s.userdata_mib = 64;
    s.reset_data = true;
    prepare(image, vm, profiles(), s);
    CHECK_EQ(fs::file_size(vm / kUserdataImageName), 64 * kMiB);
    CHECK(!read_userdata_grow(vm).has_value());
    CHECK(!fs::exists(vm / kUserdataBackupName));
    // a prepare that keeps the data keeps a grow
    grow_userdata(vm, 128 * kMiB, options_for(vm));
    s.reset_data = false;
    prepare(image, vm, profiles(), s);
    CHECK_EQ(fs::file_size(vm / kUserdataImageName), 128 * kMiB);
    CHECK(read_userdata_grow(vm).has_value());
}

TEST(userdata, capi)
{
    fs::path vm = instance("userdata-capi");
    const std::string dir = vm.string();
    van_img_error err;
    van_img_userdata_info info;
    CHECK_EQ(van_img_userdata_get(dir.c_str(), &info, &err), VAN_IMG_OK);
    CHECK(info.exists);
    CHECK(!info.grow_pending);
    CHECK_EQ(info.size, 64 * kMiB);
    CHECK_EQ(info.margin, kUserdataGrowMargin);
    CHECK_EQ(info.grow_max_attempts, kUserdataGrowAttempts);
    CHECK(info.max_size >= info.size);
    const std::uint32_t flags = volume_clones(vm) ? 0u : VAN_IMG_GROW_NO_BACKUP;
    std::uint64_t size = 0;
    CHECK_EQ(van_img_userdata_grow(dir.c_str(), 64 * kMiB, flags, &size, &err), VAN_IMG_ERR_ARGUMENT);
    CHECK(std::string(err.message).find("can only grow") != std::string::npos);
    CHECK_EQ(van_img_userdata_grow(dir.c_str(), 65 * kMiB, 8u, &size, &err), VAN_IMG_ERR_ARGUMENT);
    CHECK_EQ(van_img_userdata_grow(nullptr, 65 * kMiB, flags, &size, &err), VAN_IMG_ERR_ARGUMENT);
    {
        RunLock run(vm / kUserdataImageName);
        CHECK_EQ(van_img_userdata_grow(dir.c_str(), 65 * kMiB, flags, &size, &err), VAN_IMG_ERR_BUSY);
    }
    // the whole free space and the margin do not fit
    if (info.available + 64 * kMiB < kUserdataMaxBytes) {
        const std::uint64_t over = info.size + info.available;
        CHECK_EQ(van_img_userdata_grow(dir.c_str(), over, flags, &size, &err), VAN_IMG_ERR_NO_SPACE);
    }
    CHECK_EQ(van_img_userdata_grow(dir.c_str(), 70 * kMiB + 5, flags, &size, &err), VAN_IMG_OK);
    CHECK_EQ(size, 71 * kMiB);
    runtime_try(vm, 3, 64 * kMiB, "the stack is not ext4");
    CHECK_EQ(van_img_userdata_get(dir.c_str(), &info, &err), VAN_IMG_OK);
    CHECK(info.grow_pending);
    CHECK(info.grow_failed);
    CHECK_EQ(info.grow_attempts, 3);
    CHECK_EQ(info.grow_from, 64 * kMiB);
    CHECK_EQ(info.grow_to, 71 * kMiB);
    CHECK_EQ(info.grow_fs_bytes, 64 * kMiB);
    CHECK(info.grow_requested_at > 0);
    CHECK_EQ(std::string(info.grow_error), std::string("the stack is not ext4"));
    CHECK_EQ(info.backup, flags == 0);
    CHECK_EQ(van_img_userdata_grow_retry(dir.c_str(), &err), VAN_IMG_OK);
    CHECK_EQ(van_img_userdata_get(dir.c_str(), &info, &err), VAN_IMG_OK);
    CHECK(!info.grow_failed);
    CHECK_EQ(van_img_userdata_grow_cancel(dir.c_str(), false, &err), VAN_IMG_OK);
    CHECK_EQ(van_img_userdata_get(dir.c_str(), &info, &err), VAN_IMG_OK);
    CHECK(!info.grow_pending);
    CHECK_EQ(info.size, 64 * kMiB);
    CHECK_EQ(van_img_userdata_grow_retry(dir.c_str(), &err), VAN_IMG_ERR_ARGUMENT);
    CHECK_EQ(van_img_userdata_get(nullptr, &info, &err), VAN_IMG_ERR_ARGUMENT);
}
