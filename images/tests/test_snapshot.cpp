// SPDX-License-Identifier: GPL-2.0-or-later
//
// Snapshots of an instance's storage on a prepared synthetic API 37 image:
// create (into its dot-named staging directory, also across a crash), list,
// rename, delete, restore, the restore's atomicity (an unreadable file, a
// cancel, a failed and an interrupted swap, recovered also in a copy of the
// instance, which has other inode numbers), the refusals (the instance's
// lock, another revision, a state no swap leaves, a pending grow of the
// userdata disk), a grow after a crash in a restore's swap, a full volume
// as DiskFull, the sparse copy and, on APFS, clones that share their
// blocks.
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <map>
#include <system_error>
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
#include "van/images.h"
#include "van/images/hash.hpp"
#include "van/images/install.hpp"
#include "van/images/prepare.hpp"
#include "van/images/profile.hpp"
#include "van/images/snapshot.hpp"
#include "van/images/userdata.hpp"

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
// makes them before its swap (the journal also with the clones' device and
// inode numbers, as an earlier format had them)
snapshot_detail::RestoreJournal stage_restore(const fs::path &vm, const Snapshot &snap, fs::path &staging)
{
    staging = vm / kSnapshotsDirName / (".restore-" + snap.id);
    fs::create_directories(staging);
    json::Value files = json::Value::array();
    for (const auto &f : snap.files) {
        snapshot_detail::copy_sparse(snap.dir / f.name, staging / f.name, {}, "test", 0, 0);
        Ident i = ident(staging / f.name);
        json::Value e = json::Value::object();
        e.set("name", f.name);
        e.set("dev", static_cast<unsigned long long>(i.dev));
        e.set("ino", static_cast<unsigned long long>(i.ino));
        files.push(std::move(e));
    }
    json::Value j = json::Value::object();
    j.set("format", 1);
    j.set("snapshot", snap.id);
    j.set("files", std::move(files));
    json::Value remove = json::Value::array();
    remove.push(std::string("guest-cutout"));
    j.set("remove", std::move(remove));
    io::write_file_atomic(staging / snapshot_detail::kJournalName, j.dump(2));
    return snapshot_detail::RestoreJournal::from_json(io::read_file(staging / snapshot_detail::kJournalName));
}

// The journal with other device and inode numbers for its files (as after a
// reboot that numbered the volume anew)
void renumber_journal(const fs::path &staging)
{
    fs::path file = staging / snapshot_detail::kJournalName;
    json::Value v = json::parse(io::read_file(file));
    json::Value files = json::Value::array();
    for (auto e : v.at("files").items()) {
        e.set("dev", 12345);
        e.set("ino", 67890);
        files.push(std::move(e));
    }
    v.set("files", std::move(files));
    io::write_file_atomic(file, v.dump(2));
}

// A copy of a directory tree: every file new (other inode numbers), sparse
void copy_tree(const fs::path &from, const fs::path &to)
{
    fs::create_directories(to);
    for (const auto &e : fs::directory_iterator(from)) {
        fs::path dst = to / e.path().filename();
        if (e.is_directory())
            copy_tree(e.path(), dst);
        else if (e.is_regular_file())
            snapshot_detail::copy_sparse(e.path(), dst, {}, "copy", 0, 0);
    }
}

// Not a std::exception: escapes the swap without its undo, as a crash
struct Crash {};

