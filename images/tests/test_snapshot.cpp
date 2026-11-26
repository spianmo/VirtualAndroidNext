// SPDX-License-Identifier: GPL-2.0-or-later
//
// Snapshots of an instance's storage on a prepared synthetic API 37 image:
// create, list, rename, delete, restore, the restore's atomicity (an
// unreadable file, a cancel, a failed and an interrupted swap), the
// refusals (the instance's lock, another revision), the sparse copy and, on
// APFS, clones that share their blocks.
#include <algorithm>
#include <cstring>
#include <map>
#include <tuple>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#endif

#include "check.hpp"
#include "fileio.hpp"
#include "json.hpp"
#include "snapshot_swap.hpp"
#include "testutil.hpp"
#include "van/images/hash.hpp"
#include "van/images/install.hpp"
#include "van/images/prepare.hpp"
#include "van/images/profile.hpp"
#include "van/images/snapshot.hpp"

using namespace van::images;
namespace fs = std::filesystem;

namespace {

const ProfileSet &profiles()
{
    static ProfileSet set = ProfileSet::load_dir(vt::profiles_dir());
    return set;
}

struct Instance {
    fs::path image, vm;
};

// An installed synthetic API 37 image and its prepared instance (small
// disks)
Instance prepared(const fs::path &dir)
{
    fs::path zip = dir / "api37.zip";
    vt::write_zip(zip, vt::stock_image(vt::Layout::Api37));
    InstallRequest req;
    req.source = zip;
    req.store = dir / "store";
    req.profiles = &profiles();
    req.expected_sha1 = sha1_file(zip);
    req.expected_size = fs::file_size(zip);
    Instance i;
    i.image = install(req).dir;
    i.vm = dir / "vm";
    PrepareSettings s;
    s.userdata_mib = 64;
    prepare(i.image, i.vm, profiles(), s);
    return i;
}

void put(const fs::path &file, std::uint64_t offset, const std::string &data)
{
    io::File f(file, io::File::Mode::ReadWrite);
    f.write_at(offset, data.data(), data.size());
    f.sync();
    f.close();
}

std::string get(const fs::path &file, std::uint64_t offset, std::size_t n)
{
    io::File f(file, io::File::Mode::Read);
    std::string s(n, '\0');
    f.read_at(offset, s.data(), n);
    return s;
}

struct Ident {
    dev_t dev = 0;
    ino_t ino = 0;
    bool operator==(const Ident &o) const { return dev == o.dev && ino == o.ino; }
};

Ident ident(const fs::path &p)
{
    struct stat st;
    if (::lstat(p.c_str(), &st) != 0)
        return {};
    return {st.st_dev, st.st_ino};
}

// The instance's files as they are: name -> (inode, length, modification
// time); a restore only renames, so a file it left alone keeps all three
std::map<std::string, std::tuple<std::uint64_t, std::uint64_t, std::int64_t>> state(const fs::path &vm)
{
    std::map<std::string, std::tuple<std::uint64_t, std::uint64_t, std::int64_t>> m;
    for (const auto &e : fs::directory_iterator(vm)) {
        struct stat st;
        if (e.is_regular_file() && ::lstat(e.path().c_str(), &st) == 0)
            m[e.path().filename().string()] = {std::uint64_t(st.st_ino), std::uint64_t(st.st_size),
                                               std::int64_t(st.st_mtime)};
    }
    return m;
}

std::vector<std::string> leftovers(const fs::path &vm)
{
    std::vector<std::string> out;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(vm / kSnapshotsDirName, ec))
        if (e.path().filename().string().front() == '.')
            out.push_back(e.path().filename().string());
    return out;
}

// The instance's boot.json with another image revision
void set_revision(const fs::path &vm, int revision)
{
    fs::path file = vm / kBootJsonName;
    json::Value v = json::parse(io::read_file(file));
    json::Value image = v.at("image");
    image.set("revision", revision);
    v.set("image", std::move(image));
    io::write_file_atomic(file, v.dump(2));
}

