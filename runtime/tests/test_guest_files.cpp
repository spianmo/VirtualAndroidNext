// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-guest-files: the guest's files through its adbd
// (android/guest_files.h). The sync protocol's records written out by
// hand as SYNC.TXT frames them (requests, DATA chunks, DONE; stat and
// entry records of v1 and v2, a listing's DONE, RECV's chunks and FAIL,
// SEND's OKAY and FAIL), split at every byte; paths (/sdcard, "..", a
// NUL), the shell's quoting, df's and pm's output. Then the operations
// over a virtio-vsock device driven as Linux's driver drives it
// (devices/tests/support) with a fake adbd on the guest's port 5555 that
// serves "sync:" from an in-memory file system and "shell:" by a small
// interpreter of the commands' forms (their single-quoted paths read back
// as sh reads them): listings with names of spaces, quotes, newlines and
// CJK, a link followed, a size over 4 GiB (v2) and the v1 records of a
// banner without stat_v2/ls_v2; a folder the shell user cannot read; a
// push of 1.5 MiB and its pull byte for byte, progress to the total, never
// two WRTEs in flight; FAILs passed on; names the storage refuses (the
// final rename fails, no partial file stays: the fake runs the commands'
// branches as written), a SEND over adbd's 1024 bytes refused before it
// goes; mkdir, rename (refused over an existing name), remove (a long one
// kept going by its heartbeat, one that leaves something), free space, the
// writes outside the storage refused; an install (the copy in
// /data/local/tmp removed by the command's own rm, the package found by its
// new path, its version; with the verify filter its option, and on API 34
// and 33, whose pm install has none, the package compiled with verify after
// it, on 33 its status from the package's dump), a refused one with pm's
// code; an install with the .dm of the APK's baseline profile (a synthetic
// APK: an install session with base.apk and base.dm, profile 015 for API
// 37 and 010 for API 30, the verify filter on the session from API 35, none
// with it on API 34 (compiled with verify after it), both copies removed;
// a .dm the commit refuses and a failed write of it (the session
// abandoned) or of the session's creation installed again without it;
// another failure of the commit the install's; no profile, a guest file
// and an unknown API level without a session);
// a cancel from the progress, a stop of the run and a silent guest each
// ending an operation within its bound; no run: refused at once. The
// lanes, with the fake serving each connection on its own: listings, a
// stat, the free space, mkdir, rename and a file's removal while a 200 MiB
// push runs (32 MiB under the sanitizers), each within a second and before
// the push's end; the
// transfers one at a time in the order of their calls, each queued one
// told its place (Queued: the transfers ahead), a queued one's cancel
// before it reaches the guest, a folder's removal in the order of its call
// (a push called while its lstat waits for the guest runs after it), a
// file's removal holding its place only until its lstat, a running one's
// cancel starting the next, the run's stop ending the running and the
// queued ones; at most kQuickMax quick operations at once (adbd sees no
// more connections), one that waited past the bound for a slot refused.
// The order the lanes' cases check waits on events, never on time; their
// bounds and limits scale under the sanitizers.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "apk_profile.h"
#include "check.h"
#include "fake_guest.h"
#include "guest_adb.h"
#include "guest_files.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/vsock.h"
#include "vsock_guest.h"

using namespace van::runtime::android;
namespace fs = van::runtime::android::files;
namespace prof = van::runtime::android::profile;
namespace dv = van::devices::virtio;
namespace vs = van::devices::virtio::vsock;
using van_test::GuestVsock;
using van_test::VsockPacket;

namespace {

using Clock = std::chrono::steady_clock;

// The sanitizers' slowdown: the lanes' tests scale their bounds and limits
// by it (the order they check never depends on time)
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr int kSlow = 10;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr int kSlow = 10;
#else
constexpr int kSlow = 1;
#endif
#else
constexpr int kSlow = 1;
#endif

std::string le32(uint32_t v)
{
    std::string s;
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
    return s;
}

std::string le64(uint64_t v) { return le32(static_cast<uint32_t>(v)) + le32(static_cast<uint32_t>(v >> 32)); }

uint32_t rd32(const std::string& s, size_t at)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= uint32_t{static_cast<uint8_t>(s[at + static_cast<size_t>(i)])} << (8 * i);
    return v;
}

std::string tag(const char* id) { return std::string(id, 4); }

// SYNC.TXT's records, the oracle
std::string stat_v1(uint32_t mode, uint32_t size, uint32_t mtime)
{
    return tag("STAT") + le32(mode) + le32(size) + le32(mtime);
}
std::string stat_v2(const char* id, uint32_t error, uint32_t mode, uint64_t size, int64_t mtime)
{
    return tag(id) + le32(error) + le64(1) + le64(2) + le32(mode) + le32(1) + le32(2000) + le32(2000) + le64(size) +
           le64(static_cast<uint64_t>(mtime)) + le64(static_cast<uint64_t>(mtime)) + le64(static_cast<uint64_t>(mtime));
}
std::string dent_v1(const std::string& name, uint32_t mode, uint32_t size, uint32_t mtime)
{
    return tag("DENT") + le32(mode) + le32(size) + le32(mtime) + le32(static_cast<uint32_t>(name.size())) + name;
}
std::string dent_v2(const std::string& name, uint32_t error, uint32_t mode, uint64_t size, int64_t mtime)
{
    return tag("DNT2") + le32(error) + le64(1) + le64(2) + le32(mode) + le32(1) + le32(2000) + le32(2000) +
           le64(size) + le64(static_cast<uint64_t>(mtime)) + le64(static_cast<uint64_t>(mtime)) +
           le64(static_cast<uint64_t>(mtime)) + le32(static_cast<uint32_t>(name.size())) + name;
}
std::string done_v1() { return tag("DONE") + std::string(16, '\0'); }
std::string done_v2() { return tag("DONE") + std::string(72, '\0'); }

// ---- a guest: its vsock and a fake adbd ----

struct Rig {
    van_test::FakeGuest guest{16 << 20};
    van::devices::IrqController irqs;
    dv::VirtioVsock vsock;
    dv::VirtioMmioTransport transport{guest.memory, van::devices::IrqLine(&irqs, 96), &vsock};
    GuestVsock g{transport, guest};
};

struct Node {
    uint32_t mode = 0;
    std::string data;
    int64_t mtime = 1700000000;
    std::string target;     // a link's
    uint64_t size = 0;      // a stand-in size (data empty)
    bool readable = true;   // the shell user lists it
};

// sh's reading of single-quoted words: the arguments of a command line
std::vector<std::string> words(const std::string& line)
{
    std::vector<std::string> out;
    std::string cur;
    bool in_word = false, quoted = false;
    for (size_t i = 0; i < line.size(); i++) {
        const char c = line[i];
        if (quoted) {
            if (c == '\'') {
                quoted = false;
            } else {
                cur += c;
            }
            continue;
        }
        if (c == '\'') {
            quoted = true;
            in_word = true;
        } else if (c == '\\' && i + 1 < line.size()) {
            cur += line[++i];
            in_word = true;
        } else if (c == ' ' || c == ';') {
            if (in_word) out.push_back(cur);
            cur.clear();
            in_word = false;
            if (c == ';') out.push_back(";");
        } else {
            cur += c;
            in_word = true;
        }
    }
    if (in_word) out.push_back(cur);
    return out;
}

class FakeAdbd {
public:
    bool v2 = true;
    bool silent = false;         // answers nothing after the connection
    bool stall_recv = false;     // a RECV gets no answer
    uint32_t wrte_max = 100000;  // its WRTEs' payload (over a vsock packet)
    std::chrono::milliseconds ack_delay{0};  // before it OKAYs a host WRTE
    std::chrono::milliseconds rm_entry_time{0};  // rm -rf's time per entry
    std::string undeletable;                     // rm -rf leaves what is below it
    std::map<std::string, Node> files;
    std::vector<std::string> commands;  // the shell's
    std::string pm_install = "Success\n";
    std::string package_after;          // the package pm install adds
    std::string sdk = "37";             // getprop ro.build.version.sdk (empty: fails)
    bool run_from_apk = false;          // an install's dex2oat ends at installd's limit
    std::vector<std::string> compiled;  // pm compile -m verify -f's packages
    unsigned double_wrtes = 0;          // host WRTEs before the last one's OKAY
    unsigned connections = 0;
    unsigned max_open = 0;              // the most connections open at once
    std::vector<std::string> sends;     // the SENDs' paths, in the order they began
    std::chrono::milliseconds df_delay{0};  // df's answer after it
    bool store_sends = true;            // false: a pushed file's bytes counted, its size a stand-in
    // a stat of held_path waits while hold is set (held: one came)
    std::string held_path;
    std::atomic<bool> hold{false};
    std::atomic<bool> held{false};

    FakeAdbd()
    {
        add_dir("/storage/emulated/0");
        add_dir("/data/local/tmp");
        packages_["com.android.settings"] = "/system/priv-app/Settings/Settings.apk";
    }

    void add_dir(const std::string& p) { files[p] = Node{S_IFDIR | 0771, {}, 1700000000, {}, 0, true}; }
    void add_file(const std::string& p, const std::string& data, int64_t mtime = 1700000001)
    {
        files[p] = Node{S_IFREG | 0660, data, mtime, {}, 0, true};
    }

    // One pass: what the host sent on each connection; the answers
    void step(GuestVsock& g)
    {
        VsockPacket p;
        while (g.take(vs::kOpRequest, p)) {
            if (p.h.dst_port != vs::kAdbGuestPort) continue;
            Conn& c = conns_[p.h.src_port];
            c = Conn{};
            c.host_port = p.h.src_port;
            connections++;
            // a new connection: its credit counts from 0
            g.fwd_cnt = 0;
            g.send(g.to_host(vs::kAdbGuestPort, c.host_port, vs::kOpResponse));
        }
        while (g.take(vs::kOpShutdown, p) || g.take(vs::kOpRst, p)) {
            const auto it = conns_.find(p.h.src_port);
            if (it != conns_.end()) it->second.closed = true;
        }
        const auto open_now = std::count_if(conns_.begin(), conns_.end(), [](const auto& c) { return !c.second.closed; });
        max_open = std::max(max_open, static_cast<unsigned>(open_now));
        for (auto& [port, c] : conns_) serve(g, c);
        // the closed ones go (their last bytes served)
        for (auto it = conns_.begin(); it != conns_.end();) {
            if (it->second.closed) {
                g.take_data(it->first, vs::kAdbGuestPort);
                it = conns_.erase(it);
            } else {
                ++it;
            }
        }
    }

private:
    static constexpr uint32_t kId = 7;

    // One host connection's state
    struct Conn {
        uint32_t host_port = 0;
        uint32_t host_id = 0;
        uint32_t fwd_cnt = 0;  // its credit: what this guest consumed of it
        size_t consumed = 0;   // since its last credit update
        adb::Reader reader;
        bool closed = false;
        bool open = false;
        bool awaiting = false;
        bool close_after = false;
        bool sending = false;
        unsigned pending_acks = 0;
        Clock::time_point ack_at;
        std::string service, sin, send_arg, send_data;
        uint64_t send_size = 0;
        std::deque<std::pair<Clock::time_point, std::string>> out;
        std::vector<std::pair<std::chrono::milliseconds, std::string>> timed;  // a slow command's output
    };

    void serve(GuestVsock& g, Conn& c)
    {
        const std::string bytes = g.take_data(c.host_port, vs::kAdbGuestPort);
        if (!bytes.empty()) {
            c.consumed += bytes.size();
            c.fwd_cnt += static_cast<uint32_t>(bytes.size());
            if (c.consumed >= 32 * 1024) {
                c.consumed = 0;
                g.fwd_cnt = c.fwd_cnt;
                g.send(g.to_host(vs::kAdbGuestPort, c.host_port, vs::kOpCreditUpdate));
            }
        }
        c.reader.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        adb::Message m;
        unsigned wrtes = 0;
        while (c.reader.next(m)) {
            if (m.command == adb::kWrte && m.arg1 == kId) wrtes++;
            handle(g, c, m);
        }
        // a held request's turn (it came earlier)
        if (c.service == "sync:" && !c.sin.empty() && !c.sending) serve_sync(c);
        if (wrtes > 1 || (wrtes && c.pending_acks)) double_wrtes++;
        // the OKAYs of the host's WRTEs after the batch (two in it are two
        // in flight), ack_delay later
        if (wrtes && !c.pending_acks) c.ack_at = Clock::now() + ack_delay;
        c.pending_acks += wrtes;
        if (c.pending_acks && Clock::now() >= c.ack_at) {
            for (; c.pending_acks; c.pending_acks--) send(g, c, {adb::kOkay, kId, c.host_id, {}});
        }
        flush(g, c);
    }