// The instance's restored files are the snapshot's (each of its length,
// the userdata's and the metadata's marker the snapshot's), the cutout
// record gone and nothing left in snapshots/
void check_restored(const fs::path &vm, const Snapshot &snap)
{
    for (const auto &f : snap.files)
        CHECK_EQ(std::uint64_t(fs::file_size(vm / f.name)), f.size);
    CHECK_EQ(get(vm / "userdata.img", 8 << 20, 13), get(snap.dir / "userdata.img", 8 << 20, 13));
    CHECK_EQ(get(vm / "metadata.img", 4096, 12), get(snap.dir / "metadata.img", 4096, 12));
    CHECK_EQ(io::read_file(vm / kInstanceJsonName), io::read_file(snap.dir / kInstanceJsonName));
    CHECK(!fs::exists(vm / "guest-cutout"));
    CHECK(leftovers(vm).empty());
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
    CHECK_EQ(a.images_api, VAN_IMG_API_VERSION);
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

    // the same through restore_snapshot(): a failed swap undone leaves the
    // instance as it was and nothing in snapshots/; one whose undo fails too
    // keeps its journal (SwapIncomplete), and the next prepare completes it
    put(in.vm / "userdata.img", 8 << 20, "current data!");
    io::write_file_atomic(in.vm / "guest-cutout", "record\n");
    current = state(in.vm);
    {
        int count = 0;
        auto failing = [&](const fs::path &from, const fs::path &to) {
            if (++count == 4)
                throw Error("injected rename failure");
            snapshot_detail::rename_file(from, to);
        };
        CHECK_THROWS_WITH(snapshot_detail::restore_snapshot_with(in.vm, snap.id, {}, failing), "injected");
        CHECK(state(in.vm) == current);
        CHECK(leftovers(in.vm).empty());
    }
    {
        int count = 0;
        auto failing = [&](const fs::path &from, const fs::path &to) {
            if (++count >= 3)
                throw Error("injected rename failure");
            snapshot_detail::rename_file(from, to);
        };
        try {
            snapshot_detail::restore_snapshot_with(in.vm, snap.id, {}, failing);
            CHECK(false);
        } catch (const snapshot_detail::SwapIncomplete &e) {
            CHECK(std::string(e.what()).find("could not be undone") != std::string::npos);
        }
        CHECK(fs::exists(in.vm / kSnapshotsDirName / (".restore-" + snap.id) / snapshot_detail::kJournalName));
        // half done: the userdata swapped, the cache not
        CHECK_EQ(get(in.vm / "userdata.img", 8 << 20, 13), std::string("snapshot data"));
        CHECK(fs::exists(in.vm / kSnapshotsDirName / (".restore-" + snap.id) / "cache.img"));
        prepare(in.image, in.vm, profiles(), {});
        check_restored(in.vm, snap);
        CHECK_EQ(get(in.vm / "userdata.img", 8 << 20, 13), std::string("snapshot data"));
    }
}

TEST(snapshot, interrupted_restore_recovered_by_its_files)
{
    fs::path dir = vt::scratch("snapshot-recovery");
    Instance in = prepared(dir);
    put(in.vm / "userdata.img", 8 << 20, "snapshot data");
    put(in.vm / "metadata.img", 4096, "snapshot key");
    Snapshot snap = create_snapshot(in.vm, {});

    // a crash after each of the swap's nine renames but the last (four
    // files moved aside and in, the cutout record removed), and after the
    // swap before its end: recovered in place with the journal's file ids
    // changed (another numbering of the volume), and in a copy of the
    // instance (as a backup restores it: every inode another)
    for (int crash_at = 1; crash_at <= 10; crash_at++) {
        put(in.vm / "userdata.img", 8 << 20, "current data!");
        put(in.vm / "metadata.img", 4096, "current key!");
        io::write_file_atomic(in.vm / "guest-cutout", "record\n");
        fs::path staging;
        auto journal = stage_restore(in.vm, snap, staging);
        int count = 0;
        auto crashing = [&](const fs::path &from, const fs::path &to) {
            if (++count == crash_at)
                throw Crash{};
            snapshot_detail::rename_file(from, to);
        };
        try {
            snapshot_detail::swap_in(in.vm, staging, journal, crashing);
            CHECK_EQ(crash_at, 10);
        } catch (const Crash &) {
            CHECK(crash_at < 10);
        }
        fs::path copy = dir / ("copy-" + std::to_string(crash_at));
        copy_tree(in.vm, copy);
        renumber_journal(staging);
        Snapshot copied = list_snapshots(copy).at(0);

        // a snapshot operation recovers first (a cancel then: nothing more)
        try {
            create_snapshot(in.vm, {}, [](std::string_view, std::uint64_t, std::uint64_t) { return false; });
            CHECK(false);
        } catch (const Cancelled &) {
        }
        check_restored(in.vm, snap);
        finish_interrupted_restore(copy);
        check_restored(copy, copied);
        CHECK_EQ(get(copy / "userdata.img", 8 << 20, 13), std::string("snapshot data"));
        CHECK_EQ(get(copy / "metadata.img", 4096, 12), std::string("snapshot key"));
        fs::remove_all(copy);
    }
}