// The staging and journal of a restore of `snap`, as restore_snapshot()
// makes them before its swap
snapshot_detail::RestoreJournal stage_restore(const fs::path &vm, const Snapshot &snap, fs::path &staging)
{
    staging = vm / kSnapshotsDirName / (".restore-" + snap.id);
    fs::create_directories(staging);
    snapshot_detail::RestoreJournal j;
    j.id = snap.id;
    for (const auto &f : snap.files) {
        snapshot_detail::copy_sparse(snap.dir / f.name, staging / f.name, {}, "test", 0, 0);
        Ident i = ident(staging / f.name);
        j.files.push_back({f.name, std::uint64_t(i.dev), std::uint64_t(i.ino)});
    }
    j.remove.push_back("guest-cutout");
    io::write_file_atomic(staging / snapshot_detail::kJournalName, j.to_json());
    return j;
}

} // namespace

TEST(snapshot, create_list_rename_delete)
{
    fs::path dir = vt::scratch("snapshot-basic");
    Instance in = prepared(dir);
    put(in.vm / "userdata.img", 1 << 20, "the device's data");
    CHECK(list_snapshots(in.vm).empty());

    SnapshotOptions o;
    o.name = "Before the update";
    o.creator = "test 1.0";
    std::vector<std::string> stages;
    std::uint64_t last_done = 0, last_total = 0;
    Snapshot a = create_snapshot(in.vm, o, [&](std::string_view stage, std::uint64_t done, std::uint64_t total) {
        stages.emplace_back(stage);
        last_done = done;
        last_total = total;
        return true;
    });
    CHECK(!stages.empty() && stages.front() == "snapshot");
    CHECK_EQ(last_done, last_total);
    CHECK_EQ(a.name, std::string("Before the update"));
    CHECK_EQ(a.id.size(), std::string("20261126-093012-345-1a2b").size());
    CHECK_EQ(a.dir, fs::absolute(in.vm) / "snapshots" / a.id);
    CHECK_EQ(a.creator, std::string("test 1.0"));
    CHECK_EQ(a.images_api, 5);
    BootInputs boot = BootInputs::load(in.vm / kBootJsonName);
    CHECK_EQ(a.store_id, boot.store_id);
    CHECK_EQ(a.revision, boot.revision);
    CHECK_EQ(a.package, boot.package);
    CHECK_EQ(a.serial, boot.serial);
    // the writable disks and the serial number, nothing prepare rebuilds
    std::vector<std::string> names;
    for (const auto &f : a.files)
        names.push_back(f.name);
    CHECK_EQ(names.size(), std::size_t(4));
    CHECK(names == snapshot_file_names());
    for (const auto &f : a.files) {
        CHECK_EQ(f.size, std::uint64_t(fs::file_size(in.vm / f.name)));
        CHECK_EQ(sha1_file(a.dir / f.name), sha1_file(in.vm / f.name));
    }
    CHECK(!fs::exists(a.dir / "boot.json") && !fs::exists(a.dir / "initrd.img"));
    // the manifest: format, name, created, image, creator, files with sizes
    json::Value m = json::parse(io::read_file(a.dir / kSnapshotManifestName));
    CHECK_EQ(m.get_int("format"), std::int64_t(1));
    CHECK_EQ(m.get_string("name"), std::string("Before the update"));
    CHECK(m.get_int("created") > 1700000000);
    CHECK_EQ(m.at("image").get_string("store_id"), boot.store_id);
    CHECK_EQ(m.at("image").get_int("revision"), std::int64_t(boot.revision));
    CHECK_EQ(m.get_string("creator"), std::string("test 1.0"));
    CHECK_EQ(m.at("files").items().size(), std::size_t(4));
    CHECK_EQ(m.at("files").items()[0].get_string("name"), std::string("userdata.img"));
    CHECK_EQ(std::uint64_t(m.at("files").items()[0].get_int("size")), std::uint64_t(64) << 20);

    // a second one, a default name; newest first
    Snapshot b = create_snapshot(in.vm, {});
    CHECK_EQ(b.name, b.id);
    auto list = list_snapshots(in.vm);
    CHECK_EQ(list.size(), std::size_t(2));
    CHECK_EQ(list[0].id, b.id);
    CHECK_EQ(list[1].id, a.id);
    CHECK_EQ(list[1].size(), a.size());

    rename_snapshot(in.vm, a.id, "Renamed 快照");
    CHECK_EQ(list_snapshots(in.vm)[1].name, std::string("Renamed 快照"));
    CHECK_THROWS_WITH(rename_snapshot(in.vm, a.id, "   "), "empty");
    CHECK_THROWS_WITH(rename_snapshot(in.vm, a.id, "line\nbreak"), "control");
    CHECK_THROWS_WITH(rename_snapshot(in.vm, a.id, std::string(201, 'x')), "at most");
    CHECK_THROWS_WITH(rename_snapshot(in.vm, a.id, "bad \xff utf-8"), "UTF-8");
    CHECK_THROWS_WITH(rename_snapshot(in.vm, "20990101-000000-000-0000", "x"), "no snapshot");
    try {
        rename_snapshot(in.vm, "../vm", "x");
        CHECK(false);
    } catch (const NoSuchSnapshot &) {
    }

    // a directory without a readable manifest is listed as a problem
    fs::create_directories(in.vm / "snapshots" / "20200101-000000-000-dead");
    std::vector<std::string> problems;
    CHECK_EQ(list_snapshots(in.vm, &problems).size(), std::size_t(2));
    CHECK_EQ(problems.size(), std::size_t(1));
    fs::remove_all(in.vm / "snapshots" / "20200101-000000-000-dead");

    delete_snapshot(in.vm, b.id);
    CHECK(!fs::exists(b.dir));
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(1));
    CHECK_THROWS_WITH(delete_snapshot(in.vm, b.id), "no snapshot");
    delete_snapshot(in.vm, a.id);
    CHECK(list_snapshots(in.vm).empty());
    CHECK(leftovers(in.vm).empty());
    // the instance's own files are as they were
    CHECK_EQ(get(in.vm / "userdata.img", 1 << 20, 17), std::string("the device's data"));
}