    void send(GuestVsock& g, Conn& c, const adb::Message& m)
    {
        const std::string raw = adb::encode(m);
        g.fwd_cnt = c.fwd_cnt;
        for (size_t at = 0; at < raw.size(); at += vs::kMaxPacketPayload) {
            g.send_rw(vs::kAdbGuestPort, c.host_port, raw.substr(at, vs::kMaxPacketPayload));
        }
    }

    // the stream's bytes to the host, one WRTE at a time, not before `at`
    void queue(Conn& c, const std::string& bytes, Clock::time_point at = {})
    {
        for (size_t i = 0; i < bytes.size(); i += wrte_max) c.out.emplace_back(at, bytes.substr(i, wrte_max));
    }
    void flush(GuestVsock& g, Conn& c)
    {
        if (!c.open || c.awaiting) return;
        if (!c.out.empty()) {
            if (Clock::now() < c.out.front().first) return;
            send(g, c, {adb::kWrte, kId, c.host_id, c.out.front().second});
            c.out.pop_front();
            c.awaiting = true;
        } else if (c.close_after) {
            c.close_after = false;
            send(g, c, {adb::kClse, kId, c.host_id, {}});
            c.open = false;
        }
    }

    void handle(GuestVsock& g, Conn& c, const adb::Message& m)
    {
        if (silent) return;
        switch (m.command) {
        case adb::kCnxn: {
            std::string banner = "device::ro.product.name=sdk;";
            banner += v2 ? "features=shell_v2,cmd,stat_v2,ls_v2,fixed_push_mkdir" : "features=shell_v2,cmd";
            send(g, c, {adb::kCnxn, adb::kVersion, 1024 * 1024, banner});
            break;
        }
        case adb::kOpen:
            c.host_id = m.arg0;
            c.service.assign(m.data.c_str());
            c.open = true;
            send(g, c, {adb::kOkay, kId, c.host_id, {}});
            if (c.service.rfind("shell:", 0) == 0) {
                c.timed.clear();
                const std::string out = shell(c, c.service.substr(6));
                const auto now = Clock::now();
                for (const auto& [after, bytes] : c.timed) queue(c, bytes, now + after);
                queue(c, out, c.timed.empty() ? now : now + c.timed.back().first);
                c.close_after = true;
            }
            break;
        case adb::kOkay:
            if (m.arg1 == kId) c.awaiting = false;
            break;
        case adb::kWrte:
            if (m.arg1 == kId && c.service == "sync:") {
                c.sin += m.data;
                serve_sync(c);
            }
            break;
        case adb::kClse:
            if (m.arg1 == kId && c.open) {
                send(g, c, {adb::kClse, kId, c.host_id, {}});
                c.open = false;
            }
            break;
        default:
            break;
        }
    }

    // ---- the file system ----

    const Node* find(const std::string& path, bool follow) const
    {
        auto it = files.find(path);
        if (it == files.end()) return nullptr;
        if (follow && (it->second.mode & S_IFMT) == S_IFLNK) return find(it->second.target, true);
        return &it->second;
    }

    std::vector<std::string> children(const std::string& dir) const
    {
        std::vector<std::string> out;
        const std::string prefix = dir + "/";
        for (const auto& [path, node] : files) {
            if (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
                path.find('/', prefix.size()) == std::string::npos)
                out.push_back(path.substr(prefix.size()));
        }
        return out;
    }

    static uint64_t size_of(const Node& n) { return n.size ? n.size : n.data.size(); }

    // ---- sync: ----

    void serve_sync(Conn& c)
    {
        for (;;) {
            if (c.sending) {
                if (c.sin.size() < 8) return;
                const uint32_t id = rd32(c.sin, 0), len = rd32(c.sin, 4);
                if (id == fs::sync::kData) {
                    if (c.sin.size() < 8 + len) return;
                    if (store_sends) {
                        c.send_data += c.sin.substr(8, len);
                    }
                    c.send_size += len;
                    c.sin.erase(0, 8 + len);
                    continue;
                }
                c.sending = false;
                c.sin.erase(0, 8);
                if (id != fs::sync::kDone) {
                    queue(c, tag("FAIL") + le32(9) + "bad chunk");
                    continue;
                }
                const size_t comma = c.send_arg.rfind(',');
                const std::string path = c.send_arg.substr(0, comma);
                send_mode_ = static_cast<uint32_t>(std::stoul(c.send_arg.substr(comma + 1)));
                add_file(path, c.send_data, len);
                if (!store_sends) files[path].size = c.send_size;
                queue(c, tag("OKAY") + le32(0));
                continue;
            }
            if (c.sin.size() < 8) return;
            const uint32_t id = rd32(c.sin, 0), len = rd32(c.sin, 4);
            if (c.sin.size() < 8 + len) return;
            const std::string arg = c.sin.substr(8, len);
            const bool is_stat = id == fs::sync::kStat || id == fs::sync::kSta2 || id == fs::sync::kLst2;
            if (is_stat && !held_path.empty() && arg == held_path && hold.load()) {
                held.store(true);
                return;  // answered once hold is cleared
            }
            c.sin.erase(0, 8 + len);
            if (id == fs::sync::kQuit) {
                c.close_after = true;
                return;
            }
            if (id == fs::sync::kStat || id == fs::sync::kSta2 || id == fs::sync::kLst2) {
                const Node* n = find(arg, id == fs::sync::kSta2);
                if (id == fs::sync::kStat) {
                    queue(c, n ? stat_v1(n->mode, static_cast<uint32_t>(size_of(*n)), static_cast<uint32_t>(n->mtime))
                            : stat_v1(0, 0, 0));
                } else {
                    const char* name = id == fs::sync::kSta2 ? "STA2" : "LST2";
                    queue(c, n ? stat_v2(name, 0, n->mode, size_of(*n), n->mtime) : stat_v2(name, 2, 0, 0, 0));
                }
            } else if (id == fs::sync::kList || id == fs::sync::kLis2) {
                const bool v2rec = id == fs::sync::kLis2;
                std::string out;
                const Node* dir = find(arg, true);
                if (dir && dir->readable) {
                    out += v2rec ? dent_v2(".", 0, dir->mode, 4096, dir->mtime) : dent_v1(".", dir->mode, 4096, 0);
                    out += v2rec ? dent_v2("..", 0, dir->mode, 4096, dir->mtime) : dent_v1("..", dir->mode, 4096, 0);
                    for (const std::string& name : children(arg)) {
                        const Node& n = files.at(arg + "/" + name);
                        out += v2rec ? dent_v2(name, 0, n.mode, size_of(n), n.mtime)
                                     : dent_v1(name, n.mode, static_cast<uint32_t>(size_of(n)),
                                               static_cast<uint32_t>(n.mtime));
                    }
                }
                out += v2rec ? done_v2() : done_v1();
                queue(c, out);
            } else if (id == fs::sync::kSend) {
                c.send_arg = arg;
                const std::string path = arg.substr(0, arg.rfind(','));
                if (path.rfind("/storage/emulated/0/ReadOnly/", 0) == 0) {
                    // refused at once, as adbd refuses a file it cannot create
                    const std::string msg = "Permission denied";
                    queue(c, tag("FAIL") + le32(static_cast<uint32_t>(msg.size())) + msg);
                    c.close_after = true;
                    return;
                }
                c.send_data.clear();
                c.send_size = 0;
                c.sending = true;
                sends.push_back(path);
            } else if (id == fs::sync::kRecv) {
                if (stall_recv) return;
                const Node* n = find(arg, true);
                if (!n || (n->mode & S_IFMT) != S_IFREG) {
                    const std::string msg = "No such file or directory";
                    queue(c, tag("FAIL") + le32(static_cast<uint32_t>(msg.size())) + msg);
                } else {
                    queue(c, fs::sync::data(n->data) + tag("DONE") + le32(0));
                }
            }
        }
    }

    // ---- shell: "{ <command>; } 2>&1; echo @rc=$?" ----