TEST(snapshot, interrupted_restore_refused_when_undecided)
{
    fs::path dir = vt::scratch("snapshot-undecided");
    Instance in = prepared(dir);
    put(in.vm / "userdata.img", 8 << 20, "snapshot data");
    Snapshot snap = create_snapshot(in.vm, {});
    put(in.vm / "userdata.img", 8 << 20, "current data!");

    // the userdata between its renames, and then its clone gone: neither in
    // the instance nor in the staging. Refused before any rename, and kept
    // (the device's earlier userdata is its .old there)
    fs::path staging;
    auto journal = stage_restore(in.vm, snap, staging);
    snapshot_detail::rename_file(in.vm / "userdata.img", staging / "userdata.img.old");
    fs::path aside = dir / "clone-aside";
    snapshot_detail::rename_file(staging / "userdata.img", aside);
    auto before = state(staging);
    CHECK_THROWS_WITH(prepare(in.image, in.vm, profiles(), {}), "cannot be completed");
    CHECK_THROWS_WITH(create_snapshot(in.vm, {}), "neither in the instance nor in");
    CHECK_THROWS_WITH(restore_snapshot(in.vm, snap.id), "cannot be completed");
    CHECK(state(staging) == before);
    CHECK(!fs::exists(in.vm / "userdata.img"));
    // the clone back: the restore completes
    snapshot_detail::rename_file(aside, staging / "userdata.img");
    prepare(in.image, in.vm, profiles(), {});
    check_restored(in.vm, snap);

    // a staging directory with an earlier file and no journal: kept, refused
    fs::path odd = in.vm / kSnapshotsDirName / ".restore-20200101-000000-000-eeee";
    fs::create_directories(odd);
    io::write_file_atomic(odd / "userdata.img.old", "the device's");
    CHECK_THROWS_WITH(create_snapshot(in.vm, {}), "no journal");
    CHECK_THROWS_WITH(prepare(in.image, in.vm, profiles(), {}), "no journal");
    CHECK_EQ(io::read_file(odd / "userdata.img.old"), std::string("the device's"));
    fs::remove_all(odd);
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(1));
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

    // while a create clones, its files are in a dot-named directory that
    // the listing does not see
    {
        std::vector<std::string> visible;
        bool checked = false;
        create_snapshot(in.vm, {}, [&](std::string_view, std::uint64_t done, std::uint64_t) {
            if (done > 0 && !checked) {
                checked = true;
                for (const auto &e : fs::directory_iterator(in.vm / kSnapshotsDirName))
                    if (e.path().filename().string().front() != '.')
                        visible.push_back(e.path().filename().string());
                std::vector<std::string> problems;
                CHECK_EQ(list_snapshots(in.vm, &problems).size(), std::size_t(2));
                CHECK(problems.empty());
                CHECK_EQ(leftovers(in.vm).size(), std::size_t(1));
            }
            return true;
        });
        CHECK(checked);
        CHECK_EQ(visible.size(), std::size_t(2));  // the two taken before
        CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(3));
    }
    // a crash while a create clones (a child process ends there): nothing
    // listed, no problem; the next operation removes what it left
    pid_t child = ::fork();
    if (child == 0) {
        try {
            create_snapshot(in.vm, {}, [](std::string_view, std::uint64_t done, std::uint64_t) {
                if (done > 0)
                    ::_exit(0);
                return true;
            });
        } catch (...) {
        }
        ::_exit(1);
    }
    int status = 0;
    CHECK_EQ(::waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    {
        std::vector<std::string> problems;
        CHECK_EQ(list_snapshots(in.vm, &problems).size(), std::size_t(3));
        CHECK(problems.empty());
        CHECK_EQ(leftovers(in.vm).size(), std::size_t(1));
    }
    finish_interrupted_restore(in.vm);  // only a restore's: the create's stays
    CHECK_EQ(leftovers(in.vm).size(), std::size_t(1));
    prepare(in.image, in.vm, profiles(), {});
    CHECK(leftovers(in.vm).empty());
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(3));
}