TEST(snapshot, restore_round_trip)
{
    fs::path dir = vt::scratch("snapshot-restore");
    Instance in = prepared(dir);
    put(in.vm / "userdata.img", 8 << 20, "marker one");
    put(in.vm / "metadata.img", 4096, "key one");
    std::string serial = BootInputs::load(in.vm / kBootJsonName).serial;
    Snapshot snap = create_snapshot(in.vm, {});
    auto before = state(in.vm);

    // the device goes on: new data, a cutout record, a working set
    put(in.vm / "userdata.img", 8 << 20, "marker two");
    put(in.vm / "metadata.img", 4096, "key two");
    fs::remove(in.vm / "cache.img");
    io::write_file_atomic(in.vm / "guest-cutout", "overlay userdata=1:2\n");
    io::write_file_atomic(in.vm / "working-set", "hint");
    std::string boot_json = io::read_file(in.vm / kBootJsonName);

    std::uint64_t total = 0;
    restore_snapshot(in.vm, snap.id, [&](std::string_view stage, std::uint64_t, std::uint64_t t) {
        CHECK_EQ(std::string(stage), std::string("restore"));
        total = t;
        return true;
    });
    CHECK_EQ(total, snap.size());
    CHECK_EQ(get(in.vm / "userdata.img", 8 << 20, 10), std::string("marker one"));
    CHECK_EQ(get(in.vm / "metadata.img", 4096, 7), std::string("key one"));
    CHECK(fs::exists(in.vm / "cache.img"));
    for (const auto &n : snapshot_file_names())
        CHECK_EQ(sha1_file(in.vm / n), sha1_file(snap.dir / n));
    // the cutout record (of the replaced userdata) is gone, the rest stays
    CHECK(!fs::exists(in.vm / "guest-cutout"));
    CHECK_EQ(io::read_file(in.vm / "working-set"), std::string("hint"));
    CHECK_EQ(io::read_file(in.vm / kBootJsonName), boot_json);
    CHECK(leftovers(in.vm).empty());
    // the snapshot is kept and can be restored again; prepare boots it
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(1));
    CHECK_EQ(std::get<1>(before.at("userdata.img")), std::uint64_t(fs::file_size(snap.dir / "userdata.img")));
    PrepareResult r = prepare(in.image, in.vm, profiles(), {});
    CHECK(r.created.empty());
    CHECK_EQ(r.boot.serial, serial);
    CHECK_EQ(get(in.vm / "userdata.img", 8 << 20, 10), std::string("marker one"));
}

