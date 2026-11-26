// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's files through its adbd over the board's vsock (runtime/
// README.md, The guest's files): listings, stats, transfers and APK
// installs, as adb's host side does them. adbd runs them as the shell
// user (uid 2000, SELinux domain shell): what that user may read and write
// is what they reach. The transport is adb's (guest_adb.h: CNXN, OPEN,
// WRTE answered by OKAY, one WRTE in flight per stream, CLSE); transfers,
// listings and stats are adb's file sync service ("sync:"; AOSP
// packages/modules/adb, SYNC.TXT): 8-byte requests {id, length} with their
// argument, LIST/LIS2 answered by DENT/DNT2 entries and DONE, STAT/STA2 by
// one stat record, SEND by DATA chunks of at most 64 KiB and DONE with the
// file's time, answered by OKAY or FAIL, RECV answered by DATA chunks and
// DONE or by FAIL, QUIT. The v2 records (64-bit sizes, a stat that follows
// links, an error code) are used where the guest's banner lists stat_v2 and
// ls_v2. The rest (mkdir, rename, remove, free space, pm) are commands of
// the shell service, each path single-quoted.
//
// Two lanes per process (runtime/README.md, The guest's files: lanes):
// the quick operations (list, stat, space, make_dir, rename, the removal of
// anything but a folder), each on adb connections of its own, up to
// kQuickMax at once and never behind a transfer; and the transfers (push,
// pull, install, the removal of a folder), one at a time in the order they
// came. A run's operations, queued ones too, end at the extension's stop
// (run_stopping()).
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace van::devices::virtio {
class VirtioVsock;
}

namespace van::runtime {
class Runtime;
}