    std::string shell(Conn& c, const std::string& line)
    {
        const std::string prefix = "{ ", suffix = "; } 2>&1; echo @rc=$?";
        if (line.rfind(prefix, 0) != 0 || line.size() < prefix.size() + suffix.size() ||
            line.compare(line.size() - suffix.size(), suffix.size(), suffix) != 0)
            return "sh: not a wrapped command\n";
        const std::string cmd = line.substr(prefix.size(), line.size() - prefix.size() - suffix.size());
        commands.push_back(cmd);
        const std::vector<std::string> w = words(cmd);
        auto rc = [](int status, const std::string& text = {}) { return text + "@rc=" + std::to_string(status) + "\n"; };
        if (w.size() >= 4 && w[0] == "ls" && w[1] == "-a") {
            const Node* n = find(w[3], true);
            return n && n->readable ? rc(0) : rc(1, "ls: " + w[3] + ": Permission denied\n");
        }
        if (w.size() >= 3 && w[0] == "mkdir") {
            if (files.count(w[2])) return rc(1, "mkdir: '" + w[2] + "': File exists\n");
            add_dir(w[2]);
            return rc(0);
        }
        if (w.size() >= 3 && w[0] == "df") {
            if (df_delay.count()) c.timed.emplace_back(df_delay, std::string());
            return rc(0, "Filesystem     1K-blocks    Used Available Use% Mounted on\n"
                         "/dev/fuse        6082144 2097152   3985000  35% /storage/emulated\n");
        }
        if (!w.empty() && w[0] == "if") {
            // if COND; then A; else B; fi (rename, push): COND's tests, then
            // the branch's commands as they are written
            const auto then_at = std::find(w.begin(), w.end(), "then");
            const auto else_at = std::find(w.begin(), w.end(), "else");
            const auto fi_at = std::find(w.begin(), w.end(), "fi");
            if (then_at == w.end() || else_at == w.end() || fi_at == w.end()) return rc(2, "sh: bad if\n");
            const bool cond = test(std::vector<std::string>(w.begin() + 1, then_at));
            std::string out;
            const int status = cond ? run_list(std::vector<std::string>(then_at + 1, else_at), &out)
                                    : run_list(std::vector<std::string>(else_at + 1, fi_at), &out);
            return rc(status, out);
        }
        if (w.size() >= 4 && w[0] == "rm" && (w[1] == "-rf" || w[1] == "-rfv")) {
            // rm -rf[v] -- P ...: P's tree removed (not what is below an
            // undeletable prefix), rm_entry_time per entry; -rfv's pipeline
            // prints a "." every 64 entries as it goes; then the command's
            // own test of what is left
            const std::string& p = w[3];
            const bool verbose = w[1] == "-rfv";
            unsigned removed = 0;
            std::string errors;
            std::vector<std::string> tree;
            for (const auto& [path, node] : files)
                if (path == p || path.rfind(p + "/", 0) == 0) tree.push_back(path);
            // the deepest first; a folder only once it is empty
            for (auto it = tree.rbegin(); it != tree.rend(); ++it) {
                const std::string& path = *it;
                if (!undeletable.empty() && path.rfind(undeletable + "/", 0) == 0) {
                    errors += "rm: " + path + ": Permission denied\n";
                    continue;
                }
                const auto next = files.upper_bound(path);
                if (next != files.end() && next->first.rfind(path + "/", 0) == 0) {
                    errors += "rm: " + path + ": Directory not empty\n";
                    continue;
                }
                files.erase(path);
                removed++;
                if (verbose && removed % 64 == 0) c.timed.emplace_back(rm_entry_time * removed, ".\n");
            }
            c.timed.emplace_back(rm_entry_time * removed, verbose ? errors : std::string());
            const bool left = files.count(p) != 0;
            const bool told = std::find(w.begin(), w.end(), "some of it could not be removed") != w.end();
            if (!left) return rc(0);
            return rc(1, told ? "some of it could not be removed\n" : std::string());
        }
        if (w.size() >= 4 && w[0] == "cp" && w[1] == "--") {
            // cp -- SRC DST && chmod 644 DST
            const Node* n = find(w[2], true);
            if (!n) return rc(1, "cp: " + w[2] + ": No such file or directory\n");
            add_file(w[3], n->data);
            return rc(0);
        }
        if (w.size() >= 4 && w[0] == "rm" && w[1] == "-f") {
            std::string out;
            return rc(run_list(w, &out), out);
        }
        if (w.size() >= 4 && w[0] == "pm" && w[1] == "list" && w[2] == "packages") {
            std::string out;
            for (const auto& [name, path] : packages_) out += "package:" + path + "=" + name + "\n";
            return rc(0, out);
        }
        // pm compile -m FILTER -f PACKAGE
        if (w.size() == 6 && w[0] == "pm" && w[1] == "compile" && w[2] == "-m" && w[4] == "-f") {
            compiled.push_back(w[5]);
            filter = w[3];
            return rc(0, "Success\n");
        }
        if (w.size() >= 5 && w[0] == "pm" && w[1] == "install") {
            // pm install -r -t [--dexopt-compiler-filter F] APK; rc=$?; rm -f -- APK; ...
            size_t at = 4;
            filter = run_from_apk ? "run-from-apk" : "speed-profile";
            // what follows pm (; rc=$?; rm -f -- APK; (exit $rc)): its rm
            // as written, pm's status
            std::vector<std::string> tail;
            const auto semi = std::find(w.begin(), w.end(), ";");
            if (semi != w.end()) tail.assign(semi + 1, w.end());
            if (w[at] == "--dexopt-compiler-filter" && at + 2 < w.size()) {
                if (std::atoi(sdk.c_str()) < 35) {
                    // Android 14's pm: an exception, nothing installed
                    run_tail(tail);
                    return rc(255, "Exception occurred while executing 'install':\n"
                                   "java.lang.IllegalArgumentException: Unknown option --dexopt-compiler-filter\n"
                                   "\tat com.android.server.pm.PackageManagerShellCommand.makeInstallParams\n");
                }
                filter = w[at + 1];
                at += 2;
            }
            installed_from = w[at];
            if (!files.count(installed_from)) {
                run_tail(tail);
                return rc(1, "Failure [INSTALL_FAILED_INVALID_URI]\n");
            }
            const bool ok = pm_install.find("Success") != std::string::npos;
            if (ok && !package_after.empty())
                packages_[package_after] =
                    "/data/app/~~Zm9v" + std::to_string(++installs_) + "==/" + package_after + "-YmF6==/base.apk";
            run_tail(tail);
            return rc(ok ? 0 : 1, pm_install);
        }
        if (w.size() == 2 && w[0] == "getprop" && w[1] == "ro.build.version.sdk") {
            return sdk.empty() ? rc(1) : rc(0, sdk + "\n");
        }
        if (w.size() >= 4 && w[0] == "pm" && w[1] == "install-create") {
            // pm install-create -r -t [--dexopt-compiler-filter F]
            if (!create_reply.empty()) return rc(1, create_reply);
            session_filter = "speed-profile";
            for (size_t i = 4; i + 1 < w.size(); i++)
                if (w[i] == "--dexopt-compiler-filter") session_filter = w[i + 1];
            session_parts.clear();
            session = 1000 + ++installs_;
            return rc(0, "Success: created install session [" + std::to_string(session) + "]\n");
        }
        if (w.size() == 7 && w[0] == "pm" && w[1] == "install-write" && w[2] == "-S") {
            // pm install-write -S SIZE ID NAME PATH
            const Node* n = find(w[6], true);
            if (w[4] != std::to_string(session)) return rc(1, "java.lang.SecurityException: no session\n");
            if (!n || std::to_string(n->data.size()) != w[3]) return rc(1, "Error: failed to write; bad size\n");
            if (w[5] == fail_write) return rc(1, "Error: failed to write; " + w[5] + "\n");
            session_parts[w[5]] = n->data;
            return rc(0, "Success: streamed " + w[3] + " bytes\n");
        }
        if (w.size() >= 3 && w[0] == "pm" && w[1] == "install-commit") {
            // pm install-commit ID; rc=$?; rm -f -- DM; (exit $rc)
            std::vector<std::string> tail;
            const auto semi = std::find(w.begin(), w.end(), ";");
            if (semi != w.end()) tail.assign(semi + 1, w.end());
            const bool open = w[2] == std::to_string(session) && session_parts.count("base.apk");
            const bool ok = open && commit_reply.find("Success") != std::string::npos;
            if (ok) {
                committed_dm = session_parts.count("base.dm") ? session_parts["base.dm"] : std::string();
                filter = session_filter;
                if (!package_after.empty())
                    packages_[package_after] = "/data/app/~~Zm9v" + std::to_string(++installs_) + "==/" + package_after +
                                               "-YmF6==/base.apk";
            }
            session = 0;
            run_tail(tail);
            return rc(ok ? 0 : 1, open ? commit_reply : std::string("Failure [no session]\n"));
        }
        if (w.size() == 3 && w[0] == "pm" && w[1] == "install-abandon") {
            abandoned.push_back(w[2]);
            session = 0;
            return rc(0, "Success\n");
        }
        if (w.size() >= 3 && w[0] == "dumpsys" && w[1] == "package" &&
            std::find(w.begin(), w.end(), "Dexopt state:") != w.end()) {
            // dumpsys package PKG | grep -A 3 'Dexopt state:'
            return rc(0, "Dexopt state:\n  [" + w[2] + "]\n    path: /data/app/x/base.apk\n      arm64: [status=" +
                             filter + "] [reason=install]\n");
        }
        if (w.size() >= 3 && w[0] == "dumpsys" && w[1] == "package") {
            return rc(0, "    versionName=2.5.1\n");
        }
        // pm art: Android 14's ART service
        if (w.size() >= 4 && w[0] == "pm" && w[1] == "art" && std::atoi(sdk.c_str()) < 34)
            return rc(255, "Unknown command: art\n");
        if (w.size() >= 4 && w[0] == "pm" && w[1] == "art" && w[2] == "dump") {
            return rc(0, "[" + w[3] + "]\n  path: /data/app/x/base.apk\n    arm64: [status=" + filter +
                             "] [reason=install] [primary-abi]\n");
        }
        return rc(127, "sh: " + (w.empty() ? std::string() : w[0]) + ": not found\n");
    }

    // A name the storage's FUSE refuses (as Android's MediaProvider: " * :
    // < > ? \\ | and control characters)
    static bool refused_name(const std::string& path)
    {
        const std::string name = path.substr(path.rfind('/') + 1);
        for (unsigned char c : name)
            if (c < 0x20 || c == 0x7f || std::strchr("\"*:<>?\\|", c)) return true;
        return false;
    }

    // [ -e X ], [ -L X ], [ -d X ] joined by ||
    bool test(const std::vector<std::string>& w) const
    {
        bool any = false;
        for (size_t i = 0; i + 3 < w.size(); i++) {
            if (w[i] != "[" || w[i + 3] != "]") continue;
            const Node* n = find(w[i + 2], false);
            if (w[i + 1] == "-e" || w[i + 1] == "-L") any |= n != nullptr;
            if (w[i + 1] == "-d") any |= n && (n->mode & S_IFMT) == S_IFDIR;
        }
        return any;
    }

    // One command of a branch: rm -f, mv [-f] (a refused name fails it),
    // echo, true, false
    int run_simple(const std::vector<std::string>& w, std::string* out)
    {
        if (w.empty()) return 0;
        const bool quiet = std::find(w.begin(), w.end(), "2>/dev/null") != w.end();
        if (w[0] == "true") return 0;
        if (w[0] == "false") return 1;
        if (w[0] == "echo") {
            for (size_t i = 1; i < w.size(); i++) *out += (i > 1 ? " " : "") + w[i];
            *out += "\n";
            return 0;
        }
        if (w[0] == "rm" && w.size() >= 4 && w[1] == "-f" && w[2] == "--") {
            for (size_t i = 3; i < w.size() && w[i] != "2>/dev/null"; i++) files.erase(w[i]);
            return 0;
        }
        if (w[0] == "mv") {
            size_t at = 1;
            while (at < w.size() && w[at] != "--") at++;
            if (at + 2 >= w.size()) return 2;
            const std::string from = w[at + 1], to = w[at + 2];
            if (!files.count(from)) {
                if (!quiet) *out += "mv: " + from + ": No such file or directory\n";
                return 1;
            }
            if (refused_name(to)) {
                if (!quiet) *out += "mv: bad '" + from + "': Operation not permitted\n";
                return 1;
            }
            files.erase(to);
            std::map<std::string, Node> moved;
            for (auto it = files.begin(); it != files.end();) {
                if (it->first == from || it->first.rfind(from + "/", 0) == 0) {
                    moved[to + it->first.substr(from.size())] = it->second;
                    it = files.erase(it);
                } else {
                    ++it;
                }
            }
            files.insert(moved.begin(), moved.end());
            return 0;
        }
        *out += "sh: " + w[0] + ": not found\n";
        return 127;
    }

    // Commands joined by ; || && and { } groups
    int run_list(const std::vector<std::string>& w, std::string* out)
    {
        int status = 0;
        size_t i = 0;
        std::string op = ";";
        while (i < w.size()) {
            // the next part: a { } group or a simple command
            std::vector<std::string> part;
            bool group = false;
            if (w[i] == "{") {
                group = true;
                int depth = 0;
                size_t j = i;
                for (; j < w.size(); j++) {
                    if (w[j] == "{") depth++;
                    if (w[j] == "}" && --depth == 0) break;
                }
                part.assign(w.begin() + static_cast<long>(i) + 1, w.begin() + static_cast<long>(std::min(j, w.size())));
                i = j + 1;
            } else {
                while (i < w.size() && w[i] != ";" && w[i] != "||" && w[i] != "&&") part.push_back(w[i++]);
            }
            const bool go = op == ";" || (op == "||" && status != 0) || (op == "&&" && status == 0);
            if (go) status = group ? run_list(part, out) : run_simple(part, out);
            op = i < w.size() ? w[i] : ";";
            i++;
        }
        return status;
    }

    // pm install's tail: its rm as written
    void run_tail(const std::vector<std::string>& tail)
    {
        std::vector<std::string> part;
        std::string ignored;
        for (size_t i = 0; i <= tail.size(); i++) {
            if (i == tail.size() || tail[i] == ";") {
                if (!part.empty() && part[0] == "rm") run_simple(part, &ignored);
                part.clear();
            } else {
                part.push_back(tail[i]);
            }
        }
    }

public:
    std::string installed_from;
    std::string filter;  // the last install's compiler filter
    uint32_t send_mode_ = 0;
    // install sessions (pm install-create, -write, -commit, -abandon)
    std::string create_reply;                  // non-empty: install-create fails with it
    std::string fail_write;                    // the part whose install-write fails
    std::string commit_reply = "Success\n";    // install-commit's answer
    std::string committed_dm;                  // the last committed session's base.dm
    std::vector<std::string> abandoned;        // the sessions abandoned
    uint64_t session = 0;                      // the open session
    std::string session_filter;
    std::map<std::string, std::string> session_parts;

private:
    std::map<std::string, std::string> packages_;
    unsigned installs_ = 0;
    std::map<uint32_t, Conn> conns_;  // by host port
};