TEST(snapshot, restore_is_atomic)
{
    fs::path dir = vt::scratch("snapshot-atomic");
    Instance in = prepared(dir);
    put(in.vm / "userdata.img", 8 << 20, "snapshot data");
    Snapshot snap = create_snapshot(in.vm, {});
    put(in.vm / "userdata.img", 8 << 20, "current data!");
    io::write_file_atomic(in.vm / "guest-cutout", "record\n");
    auto current = state(in.vm);

    // a cancel once every file is cloned (the swap not begun)
    try {
        restore_snapshot(in.vm, snap.id,
                         [&](std::string_view, std::uint64_t done, std::uint64_t total) { return done < total; });
        CHECK(false);
    } catch (const Cancelled &) {
    }
    CHECK(state(in.vm) == current);
    CHECK(leftovers(in.vm).empty());

    // a file of the snapshot that cannot be read (its third): the clones
    // made are dropped, the instance is as it was
    if (::geteuid() != 0) {
        fs::path meta = snap.dir / "metadata.img";
        CHECK_EQ(::chmod(meta.c_str(), 0), 0);
        CHECK_THROWS_WITH(restore_snapshot(in.vm, snap.id), "metadata.img");
        CHECK_EQ(::chmod(meta.c_str(), 0644), 0);
        CHECK(state(in.vm) == current);
        CHECK(leftovers(in.vm).empty());
    }

    // a rename of the swap that fails (each of its nine: four files moved
    // aside and in, the cutout record removed): undone, the instance as it
    // was
    for (int fail_at = 1; fail_at <= 9; fail_at++) {
        fs::path staging;
        auto journal = stage_restore(in.vm, snap, staging);
        int count = 0;
        auto failing = [&](const fs::path &from, const fs::path &to) {
            if (++count == fail_at)
                throw Error("injected rename failure");
            snapshot_detail::rename_file(from, to);
        };
        CHECK_THROWS_WITH(snapshot_detail::swap_in(in.vm, staging, journal, failing), "injected");
        CHECK(state(in.vm) == current);
        fs::remove_all(staging);
    }

    // the undo fails too: SwapIncomplete; the journal stays, and the next
    // prepare completes the restore
    {
        fs::path staging;
        auto journal = stage_restore(in.vm, snap, staging);
        int count = 0;
        auto failing = [&](const fs::path &from, const fs::path &to) {
            if (++count >= 3)
                throw Error("injected rename failure");
            snapshot_detail::rename_file(from, to);
        };
        try {
            snapshot_detail::swap_in(in.vm, staging, journal, failing);
            CHECK(false);
        } catch (const snapshot_detail::SwapIncomplete &e) {
            CHECK(std::string(e.what()).find("could not be undone") != std::string::npos);
        }
        CHECK(fs::exists(staging / snapshot_detail::kJournalName));
        prepare(in.image, in.vm, profiles(), {});
        CHECK_EQ(get(in.vm / "userdata.img", 8 << 20, 13), std::string("snapshot data"));
        CHECK(!fs::exists(in.vm / "guest-cutout"));
        CHECK(leftovers(in.vm).empty());
    }
}