TEST(snapshot, disk_full)
{
    fs::path dir = vt::scratch("snapshot-full");
    Instance in = prepared(dir);
    Snapshot snap = create_snapshot(in.vm, {});
    auto current = state(in.vm);
    // a full volume while a snapshot is taken or restored (a write, a
    // directory made, the file helpers' or std::filesystem's) is DiskFull;
    // another failure is not; nothing is left
    const std::vector<std::pair<std::function<void()>, bool>> failures = {
        {[] { throw fs::filesystem_error("create_directory", std::make_error_code(std::errc::no_space_on_device)); }, true},
        {[] { throw io::SysError("cannot write x: quota", EDQUOT); }, true},
        {[] { throw io::SysError("cannot write x: full", ENOSPC); }, true},
        {[] { throw io::SysError("cannot write x: I/O error", EIO); }, false},
        {[] { throw fs::filesystem_error("create_directory", std::make_error_code(std::errc::permission_denied)); }, false},
    };
    for (const auto &[fail, full] : failures) {
        auto progress = [&](std::string_view, std::uint64_t done, std::uint64_t) {
            if (done > 0)
                fail();
            return true;
        };
        for (int op = 0; op < 2; op++) {
            bool disk_full = false, other = false;
            try {
                if (op == 0)
                    create_snapshot(in.vm, {}, progress);
                else
                    restore_snapshot(in.vm, snap.id, progress);
            } catch (const DiskFull &) {
                disk_full = true;
            } catch (const Error &) {
                other = true;
            }
            CHECK_EQ(disk_full, full);
            CHECK_EQ(other, !full);
            CHECK(leftovers(in.vm).empty());
            CHECK(state(in.vm) == current);
        }
    }
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(1));
#if defined(__linux__)
    // the file helpers' failure carries the errno: /dev/full's writes
    {
        io::File f("/dev/full", io::File::Mode::ReadWrite);
        try {
            f.write_at(0, "x", 1);
            CHECK(false);
        } catch (const io::SysError &e) {
            CHECK_EQ(e.code(), ENOSPC);
        }
    }
#endif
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

    // another image revision than the instance's; check_snapshot() says so
    // too, also while the instance is in use
    set_revision(in.vm, snap.revision + 1);
    try {
        restore_snapshot(in.vm, snap.id);
        CHECK(false);
    } catch (const OtherImage &e) {
        CHECK(std::string(e.what()).find("r" + std::to_string(snap.revision)) != std::string::npos);
    }
    {
        auto lock = InstanceLock::try_lock(in.vm);
        CHECK(lock.has_value());
        try {
            check_snapshot(in.vm, snap.id);
            CHECK(false);
        } catch (const OtherImage &) {
        }
        set_revision(in.vm, snap.revision);
        check_snapshot(in.vm, snap.id);
    }
    restore_snapshot(in.vm, snap.id);

    // a damaged snapshot (a file of another length) is refused
    {
        io::File f(snap.dir / "cache.img", io::File::Mode::ReadWrite);
        f.truncate(4096);
    }
    CHECK_THROWS_WITH(restore_snapshot(in.vm, snap.id), "damaged");
    CHECK_THROWS_WITH(check_snapshot(in.vm, snap.id), "damaged");
    try {
        restore_snapshot(in.vm, "20990101-000000-000-0000");
        CHECK(false);
    } catch (const NoSuchSnapshot &) {
    }
    try {
        check_snapshot(in.vm, "20990101-000000-000-0000");
        CHECK(false);
    } catch (const NoSuchSnapshot &) {
    }

    // an instance never prepared, a missing directory
    fs::create_directories(dir / "empty");
    CHECK_THROWS_WITH(create_snapshot(dir / "empty", {}), "not been prepared");
    CHECK_THROWS_WITH(create_snapshot(dir / "missing", {}), "no instance directory");
    CHECK(list_snapshots(dir / "missing").empty());
}