namespace van::runtime::android::files {

// The shared storage of the guest's user 0 ("/sdcard" names it too)
inline constexpr std::string_view kStorageRoot = "/storage/emulated/0";

// ---- the sync protocol's records (pure: the tests' and the operations') ----

namespace sync {

constexpr uint32_t id(const char (&s)[5])
{
    return uint32_t{static_cast<uint8_t>(s[0])} | uint32_t{static_cast<uint8_t>(s[1])} << 8 |
           uint32_t{static_cast<uint8_t>(s[2])} << 16 | uint32_t{static_cast<uint8_t>(s[3])} << 24;
}

inline constexpr uint32_t kList = id("LIST");
inline constexpr uint32_t kLis2 = id("LIS2");
inline constexpr uint32_t kDent = id("DENT");
inline constexpr uint32_t kDnt2 = id("DNT2");
inline constexpr uint32_t kStat = id("STAT");
inline constexpr uint32_t kSta2 = id("STA2");
inline constexpr uint32_t kLst2 = id("LST2");
inline constexpr uint32_t kSend = id("SEND");
inline constexpr uint32_t kRecv = id("RECV");
inline constexpr uint32_t kData = id("DATA");
inline constexpr uint32_t kDone = id("DONE");
inline constexpr uint32_t kOkay = id("OKAY");
inline constexpr uint32_t kFail = id("FAIL");
inline constexpr uint32_t kQuit = id("QUIT");

// A DATA chunk's largest payload (SYNC_DATA_MAX), and the longest path a
// request may carry
inline constexpr size_t kDataMax = 64 * 1024;
inline constexpr size_t kPathMax = 1024;

// The records' sizes: stat v1 {id, mode, size, mtime}; stat v2 {id, error,
// dev, ino, mode, nlink, uid, gid, size, atime, mtime, ctime}; the
// entries the same with the name's length after them (and DONE as long)
inline constexpr size_t kStatV1 = 16;
inline constexpr size_t kStatV2 = 72;
inline constexpr size_t kDentV1 = 20;
inline constexpr size_t kDentV2 = 76;

// {id, length} and the argument
std::string request(uint32_t id, std::string_view arg);
// DATA chunks of the bytes (each at most kDataMax)
std::string data(std::string_view bytes);
// DONE with the file's time
std::string done(uint32_t mtime);

struct Stat {
    uint32_t error = 0;  // v2: the guest's errno (0: found); v1: none
    uint32_t mode = 0;   // st_mode (0 with v1: not found)
    uint64_t size = 0;
    int64_t mtime = 0;
};

// What a parse of the record at the buffer's start gives
enum class Parse { Need, Item, Done, Bad };

// A stat record of `request` (kStat: v1; kSta2, kLst2: v2): Need until the
// buffer holds it, Bad for another id; *used its length
Parse stat(std::string_view buf, uint32_t request, Stat* out, size_t* used);

struct Dent {
    std::string name;
    Stat st;
};
// The next entry of a listing (v2: LIS2's DNT2, else LIST's DENT), Done at
// its DONE, Bad for another id or a name over kPathMax
Parse dent(std::string_view buf, bool v2, Dent* out, size_t* used);

// The next record of a RECV's answer: Item a DATA chunk (*chunk its bytes,
// a view into buf), Done at DONE, Bad for another id, a chunk over
// kDataMax, or FAIL (*fail its message)
Parse recv(std::string_view buf, std::string_view* chunk, std::string* fail, size_t* used);

// SEND's answer: Item for OKAY, Bad for FAIL (*fail its message) or
// another id
Parse status(std::string_view buf, std::string* fail, size_t* used);

}  // namespace sync

// ---- paths, the shell's quoting, the tools' output ----

// An absolute guest path without "." or ".." components or empty ones, the
// trailing slash dropped; "/sdcard" and below name kStorageRoot. False with
// the reason for a relative path, a NUL, ".." or ".", or one over
// sync::kPathMax.
bool normalize(std::string_view path, std::string* out, std::string* why);
// Within kStorageRoot, the root itself only when `root_ok`
bool in_storage(std::string_view normalized, bool root_ok);
// For sh: 'text', each ' as '\''
std::string quote(std::string_view text);
// df -k's last line: available and total bytes; false when it has none
bool parse_df(std::string_view out, uint64_t* available, uint64_t* total);
// The output of a command run as "<cmd>; echo @rc=$?": the exit status
// and the text before the marker; false without the marker
bool parse_exit(std::string_view out, int* status, std::string* text);
// pm install's failure code (INSTALL_FAILED_..., INSTALL_PARSE_FAILED_...)
// in its output, else empty
std::string install_code(std::string_view out);
// "package:<path>=<name>" lines (pm list packages -f): (name, path)
std::vector<std::pair<std::string, std::string>> parse_packages(std::string_view out);
// The packages of `after` that are new or have another path than in
// `before` (an install's)
std::vector<std::string> changed_packages(const std::vector<std::pair<std::string, std::string>>& before,
                                          const std::vector<std::pair<std::string, std::string>>& after);
// pm install-create's session ("Success: created install session [N]"),
// else 0
uint64_t parse_session(std::string_view out);
// pm's text without a Java stack trace's frames (an exception's message
// stays)
std::string plain_message(std::string_view out);
// The first "[status=...]" of pm art dump's output (the primary ABI's
// dexopt status), else empty
std::string parse_dexopt(std::string_view out);
// The first "versionName=" value of dumpsys package's output, else empty
std::string parse_version(std::string_view out);
// A sync v2 error (Linux errno) in words
std::string errno_text(uint32_t error);

// ---- the run's adbd ----

// The extension's start: operations reach the run's vsock (port: the
// guest's adbd's vsock port). rt (or null: tests) gets the log lines.
void run_started(devices::virtio::VirtioVsock* vsock, uint32_t port, Runtime* rt);
// The extension's stop (before the board goes): no operation starts any
// more, the ones in progress and the queued transfers are cancelled and
// waited for, at most 10 s (they see the cancel within 50 ms); one still
// running then ends the process (it would use the board's freed vsock).
void run_stopping();

// The quick operations that run at once; another waits up to the idle
// bound for a slot, then fails (kTooMany)
inline constexpr unsigned kQuickMax = 4;
inline constexpr const char* kTooMany = "too many file operations of the guest at once";

// The bounds of an operation's waits for the guest (tests shorten them)
struct Bounds {
    std::chrono::milliseconds idle{30000};         // a wait without progress
    std::chrono::milliseconds install{30 * 60000};  // pm install
};
void set_bounds(const Bounds& bounds);

// ---- the operations (any thread but the guest's callbacks: they wait) ----

// Queued: a transfer waits for its turn (done: the transfers ahead of it,
// the running one included; total 0), reported once it has to wait, at
// each new place and every 250 ms
enum class Phase : uint32_t { Copy = 0, Install = 1, Queued = 2 };
// Bytes done of total (0: unknown), called on the operation's thread at
// least every 250 ms; false cancels it (a queued transfer leaves the queue
// without reaching the guest). It must return at once.
using Progress = std::function<bool(Phase phase, uint64_t done, uint64_t total)>;

enum class Type : uint32_t { Other = 0, Regular = 1, Directory = 2 };

struct Entry {
    std::string name;
    Type type = Type::Other;  // a link's target's (Other when it has none)
    uint32_t mode = 0;        // the entry's own st_mode
    uint64_t size = 0;
    int64_t mtime = 0;
    bool symlink = false;
};

Type type_of(uint32_t mode);

// A folder's entries (not "." and ".."); false with the reason ("no
// access" for a folder the shell user cannot read)
bool list(const std::string& dir, std::vector<Entry>* out, std::string* why);
// 1 with *out (links followed where the guest has stat_v2), 0 when nothing
// is there, -1 with the reason
int stat(const std::string& path, Entry* out, std::string* why);
// The free and total bytes of the file system of path
bool space(const std::string& path, uint64_t* available, uint64_t* total, std::string* why);
// A new folder (within the storage); false when something is there
bool make_dir(const std::string& path, std::string* why);
// Renames or moves (within the storage); false when `to` exists
bool rename(const std::string& from, const std::string& to, std::string* why);
// Removes a file or a folder with everything in it (within the storage,
// not the storage itself); rm -v's lines keep a long one within the bound
// without progress. A folder's removal (its lstat: a link is no folder) is
// a transfer: it waits for its turn behind the ones queued before it.
bool remove(const std::string& path, std::string* why);
// The host's file to the guest's path (created or replaced; its folders
// made), with the host file's time: written to a hidden file beside it
// (.van-partial-*) and renamed over it at the end; a failed or cancelled
// push removes that file, a name the storage refuses at that rename too
// (not after the run's stop: it stays); a SEND over sync::kPathMax (the
// hidden file's path and mode) fails before it goes
bool push(const std::string& host, const std::string& guest, const Progress& progress, std::string* why);
// The guest's file to the host's path (written beside it, then renamed
// over it)
bool pull(const std::string& guest, const std::string& host, const Progress& progress, std::string* why);

// Android key codes injected into the focused window by the guest's shell
// (one: cmd input keyevent, down and up; more: cmd input keycombination,
// each down in order with the meta state of those before it, then each
// up), returning once dispatched, in the quick lane: the keys a level's
// layout cannot give (vm_input.h, KeyRouter)
bool keys(const std::vector<int>& keycodes, std::string* why);

// The install of an APK: the host's file, pushed to /data/local/tmp, or
// the guest's file, copied there in the guest; pm install -r -t; the
// copy removed either way. A host APK with a usable baseline profile
// (apk_profile.h) goes with the .dm made of it, pushed beside it, through
// an install session (pm install-create -r -t, install-write of base.apk
// and base.dm, install-commit); a session that fails before its commit,
// or a commit that refuses the .dm (INSTALL_FAILED_BAD_DEX_METADATA), is
// installed again without it
// --dexopt-compiler-filter verify, before API 35 pm compile -m verify -f after
// the install, which goes without a .dm there (README: big APKs)
inline constexpr uint32_t kInstallVerify = 1;

struct InstallResult {
    std::string package;  // the installed package, when found
    std::string version;  // its versionName
    std::string message;  // pm's text ("Success", "Failure [...]") or the runtime's reason
    std::string code;     // INSTALL_FAILED_... when pm gave one
    std::string dexopt;   // its primary ABI's dexopt status (pm art dump: verify, speed-profile, run-from-apk...)
    std::string profile;  // the .dm it went with ("015: ..."), or why none (apk_profile.h)
    bool dm = false;      // it was installed with the .dm
};
bool install(const std::string& host, const std::string& guest, uint32_t flags, const Progress& progress,
             InstallResult* result);

}  // namespace van::runtime::android::files