TEST(snapshot, interrupted_operations)
{
    fs::path dir = vt::scratch("snapshot-crash");
    Instance in = prepared(dir);
    put(in.vm / "userdata.img", 8 << 20, "snapshot data");
    Snapshot snap = create_snapshot(in.vm, {});
    put(in.vm / "userdata.img", 8 << 20, "current data!");

    // a swap a crash interrupted after its first file: the userdata moved
    // aside, the clone not yet in place
    fs::path staging;
    auto journal = stage_restore(in.vm, snap, staging);
    snapshot_detail::rename_file(in.vm / "userdata.img", staging / "userdata.img.old");
    CHECK(!fs::exists(in.vm / "userdata.img"));
    // the lock held (a guest, another operation): prepare refuses
    {
        auto lock = InstanceLock::try_lock(in.vm);
        CHECK(lock.has_value());
        try {
            prepare(in.image, in.vm, profiles(), {});
            CHECK(false);
        } catch (const InUse &) {
        }
    }
    // then prepare completes it, before it would make a new userdata
    PrepareResult r = prepare(in.image, in.vm, profiles(), {});
    CHECK(!r.was_created("userdata"));
    CHECK_EQ(get(in.vm / "userdata.img", 8 << 20, 13), std::string("snapshot data"));
    for (const auto &f : snap.files)
        CHECK_EQ(sha1_file(in.vm / f.name), sha1_file(snap.dir / f.name));
    CHECK(leftovers(in.vm).empty());

    // an interrupted create, a restore before its journal and a delete:
    // removed by the next create
    fs::create_directories(in.vm / "snapshots" / ".partial-20200101-000000-000-aaaa");
    fs::create_directories(in.vm / "snapshots" / ".restore-20200101-000000-000-bbbb");
    io::write_file_atomic(in.vm / "snapshots" / ".restore-20200101-000000-000-bbbb" / "userdata.img", "x");
    fs::create_directories(in.vm / "snapshots" / ".deleting-20200101-000000-000-cccc-0");
    CHECK_EQ(leftovers(in.vm).size(), std::size_t(3));
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(1));
    Snapshot again = create_snapshot(in.vm, {});
    CHECK(leftovers(in.vm).empty());
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(2));
    // an interrupted create leaves no snapshot behind (a cancel)
    try {
        create_snapshot(in.vm, {}, [](std::string_view, std::uint64_t done, std::uint64_t) { return done == 0; });
        CHECK(false);
    } catch (const Cancelled &) {
    }
    CHECK(leftovers(in.vm).empty());
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(2));
    (void)again;
}