namespace {

// A grow of the userdata disk, with the clone from before it where the
// volume clones (userdata.hpp)
void grow_disk(const fs::path &vm, std::uint64_t size)
{
    try {
        grow_userdata(vm, size);
    } catch (const Error &e) {
        if (std::string(e.what()).find("cannot keep a copy") == std::string::npos)
            throw;
        GrowOptions o;
        o.no_backup = true;
        grow_userdata(vm, size, o);
    }
}

// What the runtime does once the filesystem fills the grown disk: the clone
// deleted, then the record
void grow_applied(const fs::path &vm)
{
    std::optional<UserdataGrow> g = read_userdata_grow(vm);
    CHECK(g.has_value());
    if (!g->backup.empty())
        fs::remove(vm / g->backup);
    fs::remove(vm / kUserdataGrowName);
}

} // namespace

// A pending grow of the userdata disk (images/README.md, Snapshots): create,
// restore and check_snapshot() refuse (Refused, VAN_IMG_ERR_ARGUMENT)
// before any work, the instance and its snapshots as they were; a cancel
// after the refused restore cuts only the device's own growth, and the
// snapshot restored after it is whole
TEST(snapshot, refused_while_a_grow_is_pending)
{
    fs::path dir = vt::scratch("snapshot-grow");
    Instance in = prepared(dir);
    const fs::path disk = in.vm / kUserdataImageName;
    constexpr std::uint64_t kMiB = 1ull << 20;
    // a bigger device: grown to 160 MiB, its filesystem grown (data beyond
    // the old 64 MiB), then its snapshot
    grow_disk(in.vm, 160 * kMiB);
    grow_applied(in.vm);
    put(disk, 16 * kMiB, "snapshot head");
    put(disk, 120 * kMiB, "snapshot tail");
    Snapshot big = create_snapshot(in.vm, {});
    CHECK_EQ(fs::file_size(big.dir / kUserdataImageName), 160 * kMiB);

    // a data reset (a disk of 64 MiB anew), then a grow that waits for the
    // next boot
    PrepareSettings reset;
    reset.userdata_mib = 64;
    reset.reset_data = true;
    prepare(in.image, in.vm, profiles(), reset);
    CHECK_EQ(fs::file_size(disk), 64 * kMiB);
    put(disk, 16 * kMiB, "device head!!");
    grow_disk(in.vm, 96 * kMiB);
    const std::string record = io::read_file(in.vm / kUserdataGrowName);
    const auto before = state(in.vm);
    const std::string device = sha1_file(disk);

    try {
        create_snapshot(in.vm, {});
        CHECK(false);
    } catch (const Refused &e) {
        CHECK(std::string(e.what()).find("storage resize is pending") != std::string::npos);
    }
    try {
        restore_snapshot(in.vm, big.id);
        CHECK(false);
    } catch (const Refused &e) {
        CHECK(std::string(e.what()).find("storage resize is pending") != std::string::npos);
    }
    try {
        check_snapshot(in.vm, big.id);
        CHECK(false);
    } catch (const Refused &) {
    }
    // the C API's code
    van_img_error err;
    char id[VAN_IMG_SNAPSHOT_ID_SIZE];
    CHECK_EQ(van_img_snapshot_create(in.vm.c_str(), "pending", "test", nullptr, nullptr, id, sizeof id, &err),
             VAN_IMG_ERR_ARGUMENT);
    CHECK(std::string(err.message).find("storage resize is pending") != std::string::npos);
    CHECK_EQ(van_img_snapshot_restore(in.vm.c_str(), big.id.c_str(), nullptr, nullptr, &err), VAN_IMG_ERR_ARGUMENT);
    CHECK_EQ(van_img_snapshot_check(in.vm.c_str(), big.id.c_str(), &err), VAN_IMG_ERR_ARGUMENT);
    CHECK(std::string(err.message).find("storage resize is pending") != std::string::npos);
    // nothing changed: the instance's files, the record, the snapshots
    CHECK(state(in.vm) == before);
    CHECK_EQ(sha1_file(disk), device);
    CHECK_EQ(io::read_file(in.vm / kUserdataGrowName), record);
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(1));
    CHECK(leftovers(in.vm).empty());
    // the lock held too (a guest, a grow): in use, the record read only
    // under the lock (no grow starts between the check and the work)
    {
        auto lock = InstanceLock::try_lock(in.vm);
        CHECK(lock.has_value());
        CHECK_THROWS_WITH(create_snapshot(in.vm, {}), "is in use");
        CHECK_THROWS_WITH(restore_snapshot(in.vm, big.id), "is in use");
        CHECK_EQ(van_img_snapshot_create(in.vm.c_str(), "pending", "test", nullptr, nullptr, id, sizeof id, &err),
                 VAN_IMG_ERR_BUSY);
        CHECK_EQ(van_img_snapshot_restore(in.vm.c_str(), big.id.c_str(), nullptr, nullptr, &err),
                 VAN_IMG_ERR_BUSY);
    }
    CHECK(state(in.vm) == before);

    // the cancel: the device's own disk back to its 64 MiB, its data kept
    cancel_userdata_grow(in.vm, false);
    CHECK_EQ(fs::file_size(disk), 64 * kMiB);
    CHECK_EQ(get(disk, 16 * kMiB, 13), std::string("device head!!"));
    // then the restore: the bigger device whole
    restore_snapshot(in.vm, big.id);
    CHECK_EQ(fs::file_size(disk), 160 * kMiB);
    CHECK_EQ(get(disk, 16 * kMiB, 13), std::string("snapshot head"));
    CHECK_EQ(get(disk, 120 * kMiB, 13), std::string("snapshot tail"));
    CHECK(!read_userdata_grow(in.vm).has_value());

    // a cancel that puts the copy from before the grow back, after a
    // refused restore: the device's disk from before the grow, not the
    // snapshot's
    put(disk, 16 * kMiB, "before grow!!");
    grow_disk(in.vm, 192 * kMiB);
    put(disk, 16 * kMiB, "after grow!!!");
    CHECK_THROWS_WITH(restore_snapshot(in.vm, big.id), "storage resize is pending");
    if (!read_userdata_grow(in.vm)->backup.empty()) {
        cancel_userdata_grow(in.vm, true);
        CHECK_EQ(get(disk, 16 * kMiB, 13), std::string("before grow!!"));
    } else {
        cancel_userdata_grow(in.vm, false);
        CHECK_EQ(get(disk, 16 * kMiB, 13), std::string("after grow!!!"));
    }
    CHECK_EQ(fs::file_size(disk), 160 * kMiB);
    CHECK_EQ(get(disk, 120 * kMiB, 13), std::string("snapshot tail"));
    CHECK(!read_userdata_grow(in.vm).has_value());
    // without a pending grow both work again
    create_snapshot(in.vm, {});
    CHECK_EQ(list_snapshots(in.vm).size(), std::size_t(2));
}