// fn on a thread while the test plays the guest, until it returns (or limit)
double play(Rig& rig, FakeAdbd& adbd, const std::function<void()>& fn,
            std::chrono::milliseconds limit = std::chrono::milliseconds(20000),
            const std::function<void(double)>& meanwhile = {})
{
    std::atomic<bool> done{false};
    const auto t0 = Clock::now();
    double seconds = 0;
    std::thread t([&] {
        fn();
        seconds = std::chrono::duration<double>(Clock::now() - t0).count();
        done.store(true);
    });
    while (!done.load() && Clock::now() - t0 < limit) {
        adbd.step(rig.g);
        if (meanwhile) meanwhile(std::chrono::duration<double>(Clock::now() - t0).count());
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    t.join();
    adbd.step(rig.g);
    return seconds;
}

// fns, each on a thread of its own, while the test plays the guest, until
// every one returned (or limit); meanwhile on the guest's thread
void play_all(Rig& rig, FakeAdbd& adbd, const std::vector<std::function<void()>>& fns,
              std::chrono::milliseconds limit = std::chrono::milliseconds(60000 * kSlow),
              const std::function<void(double)>& meanwhile = {})
{
    std::atomic<unsigned> left{static_cast<unsigned>(fns.size())};
    std::vector<std::thread> threads;
    for (const auto& fn : fns) threads.emplace_back([&left, fn] {
        fn();
        left.fetch_sub(1);
    });
    const auto t0 = Clock::now();
    while (left.load() && Clock::now() - t0 < limit) {
        adbd.step(rig.g);
        if (meanwhile) meanwhile(std::chrono::duration<double>(Clock::now() - t0).count());
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    for (auto& t : threads) t.join();
    adbd.step(rig.g);
}

// Until pred holds (true) or limit passes (false), on a worker's thread
bool wait_until(const std::function<bool()>& pred,
                std::chrono::milliseconds limit = std::chrono::milliseconds(20000 * kSlow))
{
    const auto end = Clock::now() + limit;
    while (!pred()) {
        if (Clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

double since(Clock::time_point t0) { return std::chrono::duration<double>(Clock::now() - t0).count(); }

std::string random_bytes(size_t n, unsigned seed)
{
    std::mt19937 gen(seed);
    std::string s(n, '\0');
    for (char& c : s) c = static_cast<char>(gen() & 0xff);
    return s;
}

std::string temp_path(const char* name)
{
    const char* dir = std::getenv("TMPDIR");
    std::string base = dir && *dir ? dir : "/tmp";
    if (base.back() != '/') base += '/';
    return base + "van-guest-files-" + std::to_string(::getpid()) + "-" + name;
}

// A host file of `size` zero bytes that takes no room (a hole)
bool sparse_file(const std::string& path, uint64_t size)
{
    const int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const bool ok = ::ftruncate(fd, static_cast<off_t>(size)) == 0;
    return ::close(fd) == 0 && ok;
}

bool write_file(const std::string& path, const std::string& data)
{
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    return std::fclose(f) == 0 && ok;
}

std::string read_file(const std::string& path)
{
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    std::string s;
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    std::fclose(f);
    return s;
}

const fs::Entry* named(const std::vector<fs::Entry>& v, const std::string& name)
{
    for (const auto& e : v)
        if (e.name == name) return &e;
    return nullptr;
}

const std::string kRoot = "/storage/emulated/0";

}  // namespace

TEST(sync_records)
{
    CHECK(fs::sync::request(fs::sync::kList, "/sdcard") == tag("LIST") + le32(7) + "/sdcard");
    CHECK(fs::sync::request(fs::sync::kQuit, "") == tag("QUIT") + le32(0));
    CHECK(fs::sync::done(1234) == tag("DONE") + le32(1234));
    // DATA chunks of at most 64 KiB
    const std::string big(70000, 'x');
    CHECK(fs::sync::data(big) == tag("DATA") + le32(65536) + big.substr(0, 65536) + tag("DATA") + le32(4464) +
                                     big.substr(65536));
    CHECK(fs::sync::data("") == "");

    // stat records, v1 and v2, at every split
    fs::sync::Stat st;
    size_t used = 0;
    const std::string s1 = stat_v1(S_IFREG | 0644, 99, 1700000000);
    for (size_t n = 0; n < s1.size(); n++) CHECK(fs::sync::stat(s1.substr(0, n), fs::sync::kStat, &st, &used) == fs::sync::Parse::Need);
    REQUIRE(fs::sync::stat(s1 + "rest", fs::sync::kStat, &st, &used) == fs::sync::Parse::Item);
    CHECK(used == 16u && st.mode == (S_IFREG | 0644) && st.size == 99u && st.mtime == 1700000000 && st.error == 0);
    const std::string s2 = stat_v2("STA2", 0, S_IFDIR | 0771, 5ull << 30, 1800000000);
    CHECK(s2.size() == fs::sync::kStatV2);
    for (size_t n = 4; n < s2.size(); n++) CHECK(fs::sync::stat(s2.substr(0, n), fs::sync::kSta2, &st, &used) == fs::sync::Parse::Need);
    REQUIRE(fs::sync::stat(s2, fs::sync::kSta2, &st, &used) == fs::sync::Parse::Item);
    CHECK(used == 72u && st.mode == (S_IFDIR | 0771) && st.size == (5ull << 30) && st.mtime == 1800000000);
    REQUIRE(fs::sync::stat(stat_v2("STA2", 13, 0, 0, 0), fs::sync::kSta2, &st, &used) == fs::sync::Parse::Item);
    CHECK(st.error == 13u);
    CHECK(fs::sync::stat(s2, fs::sync::kLst2, &st, &used) == fs::sync::Parse::Bad);  // another id

    // entries: a name with a newline and a NUL-free unicode one
    fs::sync::Dent d;
    const std::string e1 = dent_v1("new\nline", S_IFREG | 0660, 5, 7);
    for (size_t n = 0; n < e1.size(); n++) CHECK(fs::sync::dent(e1.substr(0, n), false, &d, &used) == fs::sync::Parse::Need);
    REQUIRE(fs::sync::dent(e1 + done_v1(), false, &d, &used) == fs::sync::Parse::Item);
    CHECK(used == e1.size() && d.name == "new\nline" && d.st.size == 5u && d.st.mtime == 7);
    CHECK(fs::sync::dent(done_v1(), false, &d, &used) == fs::sync::Parse::Done && used == 20u);
    const std::string e2 = dent_v2("日本語 file", 0, S_IFREG | 0660, 6ull << 30, 9);
    CHECK(e2.size() == fs::sync::kDentV2 + std::string("日本語 file").size());
    REQUIRE(fs::sync::dent(e2, true, &d, &used) == fs::sync::Parse::Item);
    CHECK(d.name == "日本語 file" && d.st.size == (6ull << 30) && used == e2.size());
    CHECK(fs::sync::dent(done_v2(), true, &d, &used) == fs::sync::Parse::Done && used == 76u);
    CHECK(fs::sync::dent(e1, true, &d, &used) == fs::sync::Parse::Bad);  // a v1 record in a v2 listing
    std::string longname = tag("DENT") + le32(0) + le32(0) + le32(0) + le32(5000);
    CHECK(fs::sync::dent(longname, false, &d, &used) == fs::sync::Parse::Bad);

    // RECV's records
    std::string_view chunk;
    std::string failmsg;
    const std::string r = tag("DATA") + le32(3) + "abc" + tag("DONE") + le32(0);
    for (size_t n = 0; n < 11; n++) CHECK(fs::sync::recv(r.substr(0, n), &chunk, &failmsg, &used) == fs::sync::Parse::Need);
    REQUIRE(fs::sync::recv(r, &chunk, &failmsg, &used) == fs::sync::Parse::Item);
    CHECK(chunk == "abc" && used == 11u);
    CHECK(fs::sync::recv(r.substr(11), &chunk, &failmsg, &used) == fs::sync::Parse::Done && used == 8u);
    CHECK(fs::sync::recv(tag("FAIL") + le32(4) + "nope", &chunk, &failmsg, &used) == fs::sync::Parse::Bad &&
          failmsg == "nope");
    CHECK(fs::sync::recv(tag("DATA") + le32(70000), &chunk, &failmsg, &used) == fs::sync::Parse::Bad);
    // SEND's answer
    CHECK(fs::sync::status(tag("OKAY") + le32(0), &failmsg, &used) == fs::sync::Parse::Item && used == 8u);
    CHECK(fs::sync::status(tag("FAIL") + le32(6) + "denied", &failmsg, &used) == fs::sync::Parse::Bad &&
          failmsg == "denied");
    CHECK(fs::sync::status(tag("FAIL") + le32(6) + "den", &failmsg, &used) == fs::sync::Parse::Need);
}

TEST(paths_quoting_and_tools)
{
    std::string out, why;
    CHECK(fs::normalize("/sdcard", &out, &why) && out == kRoot);
    CHECK(fs::normalize("/sdcard/Download//a b/", &out, &why) && out == kRoot + "/Download/a b");
    CHECK(fs::normalize("/", &out, &why) && out == "/");
    CHECK(fs::normalize("/sdcardx", &out, &why) && out == "/sdcardx");
    CHECK(!fs::normalize("sdcard", &out, &why));
    CHECK(!fs::normalize("/sdcard/../data", &out, &why) && why.find("..") != std::string::npos);
    CHECK(!fs::normalize("/sdcard/./x", &out, &why));
    CHECK(!fs::normalize(std::string("/sdcard/a\0b", 11), &out, &why));
    CHECK(!fs::normalize("/" + std::string(1100, 'a'), &out, &why));
    CHECK(fs::in_storage(kRoot + "/a", false) && !fs::in_storage(kRoot, false) && fs::in_storage(kRoot, true));
    CHECK(!fs::in_storage("/storage/emulated/01", false) && !fs::in_storage("/data/local/tmp", false));

    CHECK(fs::quote("it's") == "'it'\\''s'");
    CHECK(fs::quote("a b\nc$`") == "'a b\nc$`'");
    for (const std::string s : {"it's", "a b", "new\nline", "$(rm -rf /)", "''", "日本語"}) {
        const auto w = words(fs::quote(s));
        CHECK(w.size() == 1u && w[0] == s);
    }

    uint64_t avail = 0, total = 0;
    CHECK(fs::parse_df("Filesystem     1K-blocks    Used Available Use% Mounted on\n"
                       "/dev/fuse        6082144 2097152   3985000  35% /storage/emulated\n",
                       &avail, &total));
    CHECK(avail == 3985000ull * 1024 && total == 6082144ull * 1024);
    CHECK(!fs::parse_df("Filesystem 1K-blocks Used Available Use% Mounted on\n", &avail, &total));

    int status = 0;
    std::string text;
    CHECK(fs::parse_exit("mkdir: 'x': File exists\n@rc=1\n", &status, &text) && status == 1 &&
          text == "mkdir: 'x': File exists");
    CHECK(fs::parse_exit("a name with @rc=5 in it\n@rc=0\n", &status, &text) && status == 0);
    CHECK(!fs::parse_exit("no marker\n", &status, &text));

    CHECK(fs::install_code("Failure [INSTALL_FAILED_VERSION_DOWNGRADE: Downgrade detected]") ==
          "INSTALL_FAILED_VERSION_DOWNGRADE");
    CHECK(fs::install_code("Failure [INSTALL_PARSE_FAILED_NO_CERTIFICATES: no certs]") ==
          "INSTALL_PARSE_FAILED_NO_CERTIFICATES");
    CHECK(fs::install_code("Success").empty());
    const auto before = fs::parse_packages("package:/system/app/A/A.apk=com.a\n"
                                           "package:/data/app/~~x==/com.b-y==/base.apk=com.b\n");
    REQUIRE(before.size() == 2u);
    CHECK(before[1].first == "com.b" && before[1].second == "/data/app/~~x==/com.b-y==/base.apk");
    const auto after = fs::parse_packages("package:/system/app/A/A.apk=com.a\n"
                                          "package:/data/app/~~z==/com.b-w==/base.apk=com.b\n"
                                          "package:/data/app/~~q==/com.c-r==/base.apk=com.c\n");
    const auto changed = fs::changed_packages(before, after);
    CHECK(changed.size() == 2u && changed[0] == "com.b" && changed[1] == "com.c");
    CHECK(fs::parse_version("    versionCode=3 minSdk=24\n    versionName=1.2.3-beta\n") == "1.2.3-beta");
    CHECK(fs::parse_dexopt("[a.b]\n  path: /data/app/x/base.apk\n    arm64: [status=run-from-apk] [reason=install]\n") ==
          "run-from-apk");
    CHECK(fs::parse_dexopt("nothing").empty());
    CHECK(fs::plain_message("Exception occurred while executing 'install':\n"
                            "java.lang.IllegalArgumentException: Error: Failed to parse APK file: /x.apk\n"
                            "\tat com.android.server.pm.PackageManagerShellCommand.setParamsSize(X.java:710)\n"
                            "\tat android.os.Binder.shellCommand(Binder.java:1088)\n") ==
          "Exception occurred while executing 'install':\n"
          "java.lang.IllegalArgumentException: Error: Failed to parse APK file: /x.apk");
    CHECK(fs::plain_message("Failure [INSTALL_FAILED_VERSION_DOWNGRADE]\n") == "Failure [INSTALL_FAILED_VERSION_DOWNGRADE]");
    CHECK(fs::errno_text(13) == "no access");
}

TEST(operations_over_the_guest_vsock)
{
    fs::Bounds bounds;
    bounds.idle = std::chrono::milliseconds(3000);
    bounds.install = std::chrono::milliseconds(5000);
    fs::set_bounds(bounds);
    Rig rig;
    FakeAdbd adbd;
    std::string why;
    {
        // no run: at once
        std::vector<fs::Entry> v;
        CHECK(!fs::list(kRoot, &v, &why) && why == "the guest is not running");
    }
    REQUIRE(rig.g.probe());
    fs::run_started(&rig.vsock, vs::kAdbGuestPort, nullptr);

    // a listing of odd names, a link, a size over 4 GiB
    const std::vector<std::string> odd = {"a b.txt", "it's.txt", "new\nline", "日本語.txt", "$(id)"};
    for (const auto& n : odd) adbd.add_file(kRoot + "/" + n, n);
    adbd.add_dir(kRoot + "/Download");
    adbd.add_dir(kRoot + "/Android");
    adbd.add_dir(kRoot + "/Android/data");
    adbd.files[kRoot + "/Android/data"].readable = false;
    adbd.files[kRoot + "/big.mkv"] = Node{S_IFREG | 0660, {}, 1700000002, {}, 5ull << 30, true};
    adbd.files[kRoot + "/link"] = Node{S_IFLNK | 0777, {}, 1, kRoot + "/Download", 0, true};
    std::vector<fs::Entry> v;
    bool ok = false;
    play(rig, adbd, [&] { ok = fs::list("/sdcard/", &v, &why); });
    REQUIRE(ok);
    CHECK(v.size() == odd.size() + 4);
    CHECK(!named(v, ".") && !named(v, ".."));
    for (const auto& n : odd) {
        const fs::Entry* e = named(v, n);
        REQUIRE(e);
        CHECK(e->type == fs::Type::Regular && e->size == n.size() && e->mtime == 1700000001 && !e->symlink);
    }
    REQUIRE(named(v, "Download") && named(v, "Download")->type == fs::Type::Directory);
    REQUIRE(named(v, "big.mkv") && named(v, "big.mkv")->size == (5ull << 30));
    const fs::Entry* link = named(v, "link");
    REQUIRE(link);
    CHECK(link->symlink && link->type == fs::Type::Directory && (link->mode & S_IFMT) == S_IFLNK);
    // an unreadable folder, a missing one, a file
    ok = true;
    play(rig, adbd, [&] { ok = fs::list(kRoot + "/Android/data", &v, &why); });
    CHECK(!ok && why == "no access");
    play(rig, adbd, [&] { ok = fs::list(kRoot + "/nothing", &v, &why); });
    CHECK(!ok && why == "no such file or folder");
    play(rig, adbd, [&] { ok = fs::list(kRoot + "/a b.txt", &v, &why); });
    CHECK(!ok && why == "not a folder");

    // stat
    fs::Entry e;
    int rc = -2;
    play(rig, adbd, [&] { rc = fs::stat(kRoot + "/it's.txt", &e, &why); });
    CHECK(rc == 1 && e.name == "it's.txt" && e.type == fs::Type::Regular && e.size == 8u);
    play(rig, adbd, [&] { rc = fs::stat(kRoot + "/missing", &e, &why); });
    CHECK(rc == 0);

    // a push and its pull, byte for byte, with progress
    const std::string data = random_bytes(1536 * 1024 + 17, 1);
    const std::string host = temp_path("push.bin");
    const std::string back = temp_path("pull.bin");
    REQUIRE(write_file(host, data));
    const std::string guest = kRoot + "/Download/it's new file 日本 $(id) (1).bin";
    std::vector<std::pair<uint64_t, uint64_t>> seen;
    fs::Progress progress = [&](fs::Phase phase, uint64_t done, uint64_t total) {
        CHECK(phase == fs::Phase::Copy);
        seen.emplace_back(done, total);
        return true;
    };
    const unsigned doubles = adbd.double_wrtes;
    play(rig, adbd, [&] { ok = fs::push(host, guest, progress, &why); });
    if (!ok) std::fprintf(stderr, "push: %s\n", why.c_str());
    REQUIRE(ok);
    REQUIRE(adbd.files.count(guest));
    CHECK(adbd.files[guest].data == data);
    CHECK(adbd.send_mode_ == (S_IFREG | 0644));
    REQUIRE(!seen.empty());
    CHECK(seen.back().first == data.size() && seen.back().second == data.size());
    for (size_t i = 1; i < seen.size(); i++) CHECK(seen[i].first >= seen[i - 1].first);
    CHECK(adbd.double_wrtes == doubles);
    for (const auto& [path, node] : adbd.files) CHECK(path.find(".van-partial-") == std::string::npos);
    auto partials = [&] {
        unsigned n = 0;
        for (const auto& [path, node] : adbd.files) n += path.find("/.van-partial-") != std::string::npos;
        return n;
    };
    // a push over a folder's name: refused, nothing left
    play(rig, adbd, [&] { ok = fs::push(host, kRoot + "/Download", progress, &why); });
    CHECK(!ok && why == "a folder has that name");
    CHECK(partials() == 0u);
    // names the storage refuses (its final rename fails): no partial file left
    for (const std::string name : {"a*b.bin", "a:b.bin", "new\nline.bin", "a?b.bin"}) {
        play(rig, adbd, [&] { ok = fs::push(host, kRoot + "/Download/" + name, progress, &why); });
        CHECK(!ok && why == "the storage refused the name");
        CHECK(!adbd.files.count(kRoot + "/Download/" + name));
        CHECK(partials() == 0u);
    }
    // a SEND over adbd's 1024 bytes (the partial file's path, its mode):
    // refused before anything is sent; a folder of 950 bytes is fine
    const std::string deep = kRoot + "/" + std::string(1000 - kRoot.size(), 'd');
    unsigned before = adbd.connections;
    play(rig, adbd, [&] { ok = fs::push(host, deep + "/x", progress, &why); });
    CHECK(!ok && why.find("too long for a push") != std::string::npos && adbd.connections == before);
    const std::string shallower = kRoot + "/" + std::string(950 - kRoot.size(), 'e');
    play(rig, adbd, [&] { ok = fs::push(host, shallower + "/x", progress, &why); });
    CHECK(ok && adbd.files.count(shallower + "/x"));
    // a push that replaces a file
    adbd.add_file(kRoot + "/replace.txt", "old");
    play(rig, adbd, [&] { ok = fs::push(host, kRoot + "/replace.txt", progress, &why); });
    CHECK(ok && adbd.files[kRoot + "/replace.txt"].data == data);
    seen.clear();
    play(rig, adbd, [&] { ok = fs::pull(guest, back, progress, &why); });
    REQUIRE(ok);
    CHECK(read_file(back) == data);
    CHECK(access((back + ".partial").c_str(), F_OK) != 0);
    REQUIRE(!seen.empty());
    CHECK(seen.back().first == data.size() && seen.back().second == data.size());
    // an empty file both ways
    REQUIRE(write_file(host, ""));
    play(rig, adbd, [&] { ok = fs::push(host, kRoot + "/empty", progress, &why); });
    CHECK(ok && adbd.files.count(kRoot + "/empty") && adbd.files[kRoot + "/empty"].data.empty());
    play(rig, adbd, [&] { ok = fs::pull(kRoot + "/empty", back, progress, &why); });
    CHECK(ok && read_file(back).empty());

    // the guest's FAILs, the writes outside the storage
    REQUIRE(write_file(host, data));
    play(rig, adbd, [&] { ok = fs::push(host, kRoot + "/ReadOnly/x", progress, &why); });
    CHECK(!ok && why == "Permission denied");
    play(rig, adbd, [&] { ok = fs::pull(kRoot + "/missing", back, progress, &why); });
    CHECK(!ok && why == "no such file or folder");
    const unsigned conns = adbd.connections;
    CHECK(!fs::push(host, "/data/local/tmp/x", progress, &why) && why == "not within the shared storage");
    CHECK(!fs::remove(kRoot, &why) && !fs::rename(kRoot, kRoot + "/x", &why) && !fs::make_dir("/data/x", &why));
    CHECK(adbd.connections == conns);

    // mkdir, rename, remove, space
    play(rig, adbd, [&] { ok = fs::make_dir(kRoot + "/New folder", &why); });
    CHECK(ok && adbd.files.count(kRoot + "/New folder"));
    play(rig, adbd, [&] { ok = fs::make_dir(kRoot + "/New folder", &why); });
    CHECK(!ok && why.find("File exists") != std::string::npos);
    adbd.add_file(kRoot + "/New folder/inner", "x");
    play(rig, adbd, [&] { ok = fs::rename(kRoot + "/New folder", kRoot + "/Renamed 'one'", &why); });
    CHECK(ok && !adbd.files.count(kRoot + "/New folder") && adbd.files.count(kRoot + "/Renamed 'one'/inner"));
    play(rig, adbd, [&] { ok = fs::rename(kRoot + "/a b.txt", kRoot + "/Renamed 'one'", &why); });
    CHECK(!ok && why == "already exists" && adbd.files.count(kRoot + "/a b.txt"));
    play(rig, adbd, [&] { ok = fs::remove(kRoot + "/Renamed 'one'", &why); });
    CHECK(ok && !adbd.files.count(kRoot + "/Renamed 'one'") && !adbd.files.count(kRoot + "/Renamed 'one'/inner"));
    // a removal longer than the bound without progress (400 entries, 5 ms
    // each, the bound 700 ms): its heartbeat keeps it going
    bounds.idle = std::chrono::milliseconds(700);
    fs::set_bounds(bounds);
    adbd.add_dir(kRoot + "/Many");
    for (int i = 0; i < 399; i++) adbd.add_file(kRoot + "/Many/f" + std::to_string(i), "x");
    adbd.rm_entry_time = std::chrono::milliseconds(5);
    double took = play(rig, adbd, [&] { ok = fs::remove(kRoot + "/Many", &why); });
    if (!ok) std::fprintf(stderr, "remove: %s\n", why.c_str());
    CHECK(ok && !adbd.files.count(kRoot + "/Many") && !adbd.files.count(kRoot + "/Many/f7") && took > 1.5);
    adbd.rm_entry_time = std::chrono::milliseconds(0);
    bounds.idle = std::chrono::milliseconds(3000);
    fs::set_bounds(bounds);
    // what rm could not remove: its error and the runtime's words, no heartbeat
    adbd.add_dir(kRoot + "/Kept");
    for (int i = 0; i < 70; i++) adbd.add_file(kRoot + "/Kept/f" + std::to_string(i), "x");
    adbd.add_dir(kRoot + "/Kept/locked");
    adbd.add_file(kRoot + "/Kept/locked/x", "x");
    adbd.undeletable = kRoot + "/Kept/locked";
    play(rig, adbd, [&] { ok = fs::remove(kRoot + "/Kept", &why); });
    CHECK(!ok && why.find("Permission denied") != std::string::npos &&
          why.find("some of it could not be removed") != std::string::npos);
    CHECK(why.find("\n.\n") == std::string::npos && why.rfind(".\n", 0) != 0);
    CHECK(!adbd.files.count(kRoot + "/Kept/f3") && adbd.files.count(kRoot + "/Kept/locked/x"));
    adbd.undeletable.clear();
    uint64_t avail = 0, total = 0;
    play(rig, adbd, [&] { ok = fs::space(kRoot, &avail, &total, &why); });
    CHECK(ok && avail == 3985000ull * 1024 && total == 6082144ull * 1024);

    // installs: the copy removed, the package found, its version
    adbd.package_after = "dev.example.app";
    fs::InstallResult r;
    std::vector<fs::Phase> phases;
    fs::Progress phased = [&](fs::Phase phase, uint64_t, uint64_t) {
        if (phases.empty() || phases.back() != phase) phases.push_back(phase);
        return true;
    };
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, phased, &r); });
    if (!ok) std::fprintf(stderr, "install: %s\n", r.message.c_str());
    CHECK(ok && r.package == "dev.example.app" && r.version == "2.5.1" && r.message == "Success" && r.code.empty());
    CHECK(adbd.filter == "speed-profile" && r.dexopt == "speed-profile");
    CHECK(adbd.installed_from.rfind("/data/local/tmp/van-install-", 0) == 0 && !adbd.files.count(adbd.installed_from));
    CHECK(phases.size() == 2u && phases[0] == fs::Phase::Copy && phases[1] == fs::Phase::Install);
    // from the guest's storage: copied in the guest
    adbd.add_file(kRoot + "/Download/app.apk", "PK...");
    play(rig, adbd, [&] { ok = fs::install("", "/sdcard/Download/app.apk", fs::kInstallVerify, phased, &r); });
    CHECK(ok && r.package == "dev.example.app" && adbd.filter == "verify" && r.dexopt == "verify");
    bool copied = false;
    for (const auto& c : adbd.commands) copied |= c.rfind("cp -- '" + kRoot + "/Download/app.apk' '/data/local/tmp/", 0) == 0;
    CHECK(copied);
    CHECK(adbd.compiled.empty());
    // Android 13 and 14 (API 33, 34): their pm install has no compiler
    // filter option (an exception, nothing installed): the install takes
    // the guest's own filter, here ended at installd's limit, and the
    // package is compiled with verify after it
    adbd.sdk = "34";
    adbd.run_from_apk = true;
    const size_t before_34 = adbd.commands.size();
    play(rig, adbd, [&] { ok = fs::install("", "/sdcard/Download/app.apk", fs::kInstallVerify, phased, &r); });
    if (!ok) std::fprintf(stderr, "install on API 34: %s\n", r.message.c_str());
    CHECK(ok && r.package == "dev.example.app" && r.dexopt == "verify");
    CHECK(adbd.compiled == std::vector<std::string>{"dev.example.app"});
    bool option = false;
    for (size_t i = before_34; i < adbd.commands.size(); i++)
        option |= adbd.commands[i].find("--dexopt-compiler-filter") != std::string::npos;
    CHECK(!option);
    // without the flag on API 34: no compile after it
    adbd.compiled.clear();
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, phased, &r); });
    CHECK(ok && r.dexopt == "run-from-apk" && adbd.compiled.empty());
    // Android 13 (API 33): the same, its status from the package's dump
    // (no pm art)
    adbd.sdk = "33";
    play(rig, adbd, [&] { ok = fs::install("", "/sdcard/Download/app.apk", fs::kInstallVerify, phased, &r); });
    if (!ok) std::fprintf(stderr, "install on API 33: %s\n", r.message.c_str());
    CHECK(ok && r.dexopt == "verify" && adbd.compiled.size() == 1u);
    adbd.sdk = "37";
    adbd.run_from_apk = false;
    adbd.pm_install = "Failure [INSTALL_FAILED_VERSION_DOWNGRADE: Downgrade detected: Update version code 1 is older than current 2]\n";
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, phased, &r); });
    CHECK(!ok && r.code == "INSTALL_FAILED_VERSION_DOWNGRADE" && r.message.find("Downgrade") != std::string::npos);
    CHECK(!adbd.files.count(adbd.installed_from));
    CHECK(!fs::install("", "", 0, phased, &r));

    // a cancel from the progress, mid-push
    const std::string huge = random_bytes(8 << 20, 2);
    REQUIRE(write_file(host, huge));
    int calls = 0;
    uint64_t at_cancel = 0;
    fs::Progress cancel = [&](fs::Phase, uint64_t done, uint64_t) {
        at_cancel = done;
        return ++calls < 3;
    };
    adbd.ack_delay = std::chrono::milliseconds(40);  // 32 WRTEs: over a second
    double secs = play(rig, adbd, [&] { ok = fs::push(host, kRoot + "/huge.bin", cancel, &why); });
    adbd.ack_delay = std::chrono::milliseconds(0);
    CHECK(!ok && why == "cancelled" && secs < 1.0);
    CHECK(at_cancel > 0 && at_cancel < huge.size() && !adbd.files.count(kRoot + "/huge.bin"));
    bool removed = false;  // the partial file's removal after the cancel
    for (const auto& c : adbd.commands) removed |= c.rfind("rm -f -- '" + kRoot + "/.van-partial-", 0) == 0;
    CHECK(removed);

    // the run's stop during a pull that gets no answer
    adbd.stall_recv = true;
    adbd.add_file(kRoot + "/stalled", "x");
    bool stopped = false;
    secs = play(rig, adbd, [&] { ok = fs::pull(kRoot + "/stalled", back, progress, &why); },
                std::chrono::milliseconds(20000), [&](double t) {
                    if (t > 0.5 && !stopped) {
                        stopped = true;
                        fs::run_stopping();
                    }
                });
    CHECK(!ok && why == "the guest stopped" && secs < 1.5);
    CHECK(access((back + ".partial").c_str(), F_OK) != 0);
    play(rig, adbd, [&] { ok = fs::list(kRoot, &v, &why); });
    CHECK(!ok && why == "the guest is not running");

    // a guest that answers nothing: the bound
    fs::run_started(&rig.vsock, vs::kAdbGuestPort, nullptr);
    adbd.stall_recv = false;
    adbd.silent = true;
    bounds.idle = std::chrono::milliseconds(700);
    fs::set_bounds(bounds);
    secs = play(rig, adbd, [&] { ok = fs::list(kRoot, &v, &why); });
    CHECK(!ok && why.find("did not answer") != std::string::npos && secs >= 0.6 && secs < 2.0);
    adbd.silent = false;
    bounds.idle = std::chrono::milliseconds(3000);
    fs::set_bounds(bounds);

    // a guest without stat_v2 and ls_v2: the v1 records
    adbd.v2 = false;
    play(rig, adbd, [&] { ok = fs::list(kRoot, &v, &why); });
    REQUIRE(ok);
    REQUIRE(named(v, "new\nline") && named(v, "new\nline")->type == fs::Type::Regular);
    CHECK(named(v, "Download") && named(v, "Download")->type == fs::Type::Directory);
    CHECK(named(v, "link") && named(v, "link")->symlink);
    play(rig, adbd, [&] { rc = fs::stat(kRoot + "/a b.txt", &e, &why); });
    CHECK(rc == 1 && e.size == 7u);
    play(rig, adbd, [&] { rc = fs::stat(kRoot + "/missing", &e, &why); });
    CHECK(rc == 0);
    REQUIRE(write_file(host, data));
    play(rig, adbd, [&] { ok = fs::push(host, kRoot + "/v1.bin", progress, &why) && fs::pull(kRoot + "/v1.bin", back, progress, &why); });
    CHECK(ok && read_file(back) == data);

    fs::run_stopping();
    ::unlink(host.c_str());
    ::unlink(back.c_str());
}