TEST(snapshot, refusals)
{
    fs::path dir = vt::scratch("snapshot-refusals");
    Instance in = prepared(dir);
    Snapshot snap = create_snapshot(in.vm, {});
    {
        // the instance's lock: one holder at a time, also in one process
        auto lock = InstanceLock::try_lock(in.vm);
        CHECK(lock.has_value());
        CHECK(!InstanceLock::try_lock(in.vm).has_value());
        try {
            create_snapshot(in.vm, {});
            CHECK(false);
        } catch (const InUse &e) {
            CHECK(std::string(e.what()).find("in use") != std::string::npos);
        }
        try {
            restore_snapshot(in.vm, snap.id);
            CHECK(false);
        } catch (const InUse &) {
        }
        // prepare holds the lock too
        try {
            prepare(in.image, in.vm, profiles(), {});
            CHECK(false);
        } catch (const InUse &e) {
            CHECK(std::string(e.what()).find("cannot prepare") != std::string::npos);
        }
        // rename and delete need no lock
        rename_snapshot(in.vm, snap.id, "while running");
        Snapshot other;
        lock.reset();
        other = create_snapshot(in.vm, {});
        lock = InstanceLock::try_lock(in.vm);
        CHECK(lock.has_value());
        delete_snapshot(in.vm, other.id);
    }
    CHECK(InstanceLock::try_lock(in.vm).has_value());
    // the lock is held by a child process too (flock, not the process)
    auto held = InstanceLock::try_lock(in.vm);
    pid_t child = ::fork();
    if (child == 0) {
        bool free = InstanceLock::try_lock(in.vm).has_value();
        ::_exit(free ? 1 : 0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    held.reset();

    // another image revision than the instance's
    set_revision(in.vm, snap.revision + 1);
    try {
        restore_snapshot(in.vm, snap.id);
        CHECK(false);
    } catch (const OtherImage &e) {
        CHECK(std::string(e.what()).find("r" + std::to_string(snap.revision)) != std::string::npos);
    }
    set_revision(in.vm, snap.revision);
    restore_snapshot(in.vm, snap.id);

    // a damaged snapshot (a file of another length) is refused
    {
        io::File f(snap.dir / "cache.img", io::File::Mode::ReadWrite);
        f.truncate(4096);
    }
    CHECK_THROWS_WITH(restore_snapshot(in.vm, snap.id), "damaged");
    try {
        restore_snapshot(in.vm, "20990101-000000-000-0000");
        CHECK(false);
    } catch (const NoSuchSnapshot &) {
    }

    // an instance never prepared, a missing directory
    fs::create_directories(dir / "empty");
    CHECK_THROWS_WITH(create_snapshot(dir / "empty", {}), "not been prepared");
    CHECK_THROWS_WITH(create_snapshot(dir / "missing", {}), "no instance directory");
    CHECK(list_snapshots(dir / "missing").empty());
}

TEST(snapshot, sparse_copy)
{
    fs::path dir = vt::scratch("snapshot-sparse");
    fs::path src = dir / "big.img";
    {
        io::File f(src, io::File::Mode::Create);
        f.truncate(std::uint64_t(1) << 30);
        f.write_at(0, "head", 4);
        f.write_at(512 << 20, "middle", 6);
        std::string zeros(1 << 20, '\0');
        f.write_at(700 << 20, zeros.data(), zeros.size());  // zeros written: a hole in the copy
        f.write_at((std::uint64_t(1) << 30) - 3, "end", 3);
        f.close();
    }
    std::uint64_t reported = 0;
    snapshot_detail::copy_sparse(src, dir / "copy.img",
                                 [&](std::string_view, std::uint64_t done, std::uint64_t) {
                                     reported = done;
                                     return true;
                                 },
                                 "copy", 0, 0);
    CHECK_EQ(fs::file_size(dir / "copy.img"), std::uint64_t(1) << 30);
    CHECK_EQ(get(dir / "copy.img", 0, 8), std::string("head\0\0\0\0", 8));
    CHECK_EQ(get(dir / "copy.img", 512 << 20, 6), std::string("middle"));
    CHECK_EQ(get(dir / "copy.img", 700 << 20, 4096), std::string(4096, '\0'));
    CHECK_EQ(get(dir / "copy.img", (std::uint64_t(1) << 30) - 3, 3), std::string("end"));
    CHECK(reported > 0);
    struct stat st;
    CHECK_EQ(::stat((dir / "copy.img").c_str(), &st), 0);
    // three written blocks, not a gigabyte (and not the zeros' megabyte)
    CHECK(std::uint64_t(st.st_blocks) * 512 < (std::uint64_t(1) << 20));
    // an existing file is not overwritten
    CHECK_THROWS_WITH(snapshot_detail::copy_sparse(src, dir / "copy.img", {}, "copy", 0, 0), "cannot create");
}

TEST(snapshot, clones_share_blocks)
{
    fs::path dir = vt::scratch("snapshot-clones");
    Instance in = prepared(dir);
    std::string data(4 << 20, 'd');
    put(in.vm / "userdata.img", 16 << 20, data);
    Snapshot snap = create_snapshot(in.vm, {});
    SnapshotUsage u = snapshot_usage(in.vm, snap.id);
    CHECK(u.allocated >= data.size());
#if defined(__APPLE__)
    struct statfs fs_info;
    CHECK_EQ(::statfs(dir.c_str(), &fs_info), 0);
    if (std::string(fs_info.f_fstypename) == "apfs") {
        // clones: each file allocated as before, none of its blocks its own
        CHECK(snap.cloned);
        CHECK_EQ(u.private_bytes, std::int64_t(0));
        for (const auto &f : snap.files) {
            struct stat a, b;
            CHECK_EQ(::stat((snap.dir / f.name).c_str(), &a), 0);
            CHECK_EQ(::stat((in.vm / f.name).c_str(), &b), 0);
            CHECK_EQ(a.st_blocks, b.st_blocks);
        }
        // the device overwrites 1 MiB: the snapshot holds those old blocks alone
        put(in.vm / "userdata.img", 16 << 20, std::string(1 << 20, 'n'));
        ::sync();
        SnapshotUsage after = snapshot_usage(in.vm, snap.id);
        CHECK(after.private_bytes >= std::int64_t(1) << 20);
        CHECK(after.private_bytes < std::int64_t(4) << 20);
    } else {
        std::printf("note: %s is %s, not APFS: the clone checks are skipped\n", dir.c_str(), fs_info.f_fstypename);
    }
#else
    if (snap.cloned) {
        CHECK_EQ(u.private_bytes, std::int64_t(-1));
    } else {
        // copies: the private bytes are the allocated ones
        CHECK_EQ(u.private_bytes, std::int64_t(u.allocated));
    }
#endif
}