// A crash in a restore's swap (its journal written, the device's disk not
// yet replaced), then a grow, a retry or a cancel: each first completes the
// restore under the instance's lock (images/README.md, Growing the userdata
// disk), so a grow's record is of the restored disk: a grow to less than
// the snapshot's disk is refused, and a cancel after a larger one, also
// across a prepare, leaves the snapshot's data whole
TEST(snapshot, grow_completes_an_interrupted_restore)
{
    fs::path dir = vt::scratch("snapshot-grow-crash");
    Instance in = prepared(dir);
    const fs::path disk = in.vm / kUserdataImageName;
    constexpr std::uint64_t kMiB = 1ull << 20;
    // a bigger device (160 MiB, its filesystem grown) and its snapshot
    grow_disk(in.vm, 160 * kMiB);
    grow_applied(in.vm);
    put(disk, 16 * kMiB, "snapshot head");
    put(disk, 120 * kMiB, "snapshot tail");
    Snapshot big = create_snapshot(in.vm, {});
    const fs::path journal = in.vm / kSnapshotsDirName / (".restore-" + big.id) / snapshot_detail::kJournalName;
    // after a data reset (64 MiB anew), its restore in a child process that
    // ends at the swap's first rename (a crash)
    const auto crashed_restore = [&] {
        PrepareSettings reset;
        reset.userdata_mib = 64;
        reset.reset_data = true;
        prepare(in.image, in.vm, profiles(), reset);
        put(disk, 16 * kMiB, "device head!!");
        const pid_t child = ::fork();
        if (child == 0) {
            try {
                snapshot_detail::restore_snapshot_with(in.vm, big.id, {},
                                                       [](const fs::path &, const fs::path &) { ::_exit(0); });
            } catch (...) {
            }
            ::_exit(1);
        }
        int status = 0;
        CHECK_EQ(::waitpid(child, &status, 0), child);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        CHECK(fs::exists(journal));
        CHECK_EQ(fs::file_size(disk), 64 * kMiB);
        CHECK_EQ(get(disk, 16 * kMiB, 13), std::string("device head!!"));
    };
    const auto restored = [&] {
        CHECK_EQ(fs::file_size(disk), 160 * kMiB);
        CHECK_EQ(get(disk, 16 * kMiB, 13), std::string("snapshot head"));
        CHECK_EQ(get(disk, 120 * kMiB, 13), std::string("snapshot tail"));
        CHECK(!fs::exists(journal));
        CHECK(leftovers(in.vm).empty());
    };

    // a grow to less than the snapshot's disk: the restore completed, then
    // refused (not larger), no record
    crashed_restore();
    CHECK_THROWS_WITH(grow_disk(in.vm, 96 * kMiB), "not larger than 160 MiB");
    restored();
    CHECK(!read_userdata_grow(in.vm).has_value());

    // a larger grow: its record of the restored disk; a prepare (the next
    // start's), then a cancel: the snapshot's 160 MiB, its data whole
    crashed_restore();
    grow_disk(in.vm, 192 * kMiB);
    CHECK(!fs::exists(journal));
    CHECK_EQ(read_userdata_grow(in.vm)->from_bytes, 160 * kMiB);
    prepare(in.image, in.vm, profiles(), {});
    CHECK_EQ(fs::file_size(disk), 192 * kMiB);
    cancel_userdata_grow(in.vm, false);
    restored();
    CHECK(!read_userdata_grow(in.vm).has_value());

    // ... and a cancel that puts the copy from before the grow back: the
    // snapshot's disk, not the device's
    crashed_restore();
    grow_disk(in.vm, 192 * kMiB);
    cancel_userdata_grow(in.vm, !read_userdata_grow(in.vm)->backup.empty());
    restored();
    CHECK(!read_userdata_grow(in.vm).has_value());

    // a retry and a cancel with no grow pending complete it too
    crashed_restore();
    CHECK_THROWS_WITH(retry_userdata_grow(in.vm), "no grow");
    restored();
    crashed_restore();
    cancel_userdata_grow(in.vm, false);
    restored();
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
        // clones: each file's content the device's, none of its blocks its
        // own (a clone's st_blocks need not be the source's: APFS counts the
        // source's blocks it has not yet written out differently)
        CHECK(snap.cloned);
        CHECK_EQ(u.private_bytes, std::int64_t(0));
        for (const auto &f : snap.files)
            CHECK_EQ(sha1_file(snap.dir / f.name), sha1_file(in.vm / f.name));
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