namespace {

// A zip archive of stored entries (PKWARE's APPNOTE)
std::string stored_zip(const std::vector<std::pair<std::string, std::string>>& entries)
{
    auto p16 = [](std::string& s, uint32_t v) {
        s.push_back(static_cast<char>(v & 0xff));
        s.push_back(static_cast<char>((v >> 8) & 0xff));
    };
    auto p32 = [&](std::string& s, uint32_t v) {
        p16(s, v & 0xffff);
        p16(s, v >> 16);
    };
    std::string z, dir;
    for (const auto& [name, data] : entries) {
        const uint32_t crc = prof::crc32(data), at = static_cast<uint32_t>(z.size());
        const auto size = static_cast<uint32_t>(data.size());
        p32(z, 0x04034b50);
        for (uint32_t v : {10u, 0u, 0u, 0u, 0x21u}) p16(z, v);
        p32(z, crc);
        p32(z, size);
        p32(z, size);
        p16(z, static_cast<uint32_t>(name.size()));
        p16(z, 0);
        z += name + data;
        p32(dir, 0x02014b50);
        for (uint32_t v : {10u, 10u, 0u, 0u, 0u, 0x21u}) p16(dir, v);
        p32(dir, crc);
        p32(dir, size);
        p32(dir, size);
        for (uint32_t v : {static_cast<uint32_t>(name.size()), 0u, 0u, 0u, 0u}) p16(dir, v);
        p32(dir, 0);
        p32(dir, at);
        dir += name;
    }
    const auto dir_at = static_cast<uint32_t>(z.size());
    z += dir;
    p32(z, 0x06054b50);
    for (uint32_t v : {0u, 0u, static_cast<uint32_t>(entries.size()), static_cast<uint32_t>(entries.size())}) p16(z, v);
    p32(z, static_cast<uint32_t>(dir.size()));
    p32(z, dir_at);
    p16(z, 0);
    return z;
}

// An APK of a classes.dex (12 types, 20 methods) with a baseline profile
// of version 010 for it (its checksum and method ids), or without one
std::string apk_with_profile(bool with_profile)
{
    std::string dex("dex\n039\0", 8);
    dex.resize(0x70, '\0');
    dex[0x40] = 12;
    dex[0x58] = 20;
    dex += "code";
    std::vector<std::pair<std::string, std::string>> e = {{"AndroidManifest.xml", "manifest"}, {"classes.dex", dex}};
    if (with_profile) {
        prof::Profile p;
        prof::DexProfile d;
        d.key = "classes.dex";
        d.checksum = prof::crc32(dex);
        d.method_ids = 20;
        d.classes = {2, 5};
        d.flags.assign(20, 0);
        d.flags[1] = prof::kHot | prof::kStartup;
        d.flags[7] = prof::kStartup | prof::kPostStartup;
        p.dexes.push_back(d);
        e.emplace_back(prof::kBaselineEntry, prof::write(p, prof::kVersionP));
    }
    return stored_zip(e);
}

// The .dm's primary.prof (its version and first bytes)
std::string primary_prof(const std::string& dm)
{
    const prof::Reader read = [&dm](uint64_t offset, void* buf, size_t len) {
        if (offset > dm.size() || len > dm.size() - offset) return false;
        std::memcpy(buf, dm.data() + offset, len);
        return true;
    };
    std::vector<prof::ZipEntry> entries;
    std::string why, out;
    if (!prof::zip_directory(read, dm.size(), &entries, &why) || entries.size() != 1 ||
        entries[0].name != "primary.prof" || !prof::zip_read(read, dm.size(), entries[0], SIZE_MAX, &out, &why))
        return "<bad>";
    return out;
}

bool no_copies_left(const FakeAdbd& adbd)
{
    for (const auto& [path, node] : adbd.files)
        if (path.rfind("/data/local/tmp/van-install-", 0) == 0) return false;
    return true;
}

}  // namespace

// Installs with a .dm of the APK's baseline profile: an install session
// with base.apk and base.dm (015 for API 37, 010 for API 30), the copies
// removed, the result's profile and dm; with the verify filter; a .dm the
// guest refuses at the commit and a session whose .dm write fails (its
// session abandoned) installed again without it; an APK without a
// profile, a guest file and a guest whose API level is unknown installed
// as before, without a session
TEST(install_with_the_baseline_profile)
{
    fs::Bounds bounds;
    bounds.idle = std::chrono::milliseconds(3000);
    bounds.install = std::chrono::milliseconds(5000);
    fs::set_bounds(bounds);
    Rig rig;
    FakeAdbd adbd;
    REQUIRE(rig.g.probe());
    fs::run_started(&rig.vsock, vs::kAdbGuestPort, nullptr);
    adbd.package_after = "dev.example.profiled";
    const std::string host = temp_path("profiled.apk");
    const std::string plain = temp_path("plain.apk");
    REQUIRE(write_file(host, apk_with_profile(true)));
    REQUIRE(write_file(plain, apk_with_profile(false)));
    const fs::Progress none = [](fs::Phase, uint64_t, uint64_t) { return true; };
    auto sessions = [&] {
        return std::count_if(adbd.commands.begin(), adbd.commands.end(),
                             [](const std::string& c) { return c.rfind("pm install-create", 0) == 0; });
    };
    fs::InstallResult r;
    bool ok = false;

    // API 37: profile 015 in base.dm
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, none, &r); });
    if (!ok) std::fprintf(stderr, "install: %s\n", r.message.c_str());
    CHECK(ok && r.dm && r.message == "Success" && r.package == "dev.example.profiled");
    CHECK(r.profile.rfind("profile 015: 1 dex files, 1 hot, 2 startup, 1 post-startup methods, 2 classes", 0) == 0);
    CHECK(primary_prof(adbd.committed_dm).compare(0, 8, std::string("pro\0" "015\0", 8)) == 0);
    CHECK(adbd.filter == "speed-profile" && r.dexopt == "speed-profile");
    CHECK(sessions() == 1 && adbd.abandoned.empty() && no_copies_left(adbd));
    bool streamed_apk = false, streamed_dm = false;
    for (const auto& c : adbd.commands) {
        streamed_apk |= c.rfind("pm install-write -S ", 0) == 0 && c.find(" base.apk '/data/local/tmp/van-install-") != std::string::npos;
        streamed_dm |= c.rfind("pm install-write -S ", 0) == 0 && c.find(" base.dm '/data/local/tmp/van-install-") != std::string::npos &&
                       c.find(".dm'") != std::string::npos;
    }
    CHECK(streamed_apk && streamed_dm);

    // API 30: profile 010
    adbd.sdk = "30";
    adbd.committed_dm.clear();
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, none, &r); });
    CHECK(ok && r.dm && r.profile.rfind("profile 010", 0) == 0);
    CHECK(primary_prof(adbd.committed_dm).compare(0, 8, std::string("pro\0" "010\0", 8)) == 0);
    CHECK(adbd.filter == "speed-profile" && r.dexopt == "speed-profile" && no_copies_left(adbd));
    adbd.sdk = "37";
    // the verify filter on the session (API 35 on)
    adbd.committed_dm.clear();
    play(rig, adbd, [&] { ok = fs::install(host, "", fs::kInstallVerify, none, &r); });
    CHECK(ok && r.dm && r.profile.rfind("profile 015", 0) == 0 && !adbd.committed_dm.empty());
    CHECK(adbd.filter == "verify" && r.dexopt == "verify" && no_copies_left(adbd) && adbd.compiled.empty());
    // the verify filter on API 34, whose pm has no option for it: no .dm
    // (the install's own dexopt would compile its methods), the plain
    // install compiled with verify after it
    adbd.sdk = "34";
    const auto sessions_34 = sessions();
    play(rig, adbd, [&] { ok = fs::install(host, "", fs::kInstallVerify, none, &r); });
    CHECK(ok && !r.dm && r.profile == "the verify filter before API 35" && sessions() == sessions_34);
    CHECK(adbd.compiled == std::vector<std::string>{"dev.example.profiled"});
    CHECK(adbd.filter == "verify" && r.dexopt == "verify" && no_copies_left(adbd));
    adbd.compiled.clear();
    adbd.sdk = "37";

    // the commit refuses the .dm: installed again without it
    adbd.commit_reply = "Failure [INSTALL_FAILED_BAD_DEX_METADATA: Invalid dex metadata file]\n";
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, none, &r); });
    CHECK(ok && !r.dm && r.message == "Success" && r.code.empty());
    CHECK(r.profile == "the guest refused the .dm: INSTALL_FAILED_BAD_DEX_METADATA");
    CHECK(adbd.installed_from.rfind("/data/local/tmp/van-install-", 0) == 0 && no_copies_left(adbd));
    adbd.commit_reply = "Success\n";
    // a commit's other failure is the install's
    adbd.commit_reply = "Failure [INSTALL_FAILED_VERSION_DOWNGRADE: Downgrade detected]\n";
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, none, &r); });
    CHECK(!ok && r.code == "INSTALL_FAILED_VERSION_DOWNGRADE" && no_copies_left(adbd));
    adbd.commit_reply = "Success\n";

    // base.dm's write fails: the session abandoned, the plain install
    adbd.fail_write = "base.dm";
    const auto before = sessions();
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, none, &r); });
    CHECK(ok && !r.dm && r.profile.find("the guest refused the .dm: Error: failed to write") == 0);
    CHECK(sessions() == before + 1 && adbd.abandoned.size() == 1u && no_copies_left(adbd));
    adbd.fail_write.clear();
    // install-create fails: the plain install
    adbd.create_reply = "Error: java.lang.IllegalStateException: too many sessions\n";
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, none, &r); });
    CHECK(ok && !r.dm && r.profile.find("too many sessions") != std::string::npos && no_copies_left(adbd));
    adbd.create_reply.clear();

    // no profile, a guest file, an unknown API level: no session
    const auto sessions_now = sessions();
    play(rig, adbd, [&] { ok = fs::install(plain, "", 0, none, &r); });
    CHECK(ok && !r.dm && r.profile == "no baseline profile");
    adbd.add_file(kRoot + "/Download/profiled.apk", apk_with_profile(true));
    play(rig, adbd, [&] { ok = fs::install("", "/sdcard/Download/profiled.apk", 0, none, &r); });
    CHECK(ok && !r.dm && r.profile == "the APK is the guest's file");
    adbd.sdk.clear();
    play(rig, adbd, [&] { ok = fs::install(host, "", 0, none, &r); });
    CHECK(ok && !r.dm && r.profile == "the guest's API level is not known");
    CHECK(sessions() == sessions_now && no_copies_left(adbd));

    CHECK(fs::parse_session("Success: created install session [1234567]\n") == 1234567u);
    CHECK(fs::parse_session("Success: created install session []") == 0u);
    CHECK(fs::parse_session("Error: no") == 0u);

    fs::run_stopping();
    ::unlink(host.c_str());
    ::unlink(plain.c_str());
}

// The quick lane beside a transfer: listings (and a stat, the free space,
// a folder made and renamed, a file removed) while a 200 MiB push runs,
// each within its time alone, the push still running at its end
TEST(lanes_quick_operations_beside_a_200_mib_push)
{
    fs::Bounds bounds;
    bounds.idle = std::chrono::milliseconds(3000 * kSlow);
    bounds.install = std::chrono::milliseconds(5000 * kSlow);
    fs::set_bounds(bounds);
    Rig rig;
    FakeAdbd adbd;
    REQUIRE(rig.g.probe());
    fs::run_started(&rig.vsock, vs::kAdbGuestPort, nullptr);
    adbd.add_dir(kRoot + "/Download");
    for (int i = 0; i < 40; i++) adbd.add_file(kRoot + "/Download/f" + std::to_string(i), "x");
    adbd.add_file(kRoot + "/Download/gone.txt", "x");
    adbd.store_sends = false;

    std::vector<fs::Entry> v;
    std::string why;
    bool ok = false;
    double alone = 1e9;
    for (int i = 0; i < 3; i++) {
        const double t = play(rig, adbd, [&] { ok = fs::list(kRoot + "/Download", &v, &why); });
        REQUIRE(ok && v.size() == 41u);
        alone = std::min(alone, t);
    }

    const std::string big = temp_path("big.bin");
    // 200 MiB; 32 under the sanitizers (200 take ASan's build 166 s)
    constexpr uint64_t kBig = (kSlow > 1 ? 32ull : 200ull) << 20;
    REQUIRE(sparse_file(big, kBig));
    std::atomic<uint64_t> pushed{0};
    std::atomic<bool> push_ended{false};
    bool push_ok = false;
    std::string push_why;
    double push_secs = 0;
    struct Quick {
        std::string what;
        bool ok = false;
        double seconds = 0;
        bool beside = false;  // the push still ran at its end
        std::string why;
    };
    std::vector<Quick> quick;
    play_all(rig, adbd,
             {[&] {
                  const auto t0 = Clock::now();
                  push_ok = fs::push(big, kRoot + "/big.bin",
                                     [&](fs::Phase, uint64_t done, uint64_t) {
                                         pushed.store(done);
                                         return true;
                                     },
                                     &push_why);
                  push_secs = since(t0);
                  push_ended.store(true);
              },
              [&] {
                  wait_until([&] { return pushed.load() >= (8u << 20) || push_ended.load(); });
                  auto timed = [&](const std::string& what, const std::function<bool(std::string*)>& op) {
                      Quick q;
                      q.what = what;
                      const auto t0 = Clock::now();
                      q.ok = op(&q.why);
                      q.seconds = since(t0);
                      q.beside = !push_ended.load();
                      quick.push_back(q);
                  };
                  for (int i = 0; i < 5; i++) {
                      timed("list", [&](std::string* w) {
                          std::vector<fs::Entry> listed;
                          return fs::list(kRoot + "/Download", &listed, w) && listed.size() == 41u;
                      });
                  }
                  timed("stat", [&](std::string* w) {
                      fs::Entry e;
                      return fs::stat(kRoot + "/Download/f3", &e, w) == 1;
                  });
                  timed("space", [&](std::string* w) {
                      uint64_t a = 0, t = 0;
                      return fs::space(kRoot, &a, &t, w);
                  });
                  timed("mkdir", [&](std::string* w) { return fs::make_dir(kRoot + "/Made", w); });
                  timed("rename", [&](std::string* w) { return fs::rename(kRoot + "/Made", kRoot + "/Renamed", w); });
                  timed("remove a file", [&](std::string* w) { return fs::remove(kRoot + "/Download/gone.txt", w); });
              }});
    if (!push_ok) std::fprintf(stderr, "push: %s\n", push_why.c_str());
    CHECK(push_ok);
    CHECK(adbd.files.count(kRoot + "/big.bin") && adbd.files[kRoot + "/big.bin"].size == kBig);
    REQUIRE(quick.size() == 10u);
    double most = 0;
    for (const Quick& q : quick) {
        if (!q.ok || !q.beside || q.seconds >= 1.0 * kSlow)
            std::fprintf(stderr, "%s: %s in %.3f s, %s the push\n", q.what.c_str(), q.ok ? "ok" : q.why.c_str(),
                         q.seconds, q.beside ? "beside" : "after");
        CHECK(q.ok);
        CHECK(q.beside);
        CHECK(q.seconds < 1.0 * kSlow);
        if (q.what == "list") most = std::max(most, q.seconds);
    }
    CHECK(adbd.files.count(kRoot + "/Renamed") && !adbd.files.count(kRoot + "/Download/gone.txt"));
    std::fprintf(stderr, "a listing alone %.3f s, beside the %u MiB push at most %.3f s; the push %.1f s\n", alone,
                 static_cast<unsigned>(kBig >> 20), most, push_secs);
    fs::run_stopping();
    ::unlink(big.c_str());
}

// The transfers' queue: one at a time in the order of their calls, the
// queued ones told their place (Queued, the transfers ahead), a queued
// one's cancel before it reaches the guest, a running one's cancel
// letting the next one start, a folder's removal in its turn, the run's
// stop ending the running and the queued ones
TEST(lanes_transfers_queue_in_order_and_cancel)
{
    fs::Bounds bounds;
    bounds.idle = std::chrono::milliseconds(3000 * kSlow);
    bounds.install = std::chrono::milliseconds(5000 * kSlow);
    fs::set_bounds(bounds);
    Rig rig;
    FakeAdbd adbd;
    REQUIRE(rig.g.probe());
    fs::run_started(&rig.vsock, vs::kAdbGuestPort, nullptr);
    adbd.store_sends = false;
    adbd.ack_delay = std::chrono::milliseconds(2);
    const std::string big = temp_path("queue-big.bin"), small = temp_path("queue-small.bin");
    REQUIRE(sparse_file(big, 24ull << 20));
    REQUIRE(write_file(small, random_bytes(100000, 3)));

    // what each transfer's progress saw, in order
    struct Seen {
        std::mutex mu;
        std::vector<std::pair<fs::Phase, uint64_t>> reports;
        std::atomic<bool> copying{false};
        std::atomic<bool> queued{false};
        int cancel_after_queued = -1;  // its progress cancels at this Queued report (from 1)
        uint64_t cancel_after_bytes = 0;
        fs::Progress progress()
        {
            return [this](fs::Phase phase, uint64_t done, uint64_t) {
                std::lock_guard lock(mu);
                reports.emplace_back(phase, done);
                if (phase == fs::Phase::Queued) queued.store(true);
                if (phase == fs::Phase::Copy) copying.store(true);
                const auto n = std::count_if(reports.begin(), reports.end(),
                                             [](const auto& r) { return r.first == fs::Phase::Queued; });
                if (phase == fs::Phase::Queued && cancel_after_queued > 0 && n >= cancel_after_queued) return false;
                if (phase == fs::Phase::Copy && cancel_after_bytes && done >= cancel_after_bytes) return false;
                return true;
            };
        }
        std::vector<std::pair<fs::Phase, uint64_t>> got()
        {
            std::lock_guard lock(mu);
            return reports;
        }
    };

    // A running; B, C, D queued in that order (each once the one before
    // is in); D cancelled at its second report; a folder's removal after
    // them, called while its lstat waits for the guest (held until E is
    // queued); E called after it, queued behind it
    Seen a, b, c, d, e;
    d.cancel_after_queued = 2;
    adbd.add_dir(kRoot + "/Old");
    for (int i = 0; i < 10; i++) adbd.add_file(kRoot + "/Old/f" + std::to_string(i), "x");
    adbd.held_path = kRoot + "/Old";
    adbd.hold.store(true);
    bool ok_a = false, ok_b = false, ok_c = false, ok_d = true, ok_e = false, ok_rm = false;
    std::string why_a, why_b, why_c, why_d, why_e, why_rm;
    play_all(rig, adbd,
             {[&] { ok_a = fs::push(big, kRoot + "/A.bin", a.progress(), &why_a); },
              [&] {
                  wait_until([&] { return a.copying.load(); });
                  ok_b = fs::push(small, kRoot + "/B.bin", b.progress(), &why_b);
              },
              [&] {
                  wait_until([&] { return b.queued.load(); });
                  ok_c = fs::push(small, kRoot + "/C.bin", c.progress(), &why_c);
              },
              [&] {
                  wait_until([&] { return c.queued.load(); });
                  ok_d = fs::push(small, kRoot + "/D.bin", d.progress(), &why_d);
              },
              [&] {
                  wait_until([&] { return d.queued.load(); });
                  ok_rm = fs::remove(kRoot + "/Old", &why_rm);
              },
              [&] {
                  // the removal's lstat at the guest, unanswered
                  wait_until([&] { return adbd.held.load(); });
                  ok_e = fs::push(small, kRoot + "/E.bin", e.progress(), &why_e);
              }},
             std::chrono::milliseconds(60000 * kSlow), [&](double) {
                 if (adbd.hold.load() && e.queued.load()) adbd.hold.store(false);
             });
    CHECK(adbd.held.load() && !adbd.hold.load());
    CHECK(ok_a && ok_b && ok_c && ok_e && ok_rm);
    CHECK(!ok_d && why_d == "cancelled");
    // the guest saw them one after the other, in order, D never
    const std::vector<std::string> order = {"A.bin", "B.bin", "C.bin", "E.bin"};
    std::vector<std::string> sent;
    for (const std::string& path : adbd.sends) sent.push_back(path.substr(path.rfind('/') + 1));
    REQUIRE(sent.size() == 4u);
    for (size_t i = 0; i < 4; i++) CHECK(sent[i].find(".van-partial-") == 0);
    CHECK(adbd.files.count(kRoot + "/A.bin") && adbd.files.count(kRoot + "/B.bin") &&
          adbd.files.count(kRoot + "/C.bin") && adbd.files.count(kRoot + "/E.bin"));
    CHECK(!adbd.files.count(kRoot + "/D.bin") && !adbd.files.count(kRoot + "/Old"));
    // the order of the renames over the targets (each push's last command)
    std::vector<std::string> renamed;
    size_t rm_at = 0;
    for (const std::string& cmd : adbd.commands) {
        for (const std::string& name : order)
            if (cmd.find("mv -f -- ") != std::string::npos && cmd.find("/" + name + "'") != std::string::npos)
                renamed.push_back(name);
        if (cmd.rfind("rm -rfv -- '" + kRoot + "/Old'", 0) == 0) rm_at = renamed.size();
    }
    CHECK(renamed == order);
    // the folder's removal after C, before E (called after it, while its
    // lstat ran)
    CHECK(rm_at == 3u);
    // A never waited; B one ahead (A), C two (A, B), then one; D two
    auto queued_places = [](const std::vector<std::pair<fs::Phase, uint64_t>>& r) {
        std::vector<uint64_t> places;
        for (const auto& [phase, done] : r)
            if (phase == fs::Phase::Queued && (places.empty() || places.back() != done)) places.push_back(done);
        return places;
    };
    const auto ra = a.got(), rb = b.got(), rc = c.got(), rd = d.got();
    CHECK(queued_places(ra).empty());
    REQUIRE(!rb.empty() && !rc.empty() && !rd.empty());
    CHECK(rb.front().first == fs::Phase::Queued && rb.front().second == 1u);
    CHECK(rc.front().first == fs::Phase::Queued && rc.front().second == 2u);
    CHECK(rd.front().first == fs::Phase::Queued && rd.front().second == 3u);
    CHECK(queued_places(rc) == (std::vector<uint64_t>{2, 1}));
    CHECK(std::all_of(rd.begin(), rd.end(), [](const auto& r) { return r.first == fs::Phase::Queued; }));
    // each one's reports: Queued ones first, then the copy's
    for (const auto* r : {&rb, &rc}) {
        bool copy = false;
        for (const auto& [phase, done] : *r) {
            if (phase == fs::Phase::Copy) copy = true;
            CHECK(!(copy && phase == fs::Phase::Queued));
        }
        CHECK(copy);
    }

    // a running transfer's cancel: the next one starts, nothing left of it
    Seen f, g;
    f.cancel_after_bytes = 4u << 20;
    bool ok_f = true, ok_g = false;
    std::string why_f, why_g;
    double g_waited = 0;
    play_all(rig, adbd,
             {[&] { ok_f = fs::push(big, kRoot + "/F.bin", f.progress(), &why_f); },
              [&] {
                  wait_until([&] { return f.copying.load(); });
                  const auto t0 = Clock::now();
                  ok_g = fs::push(small, kRoot + "/G.bin", g.progress(), &why_g);
                  g_waited = since(t0);
              }});
    CHECK(!ok_f && why_f == "cancelled");
    CHECK(ok_g && adbd.files.count(kRoot + "/G.bin") && !adbd.files.count(kRoot + "/F.bin"));
    CHECK(g_waited < 2.0 * kSlow);
    unsigned partials = 0;
    for (const auto& [path, node] : adbd.files) partials += path.find("/.van-partial-") != std::string::npos;
    CHECK(partials == 0u);

    // the run's stop: the running one and the queued ones end at once,
    // the queued ones never reaching the guest
    Seen h, i, j;
    bool ok_h = true, ok_i = true, ok_j = true;
    std::string why_h, why_i, why_j;
    const size_t sends_before = adbd.sends.size();
    bool stopped = false;
    double stop_at = 0, ended_at = 0;
    const auto t_stop = Clock::now();
    play_all(rig, adbd,
             {[&] { ok_h = fs::push(big, kRoot + "/H.bin", h.progress(), &why_h); },
              [&] {
                  wait_until([&] { return h.copying.load(); });
                  ok_i = fs::push(small, kRoot + "/I.bin", i.progress(), &why_i);
              },
              [&] {
                  wait_until([&] { return i.queued.load(); });
                  ok_j = fs::push(small, kRoot + "/J.bin", j.progress(), &why_j);
                  ended_at = since(t_stop);
              }},
             std::chrono::milliseconds(20000 * kSlow), [&](double t) {
                 if (!stopped && j.queued.load()) {
                     stopped = true;
                     stop_at = t;
                     fs::run_stopping();
                 }
             });
    CHECK(stopped);
    CHECK(!ok_h && why_h == "the guest stopped");
    CHECK(!ok_i && why_i == "the guest stopped" && !ok_j && why_j == "the guest stopped");
    CHECK(adbd.sends.size() == sends_before + 1);
    CHECK(ended_at - stop_at < 1.0 * kSlow);
    {
        // after the stop: refused at once
        std::vector<fs::Entry> v;
        std::string why;
        CHECK(!fs::list(kRoot, &v, &why) && why == "the guest is not running");
        CHECK(!fs::push(small, kRoot + "/K.bin", {}, &why) && why == "the guest is not running");
    }
    ::unlink(big.c_str());
    ::unlink(small.c_str());
}

// A removal's place among the transfers is taken at its call: a push
// called while a file's removal waits for its lstat waits behind it (one
// ahead), a quick operation does not; once the lstat says it is no folder
// its place goes and the file goes on the quick lane
TEST(lanes_a_removal_takes_its_place_at_its_call)
{
    fs::Bounds bounds;
    bounds.idle = std::chrono::milliseconds(3000 * kSlow);
    bounds.install = std::chrono::milliseconds(5000 * kSlow);
    fs::set_bounds(bounds);
    Rig rig;
    FakeAdbd adbd;
    REQUIRE(rig.g.probe());
    fs::run_started(&rig.vsock, vs::kAdbGuestPort, nullptr);
    const std::string small = temp_path("place-small.bin");
    REQUIRE(write_file(small, random_bytes(50000, 5)));
    adbd.add_file(kRoot + "/gone.txt", "x");
    adbd.held_path = kRoot + "/gone.txt";
    adbd.hold.store(true);
    std::mutex mu;
    std::vector<std::pair<fs::Phase, uint64_t>> reports;
    std::atomic<bool> queued{false}, list_ended{false};
    bool ok_rm = false, ok_p = false, listed = false;
    std::string why_rm, why_p, why_l;
    play_all(rig, adbd,
             {[&] { ok_rm = fs::remove(kRoot + "/gone.txt", &why_rm); },
              [&] {
                  wait_until([&] { return adbd.held.load(); });
                  ok_p = fs::push(small, kRoot + "/P.bin",
                                  [&](fs::Phase phase, uint64_t done, uint64_t) {
                                      std::lock_guard lock(mu);
                                      reports.emplace_back(phase, done);
                                      if (phase == fs::Phase::Queued) queued.store(true);
                                      return true;
                                  },
                                  &why_p);
              },
              [&] {
                  wait_until([&] { return adbd.held.load(); });
                  std::vector<fs::Entry> v;
                  listed = fs::list(kRoot, &v, &why_l) && named(v, "gone.txt") && adbd.hold.load();
                  list_ended.store(true);
              }},
             std::chrono::milliseconds(60000 * kSlow), [&](double) {
                 // the lstat answered once the push is queued and the
                 // listing ended beside it
                 if (adbd.hold.load() && queued.load() && list_ended.load()) adbd.hold.store(false);
             });
    if (!ok_rm || !ok_p || !listed)
        std::fprintf(stderr, "remove: %s; push: %s; list: %s\n", why_rm.c_str(), why_p.c_str(), why_l.c_str());
    CHECK(adbd.held.load() && !adbd.hold.load());
    CHECK(ok_rm && !adbd.files.count(kRoot + "/gone.txt"));
    CHECK(ok_p && adbd.files.count(kRoot + "/P.bin"));
    CHECK(listed);  // beside the held lstat
    REQUIRE(!reports.empty());
    CHECK(reports.front().first == fs::Phase::Queued && reports.front().second == 1u);
    CHECK(reports.back().first == fs::Phase::Copy);
    fs::run_stopping();
    ::unlink(small.c_str());
}

// The quick lane's limit: at most kQuickMax at once (the guest's adbd sees
// no more connections), the next one in a slot that came free within the
// bound, one that waited past it refused
TEST(lanes_quick_operations_at_most_four_at_once)
{
    fs::Bounds bounds;
    bounds.idle = std::chrono::milliseconds(800 * kSlow);
    bounds.install = std::chrono::milliseconds(5000 * kSlow);
    fs::set_bounds(bounds);
    Rig rig;
    FakeAdbd adbd;
    REQUIRE(rig.g.probe());
    fs::run_started(&rig.vsock, vs::kAdbGuestPort, nullptr);
    // each df answers 500 ms late: 4 run, 4 wait 0.5 s, 4 more 1 s
    adbd.df_delay = std::chrono::milliseconds(500 * kSlow);
    constexpr unsigned kCalls = 3 * fs::kQuickMax;
    std::vector<int> outcome(kCalls, -1);  // 1 ok, 0 too many, 2 other
    std::vector<std::string> whys(kCalls);
    std::vector<std::function<void()>> fns;
    for (unsigned k = 0; k < kCalls; k++) {
        fns.push_back([&, k] {
            uint64_t a = 0, t = 0;
            const bool ok = fs::space(kRoot, &a, &t, &whys[k]);
            outcome[k] = ok ? 1 : whys[k] == fs::kTooMany ? 0 : 2;
        });
    }
    play_all(rig, adbd, fns);
    const auto n_ok = std::count(outcome.begin(), outcome.end(), 1);
    const auto n_many = std::count(outcome.begin(), outcome.end(), 0);
    if (n_ok != 2 * fs::kQuickMax || n_many != fs::kQuickMax)
        for (unsigned k = 0; k < kCalls; k++) std::fprintf(stderr, "space %u: %d %s\n", k, outcome[k], whys[k].c_str());
    CHECK(n_ok == static_cast<long>(2 * fs::kQuickMax));
    CHECK(n_many == static_cast<long>(fs::kQuickMax));
    CHECK(adbd.max_open <= fs::kQuickMax);
    CHECK(adbd.max_open == fs::kQuickMax);
    fs::run_stopping();
}
