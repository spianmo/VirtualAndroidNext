// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's files through its adbd (guest_files.h): adb's transport
// over the board's vsock, the file sync service and the shell's tools.
#include "guest_files.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>

#include "apk_profile.h"
#include "guest_adb.h"
#include "van/devices/virtio/vsock.h"
#include "van/runtime/runtime.h"

namespace van::runtime::android::files {

namespace {

void put32(std::string& s, uint32_t v)
{
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

uint32_t get32(std::string_view s, size_t at)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= uint32_t{static_cast<uint8_t>(s[at + static_cast<size_t>(i)])} << (8 * i);
    return v;
}

uint64_t get64(std::string_view s, size_t at) { return uint64_t{get32(s, at)} | uint64_t{get32(s, at + 4)} << 32; }

}  // namespace

// ---- the sync protocol's records ----

namespace sync {

std::string request(uint32_t id, std::string_view arg)
{
    std::string out;
    out.reserve(8 + arg.size());
    put32(out, id);
    put32(out, static_cast<uint32_t>(arg.size()));
    out.append(arg);
    return out;
}

std::string data(std::string_view bytes)
{
    std::string out;
    out.reserve(bytes.size() + 8 * (bytes.size() / kDataMax + 1));
    for (size_t at = 0; at < bytes.size(); at += kDataMax) {
        const size_t n = std::min(kDataMax, bytes.size() - at);
        put32(out, kData);
        put32(out, static_cast<uint32_t>(n));
        out.append(bytes.substr(at, n));
    }
    return out;
}

std::string done(uint32_t mtime)
{
    std::string out;
    put32(out, kDone);
    put32(out, mtime);
    return out;
}

Parse stat(std::string_view buf, uint32_t request, Stat* out, size_t* used)
{
    const bool v2 = request != kStat;
    const size_t size = v2 ? kStatV2 : kStatV1;
    if (buf.size() < 4) return Parse::Need;
    if (get32(buf, 0) != request) return Parse::Bad;
    if (buf.size() < size) return Parse::Need;
    Stat st;
    if (v2) {
        st.error = get32(buf, 4);
        st.mode = get32(buf, 24);
        st.size = get64(buf, 40);
        st.mtime = static_cast<int64_t>(get64(buf, 56));
    } else {
        st.mode = get32(buf, 4);
        st.size = get32(buf, 8);
        st.mtime = get32(buf, 12);
    }
    *out = st;
    *used = size;
    return Parse::Item;
}

Parse dent(std::string_view buf, bool v2, Dent* out, size_t* used)
{
    const size_t header = v2 ? kDentV2 : kDentV1;
    if (buf.size() < 4) return Parse::Need;
    const uint32_t id = get32(buf, 0);
    if (id == kDone) {
        // the listing's last record (a DENT's size, its fields 0): nothing
        // of the session follows it
        *used = std::min(buf.size(), header);
        return Parse::Done;
    }
    if (id != (v2 ? kDnt2 : kDent)) return Parse::Bad;
    if (buf.size() < header) return Parse::Need;
    const uint32_t len = get32(buf, header - 4);
    if (len > kPathMax) return Parse::Bad;
    if (buf.size() < header + len) return Parse::Need;
    Dent d;
    if (v2) {
        d.st.error = get32(buf, 4);
        d.st.mode = get32(buf, 24);
        d.st.size = get64(buf, 40);
        d.st.mtime = static_cast<int64_t>(get64(buf, 56));
    } else {
        d.st.mode = get32(buf, 4);
        d.st.size = get32(buf, 8);
        d.st.mtime = get32(buf, 12);
    }
    d.name.assign(buf.substr(header, len));
    *out = std::move(d);
    *used = header + len;
    return Parse::Item;
}

namespace {

// FAIL {length} and its message
Parse fail_message(std::string_view buf, std::string* fail, size_t* used)
{
    if (buf.size() < 8) return Parse::Need;
    const uint32_t len = get32(buf, 4);
    if (len > kDataMax) {
        if (fail) *fail = "a malformed FAIL";
        return Parse::Bad;
    }
    if (buf.size() < 8 + len) return Parse::Need;
    if (fail) fail->assign(buf.substr(8, len));
    *used = 8 + len;
    return Parse::Bad;
}

}  // namespace

Parse recv(std::string_view buf, std::string_view* chunk, std::string* fail, size_t* used)
{
    if (buf.size() < 4) return Parse::Need;
    const uint32_t id = get32(buf, 0);
    if (id == kFail) return fail_message(buf, fail, used);
    if (id != kData && id != kDone) {
        if (fail) *fail = "an unexpected record";
        return Parse::Bad;
    }
    if (buf.size() < 8) return Parse::Need;
    if (id == kDone) {
        *used = 8;
        return Parse::Done;
    }
    const uint32_t len = get32(buf, 4);
    if (len > kDataMax) {
        if (fail) *fail = "a DATA chunk over 64 KiB";
        return Parse::Bad;
    }
    if (buf.size() < 8 + len) return Parse::Need;
    *chunk = buf.substr(8, len);
    *used = 8 + len;
    return Parse::Item;
}

Parse status(std::string_view buf, std::string* fail, size_t* used)
{
    if (buf.size() < 4) return Parse::Need;
    const uint32_t id = get32(buf, 0);
    if (id == kFail) return fail_message(buf, fail, used);
    if (id != kOkay) {
        if (fail) *fail = "an unexpected record";
        return Parse::Bad;
    }
    if (buf.size() < 8) return Parse::Need;
    *used = 8;
    return Parse::Item;
}

}  // namespace sync

// ---- paths, quoting, the tools' output ----

bool normalize(std::string_view path, std::string* out, std::string* why)
{
    auto fail = [why](const char* w) {
        if (why) *why = w;
        return false;
    };
    if (path.empty() || path[0] != '/') return fail("not an absolute path");
    if (path.find('\0') != std::string_view::npos) return fail("a path with a NUL");
    std::string norm;
    size_t at = 0;
    while (at < path.size()) {
        size_t end = path.find('/', at);
        if (end == std::string_view::npos) end = path.size();
        const std::string_view part = path.substr(at, end - at);
        at = end + 1;
        if (part.empty()) continue;
        if (part == "." || part == "..") return fail("a path with . or ..");
        norm += '/';
        norm += part;
    }
    if (norm.empty()) norm = "/";
    if (norm == "/sdcard" || norm.rfind("/sdcard/", 0) == 0) norm = std::string(kStorageRoot) + norm.substr(7);
    if (norm.size() > sync::kPathMax) return fail("a path over 1024 bytes");
    if (out) *out = std::move(norm);
    return true;
}

bool in_storage(std::string_view normalized, bool root_ok)
{
    if (normalized == kStorageRoot) return root_ok;
    return normalized.size() > kStorageRoot.size() && normalized.substr(0, kStorageRoot.size()) == kStorageRoot &&
           normalized[kStorageRoot.size()] == '/';
}

std::string quote(std::string_view text)
{
    std::string out = "'";
    for (char c : text) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    out += '\'';
    return out;
}

namespace {

std::vector<std::string_view> split_lines(std::string_view s)
{
    std::vector<std::string_view> out;
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('\n', at);
        if (end == std::string_view::npos) end = s.size();
        std::string_view line = s.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        out.push_back(line);
        at = end + 1;
    }
    return out;
}

std::vector<std::string_view> split_words(std::string_view s)
{
    std::vector<std::string_view> out;
    size_t at = 0;
    while (at < s.size()) {
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t')) at++;
        size_t end = at;
        while (end < s.size() && s[end] != ' ' && s[end] != '\t') end++;
        if (end > at) out.push_back(s.substr(at, end - at));
        at = end;
    }
    return out;
}

bool parse_u64(std::string_view s, uint64_t* out)
{
    if (s.empty() || s.size() > 19) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint64_t>(c - '0');
    }
    *out = v;
    return true;
}

std::string trimmed(std::string_view s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.remove_suffix(1);
    while (!s.empty() && (s.front() == '\n' || s.front() == '\r' || s.front() == ' ')) s.remove_prefix(1);
    return std::string(s);
}

}  // namespace

bool parse_df(std::string_view out, uint64_t* available, uint64_t* total)
{
    const auto lines = split_lines(out);
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        const auto w = split_words(*it);
        for (size_t i = 3; i < w.size(); i++) {
            if (w[i].size() < 2 || w[i].back() != '%') continue;
            uint64_t avail = 0, used = 0, blocks = 0;
            if (!parse_u64(w[i - 1], &avail) || !parse_u64(w[i - 2], &used) || !parse_u64(w[i - 3], &blocks)) continue;
            *available = avail * 1024;
            *total = blocks * 1024;
            return true;
        }
    }
    return false;
}

bool parse_exit(std::string_view out, int* status, std::string* text)
{
    size_t at = out.rfind("@rc=");
    while (at != std::string_view::npos && at > 0 && out[at - 1] != '\n') {
        at = at == 0 ? std::string_view::npos : out.rfind("@rc=", at - 1);
    }
    if (at == std::string_view::npos) return false;
    size_t end = at + 4;
    int v = 0;
    bool digits = false;
    while (end < out.size() && out[end] >= '0' && out[end] <= '9' && v < 100000) {
        v = v * 10 + (out[end] - '0');
        end++;
        digits = true;
    }
    if (!digits) return false;
    *status = v;
    if (text) *text = trimmed(out.substr(0, at));
    return true;
}

std::string install_code(std::string_view out)
{
    for (size_t at = out.find("INSTALL_"); at != std::string_view::npos; at = out.find("INSTALL_", at + 1)) {
        if (at > 0) {
            const char before = out[at - 1];
            if ((before >= 'A' && before <= 'Z') || before == '_') continue;
        }
        size_t end = at;
        while (end < out.size() && ((out[end] >= 'A' && out[end] <= 'Z') || (out[end] >= '0' && out[end] <= '9') ||
                                    out[end] == '_'))
            end++;
        const std::string_view code = out.substr(at, end - at);
        if (code.find("FAILED") != std::string_view::npos) return std::string(code);
    }
    return {};
}

std::vector<std::pair<std::string, std::string>> parse_packages(std::string_view out)
{
    std::vector<std::pair<std::string, std::string>> pkgs;
    for (std::string_view line : split_lines(out)) {
        if (line.rfind("package:", 0) != 0) continue;
        line.remove_prefix(8);
        // a code path's random folders may end in '=': the name is after the last
        const size_t eq = line.rfind('=');
        if (eq == std::string_view::npos || eq + 1 >= line.size()) continue;
        pkgs.emplace_back(std::string(line.substr(eq + 1)), std::string(line.substr(0, eq)));
    }
    return pkgs;
}

std::vector<std::string> changed_packages(const std::vector<std::pair<std::string, std::string>>& before,
                                          const std::vector<std::pair<std::string, std::string>>& after)
{
    std::vector<std::string> out;
    for (const auto& [name, path] : after) {
        const auto it = std::find_if(before.begin(), before.end(), [&](const auto& p) { return p.first == name; });
        if (it == before.end() || it->second != path) out.push_back(name);
    }
    return out;
}

std::string plain_message(std::string_view out)
{
    std::string text;
    for (std::string_view line : split_lines(out)) {
        size_t at = 0;
        while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) at++;
        // a Java stack trace's frames, from the first on
        if (at > 0 && line.substr(at, 3) == "at ") break;
        if (!text.empty()) text += '\n';
        text.append(line);
    }
    return trimmed(text);
}

std::string parse_dexopt(std::string_view out)
{
    const size_t at = out.find("[status=");
    if (at == std::string_view::npos) return {};
    const size_t end = out.find(']', at);
    if (end == std::string_view::npos) return {};
    return std::string(out.substr(at + 8, end - at - 8));
}

std::string parse_version(std::string_view out)
{
    const size_t at = out.find("versionName=");
    if (at == std::string_view::npos) return {};
    size_t end = at + 12;
    while (end < out.size() && out[end] != '\n' && out[end] != '\r' && out[end] != ' ') end++;
    return std::string(out.substr(at + 12, end - at - 12));
}

std::string errno_text(uint32_t error)
{
    switch (error) {
    case 1: return "not permitted";
    case 2: return "no such file or folder";
    case 13: return "no access";
    case 20: return "not a folder";
    case 21: return "a folder";
    case 36: return "the name is too long";
    case 40: return "too many symbolic links";
    default: return "error " + std::to_string(error);
    }
}

Type type_of(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG: return Type::Regular;
    case S_IFDIR: return Type::Directory;
    default: return Type::Other;
    }
}

// ---- the run's adbd: the lanes of the operations ----

namespace {

namespace dv = van::devices::virtio;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr milliseconds kSlice(50);
// A push whose SEND (the partial file's path, ",", its mode) is over sync::kPathMax
constexpr const char* kPushPathTooLong = "the folder's path is too long for a push";
constexpr milliseconds kReportEvery(250);
constexpr auto kStopWait = std::chrono::seconds(10);

// The run's adbd and the operations' two lanes (guest_files.h): the quick
// ones that run, the transfer that runs and the queued ones' tickets in
// their order
struct Gate {
    std::mutex mu;
    std::condition_variable cv;
    dv::VirtioVsock* vsock = nullptr;
    uint32_t port = 0;
    Runtime* rt = nullptr;
    bool open = false;
    std::atomic<bool> stop{false};
    Bounds bounds;
    unsigned quick = 0;
    bool transferring = false;
    std::deque<uint64_t> queue;
    uint64_t tickets = 0;
    // the operations in progress or queued (the stop waits for them)
    unsigned ops = 0;
};

Gate& gate()
{
    static auto* g = new Gate;  // never destroyed: a run's operations may outlive static destruction
    return *g;
}

enum class Lane { Quick, Transfer };

// A ticket out of the transfers' queue (g.mu held), its operation no more
void give_back_ticket(Gate& g, uint64_t ticket)
{
    const auto at = std::find(g.queue.begin(), g.queue.end(), ticket);
    if (at != g.queue.end()) g.queue.erase(at);
    g.ops--;
    g.cv.notify_all();
}

// A place in the transfers' queue taken at an operation's call, before it
// knows whether it is a transfer (a removal, before its lstat: a folder's
// removal keeps the order of its call); given back unless a transfer's Op
// took it (take()). The transfers behind it wait while it is first.
class Place {
public:
    Place()
    {
        Gate& g = gate();
        std::lock_guard lock(g.mu);
        if (!g.open) return;
        ticket_ = ++g.tickets;
        g.queue.push_back(ticket_);
        g.ops++;
    }
    ~Place() { give_back(); }
    Place(const Place&) = delete;
    Place& operator=(const Place&) = delete;

    // out of the queue (not a transfer)
    void give_back()
    {
        if (!ticket_) return;
        Gate& g = gate();
        std::lock_guard lock(g.mu);
        give_back_ticket(g, std::exchange(ticket_, 0));
    }
    // the ticket, now the Op's (0: none)
    uint64_t take() { return std::exchange(ticket_, 0); }

private:
    uint64_t ticket_ = 0;
};

// One operation: its lane's slot, the run's vsock, its cancels (the run's
// stop, the caller's progress) and its waits' bound. A transfer takes a
// ticket at the queue's end, or the one of its Place.
class Op {
public:
    Op(Lane lane, const Progress* progress, std::string* why, uint64_t ticket = 0) : lane_(lane), progress_(progress)
    {
        Gate& g = gate();
        std::unique_lock lock(g.mu);
        if (!g.open) {
            if (ticket) give_back_ticket(g, ticket);
            if (why) *why = "the guest is not running";
            return;
        }
        if (lane == Lane::Quick ? !take_quick(lock, why) : !take_transfer(lock, why, ticket)) return;
        held_ = true;
        vsock = g.vsock;
        port = g.port;
        rt = g.rt;
        idle = g.bounds.idle;
        install = g.bounds.install;
        last_report_ = Clock::now();
    }
    ~Op()
    {
        if (!held_) return;
        Gate& g = gate();
        {
            std::lock_guard lock(g.mu);
            if (lane_ == Lane::Quick) {
                g.quick--;
            } else {
                g.transferring = false;
            }
            g.ops--;
        }
        g.cv.notify_all();
    }
    Op(const Op&) = delete;
    Op& operator=(const Op&) = delete;

    bool held() const { return held_; }

    // The operation is to end: the run stops, or the caller's progress
    // (asked every kReportEvery) said so. A cleanup sees only the stop.
    bool cancelled()
    {
        if (gate().stop.load()) return true;
        if (cleanup) return false;
        if (user_cancel_) return true;
        if (progress_ && *progress_ && Clock::now() - last_report_ >= kReportEvery) report();
        return user_cancel_;
    }
    void report()
    {
        last_report_ = Clock::now();
        if (progress_ && *progress_ && !cleanup && !(*progress_)(phase, done, total)) user_cancel_ = true;
    }
    std::string cancel_reason() const { return gate().stop.load() ? "the guest stopped" : "cancelled"; }

    dv::VirtioVsock* vsock = nullptr;
    uint32_t port = 0;
    Runtime* rt = nullptr;
    milliseconds idle{30000};
    milliseconds install{30 * 60000};
    Phase phase = Phase::Copy;
    uint64_t done = 0, total = 0;
    bool cleanup = false;  // the last command of a cancelled operation (its temporary file)

private:
    // A slot of the quick lane: up to the idle bound for one
    bool take_quick(std::unique_lock<std::mutex>& lock, std::string* why)
    {
        Gate& g = gate();
        const auto deadline = Clock::now() + g.bounds.idle;
        while (g.open && g.quick >= kQuickMax) {
            if (Clock::now() >= deadline) {
                if (why) *why = kTooMany;
                return false;
            }
            g.cv.wait_for(lock, kSlice);
        }
        if (!g.open) {
            if (why) *why = g.stop.load() ? "the guest stopped" : "the guest is not running";
            return false;
        }
        g.quick++;
        g.ops++;
        return true;
    }

    // The transfers' turn: a ticket at the queue's end (or its Place's),
    // until it is the first and no transfer runs; Queued reported while it
    // waits (its progress' false takes it out); the run's stop ends the
    // wait. No deadline of its own: the ones ahead of it end within their
    // bounds, and a later one never passes it.
    bool take_transfer(std::unique_lock<std::mutex>& lock, std::string* why, uint64_t ticket)
    {
        Gate& g = gate();
        if (!ticket) {
            ticket = ++g.tickets;
            g.queue.push_back(ticket);
            g.ops++;
        }
        auto leave = [&](const char* reason) {
            give_back_ticket(g, ticket);
            if (why) *why = reason;
            return false;
        };
        bool reported = false;
        uint64_t place = 0;
        Clock::time_point last;
        for (;;) {
            if (!g.open) return leave(g.stop.load() ? "the guest stopped" : "the guest is not running");
            if (!g.transferring && g.queue.front() == ticket) {
                g.queue.pop_front();
                g.transferring = true;
                // the next ones see their new places
                g.cv.notify_all();
                return true;
            }
            const auto at = std::find(g.queue.begin(), g.queue.end(), ticket);
            const uint64_t ahead = static_cast<uint64_t>(at - g.queue.begin()) + (g.transferring ? 1 : 0);
            // at once, at each new place and every kReportEvery
            if (progress_ && *progress_ && (!reported || ahead != place || Clock::now() - last >= kReportEvery)) {
                reported = true;
                place = ahead;
                lock.unlock();
                const bool go = (*progress_)(Phase::Queued, ahead, 0);
                lock.lock();
                last = Clock::now();
                if (!go) return leave("cancelled");
                continue;
            }
            g.cv.wait_for(lock, kSlice);
        }
    }

    Lane lane_;
    const Progress* progress_;
    bool held_ = false;
    bool user_cancel_ = false;
    Clock::time_point last_report_;
};

// The host end of one vsock connection
class Pipe final : public dv::VsockStreamHandler {
public:
    void on_connected(dv::VsockStream&) override
    {
        std::lock_guard lock(mu);
        connected = true;
        cv.notify_all();
    }
    size_t on_data(dv::VsockStream&, const uint8_t* data, size_t len) override
    {
        std::lock_guard lock(mu);
        in.append(reinterpret_cast<const char*>(data), len);
        cv.notify_all();
        return len;
    }
    void on_writable(dv::VsockStream&) override
    {
        std::lock_guard lock(mu);
        writable = true;
        cv.notify_all();
    }
    void on_closed(dv::VsockStream&, dv::VsockCloseReason) override
    {
        std::lock_guard lock(mu);
        closed = true;
        cv.notify_all();
    }

    std::mutex mu;
    std::condition_variable cv;
    bool connected = false;
    bool writable = false;
    bool closed = false;
    std::string in;
};

// One adb connection with one stream (a service), on the operation's thread
class Connection {
public:
    explicit Connection(Op& op) : op_(op), idle_(op.idle) {}
    ~Connection() { close(); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // The waits' bound without progress from here on
    void set_idle(milliseconds idle) { idle_ = idle; }

    bool open(const std::string& service, std::string* why)
    {
        pipe_ = std::make_shared<Pipe>();
        if (!op_.vsock) return fail("the guest's vsock is not there", why);
        stream_ = op_.vsock->connect(op_.port, pipe_);
        if (!stream_) return fail("the guest's vsock driver is not live", why);
        activity_ = Clock::now();
        for (;;) {
            {
                std::unique_lock lock(pipe_->mu);
                if (pipe_->connected || pipe_->closed) break;
                pipe_->cv.wait_for(lock, kSlice);
            }
            if (!alive(why)) return false;
        }
        {
            std::lock_guard lock(pipe_->mu);
            if (!pipe_->connected) return fail("the guest's adbd is not listening yet", why);
        }
        if (!send({adb::kCnxn, adb::kVersion, adb::kMaxPayload, std::string("host::\0", 7)}, why)) return false;
        while (!adb_connected_) {
            if (!step(true, why)) return false;
            if (transport_closed_) return fail("the guest's adbd closed the connection", why);
        }
        std::string open = service;
        open.push_back('\0');
        if (!send({adb::kOpen, kLocal, 0, std::move(open)}, why)) return false;
        while (!opened_) {
            if (!step(true, why)) return false;
            if (refused_) return fail("the guest's adbd refused " + service.substr(0, service.find(':') + 1), why);
            if (transport_closed_) return fail("the guest's adbd closed the connection", why);
        }
        return true;
    }

    bool feature(std::string_view name) const
    {
        const size_t at = banner_.find("features=");
        if (at == std::string::npos) return false;
        size_t end = banner_.find(';', at);
        if (end == std::string::npos) end = banner_.size();
        std::string_view list(banner_.data() + at + 9, end - at - 9);
        while (!list.empty()) {
            const size_t comma = list.find(',');
            if (list.substr(0, comma) == name) return true;
            if (comma == std::string_view::npos) break;
            list.remove_prefix(comma + 1);
        }
        return false;
    }

    // The stream's bytes to the guest, in WRTEs of the guest's largest
    // payload, each sent once the last one was OKAYed
    bool write(std::string_view bytes, std::string* why)
    {
        if (!opened_) return fail("the stream is not open", why);
        const size_t piece = std::max<size_t>(256, std::min<size_t>(device_max_, adb::kMaxPayload));
        for (size_t at = 0; at < bytes.size(); at += piece) {
            while (!write_acked_) {
                if (!step(true, why)) return false;
                if (peer_closed_) return fail("the guest closed the stream", why);
            }
            const size_t n = std::min(piece, bytes.size() - at);
            write_acked_ = false;
            if (!send({adb::kWrte, kLocal, remote_, std::string(bytes.substr(at, n))}, why)) return false;
        }
        return true;
    }

    // What came without waiting
    bool poll(std::string* why) { return step(false, why); }

    // Until in() holds n bytes; false at the stream's end before them
    bool want(size_t n, std::string* why)
    {
        while (in_.size() < n) {
            if (peer_closed_) return fail("the guest closed the stream", why);
            if (!step(true, why)) return false;
        }
        return true;
    }

    // Everything until the stream's end (the shell's output)
    bool drain(std::string* why)
    {
        while (!peer_closed_) {
            if (!step(true, why)) return false;
            if (transport_closed_) return fail("the guest's adbd closed the connection", why);
        }
        return true;
    }

    std::string& in() { return in_; }
    bool opened() const { return opened_; }
    bool peer_closed() const { return peer_closed_; }

    void close()
    {
        if (!stream_) return;
        if (opened_ && !peer_closed_ && !transport_closed_) {
            std::string ignored;
            send({adb::kClse, kLocal, remote_, {}}, &ignored);
        }
        stream_->close();
        stream_.reset();
    }

private:
    static constexpr uint32_t kLocal = 1;

    static bool fail(const std::string& what, std::string* why)
    {
        if (why) *why = what;
        return false;
    }

    // After each wait: the cancels, and the bound since the guest's last
    // bytes or credit
    bool alive(std::string* why)
    {
        if (op_.cancelled()) return fail(op_.cancel_reason(), why);
        if (Clock::now() - activity_ >= idle_) {
            const long long ms = static_cast<long long>(idle_.count());
            return fail("the guest did not answer within " +
                            (ms % 1000 ? std::to_string(ms) + " ms" : std::to_string(ms / 1000) + " s"),
                        why);
        }
        return true;
    }

    // A message's bytes, as the guest's credit lets them go
    bool send(const adb::Message& m, std::string* why)
    {
        const std::string bytes = adb::encode(m);
        size_t done = 0;
        while (done < bytes.size()) {
            {
                std::lock_guard lock(pipe_->mu);
                pipe_->writable = false;
            }
            const size_t n = stream_->write(bytes.data() + done, bytes.size() - done);
            if (n) activity_ = Clock::now();
            done += n;
            if (done == bytes.size()) break;
            for (;;) {
                {
                    std::unique_lock lock(pipe_->mu);
                    if (pipe_->closed) return fail("the guest closed the connection", why);
                    if (pipe_->writable) break;
                    pipe_->cv.wait_for(lock, kSlice);
                    if (pipe_->writable) activity_ = Clock::now();
                }
                if (!alive(why)) return false;
            }
        }
        return true;
    }

    // The guest's messages so far, after a wait of up to a slice for some
    // when `wait`
    bool step(bool wait, std::string* why)
    {
        std::string got;
        bool closed = false;
        {
            std::unique_lock lock(pipe_->mu);
            if (wait && pipe_->in.empty() && !pipe_->closed) pipe_->cv.wait_for(lock, kSlice);
            got.swap(pipe_->in);
            closed = pipe_->closed;
        }
        if (!got.empty()) {
            activity_ = Clock::now();
            reader_.feed(reinterpret_cast<const uint8_t*>(got.data()), got.size());
        }
        adb::Message m;
        while (reader_.next(m)) {
            if (!handle(m, why)) return false;
        }
        if (reader_.bad()) return fail("a malformed adb message from the guest", why);
        if (closed && got.empty()) {
            transport_closed_ = true;
            // a stream the connection's end closed with it
            if (opened_) peer_closed_ = true;
        }
        if (wait && !closed) return alive(why);
        return true;
    }

    bool handle(const adb::Message& m, std::string* why)
    {
        switch (m.command) {
        case adb::kAuth:
            return fail("the guest's adbd wants authentication (ro.adb.secure=1)", why);
        case adb::kCnxn:
            adb_connected_ = true;
            device_max_ = m.arg1 ? m.arg1 : 4096;
            banner_ = m.data;
            return true;
        case adb::kOkay:
            if (m.arg1 != kLocal) return true;
            if (!opened_) {
                opened_ = true;
                remote_ = m.arg0;
            } else {
                write_acked_ = true;
            }
            return true;
        case adb::kWrte:
            if (m.arg1 != kLocal || !opened_) return true;
            in_ += m.data;
            return send({adb::kOkay, kLocal, remote_, {}}, why);
        case adb::kClse:
            if (m.arg1 == kLocal || (m.arg1 == 0 && !opened_)) {
                if (!opened_) {
                    refused_ = true;
                } else if (!peer_closed_) {
                    peer_closed_ = true;
                    return send({adb::kClse, kLocal, remote_, {}}, why);
                }
            }
            return true;
        case adb::kOpen:
            // a stream the guest opens towards the host: none is served
            return send({adb::kClse, 0, m.arg0, {}}, why);
        default:
            return true;
        }
    }

    Op& op_;
    milliseconds idle_;
    std::shared_ptr<Pipe> pipe_;
    std::shared_ptr<dv::VsockStream> stream_;
    adb::Reader reader_;
    Clock::time_point activity_;
    uint32_t remote_ = 0;
    uint32_t device_max_ = 4096;
    bool adb_connected_ = false;
    bool opened_ = false;
    bool refused_ = false;
    bool write_acked_ = true;
    bool peer_closed_ = false;
    bool transport_closed_ = false;
    std::string banner_;
    std::string in_;
};

bool fail(const std::string& what, std::string* why)
{
    if (why) *why = what;
    return false;
}

// A shell command's output and exit status ("<command>; echo @rc=$?")
bool shell(Op& op, const std::string& command, milliseconds idle, int* status, std::string* text, std::string* why)
{
    Connection c(op);
    c.set_idle(idle);
    if (!c.open("shell:{ " + command + "; } 2>&1; echo @rc=$?", why) || !c.drain(why)) return false;
    if (!parse_exit(c.in(), status, text)) return fail("the guest's shell gave no exit status", why);
    return true;
}

// A command's output without the lines of a heartbeat (".": a long
// command's sign of life, kHeartbeat)
std::string without_heartbeat(const std::string& out)
{
    std::string kept;
    for (std::string_view line : split_lines(out)) {
        if (line == ".") continue;
        if (!kept.empty()) kept += '\n';
        kept += line;
    }
    return kept;
}

// The same, true only for status 0 (*why then the command's words)
bool run(Op& op, const std::string& command, std::string* text, std::string* why, milliseconds idle = milliseconds(0))
{
    int status = 0;
    std::string out;
    if (!shell(op, command, idle.count() ? idle : op.idle, &status, &out, why)) return false;
    out = without_heartbeat(out);
    if (text) *text = out;
    if (status != 0) return fail(out.empty() ? "exit status " + std::to_string(status) : out, why);
    return true;
}

// The file sync service on one connection
class Sync {
public:
    explicit Sync(Op& op) : c_(op) {}
    ~Sync() { quit(); }

    bool open(std::string* why)
    {
        if (!c_.open("sync:", why)) return false;
        stat_v2_ = c_.feature("stat_v2");
        ls_v2_ = c_.feature("ls_v2");
        return true;
    }
    bool stat_v2() const { return stat_v2_; }

    // STA2 (links followed) or LST2, or STAT (v1: the entry itself)
    bool stat(const std::string& path, bool follow, sync::Stat* out, std::string* why)
    {
        const uint32_t id = stat_v2_ ? (follow ? sync::kSta2 : sync::kLst2) : sync::kStat;
        if (!c_.write(sync::request(id, path), why)) return false;
        for (;;) {
            size_t used = 0;
            const sync::Parse p = sync::stat(c_.in(), id, out, &used);
            if (p == sync::Parse::Item) {
                c_.in().erase(0, used);
                if (!stat_v2_ && out->mode == 0) out->error = 2;
                return true;
            }
            if (p == sync::Parse::Bad) return fail("a malformed stat record from the guest", why);
            if (!c_.want(c_.in().size() + 1, why)) return false;
        }
    }

    bool list(const std::string& dir, std::vector<sync::Dent>* out, std::string* why)
    {
        const bool v2 = ls_v2_;
        if (!c_.write(sync::request(v2 ? sync::kLis2 : sync::kList, dir), why)) return false;
        size_t at = 0;
        for (;;) {
            sync::Dent d;
            size_t used = 0;
            const std::string_view buf(c_.in().data() + at, c_.in().size() - at);
            const sync::Parse p = sync::dent(buf, v2, &d, &used);
            if (p == sync::Parse::Item) {
                at += used;
                if (d.name != "." && d.name != "..") out->push_back(std::move(d));
                // the parsed bytes go now and then (a long listing)
                if (at > (1u << 16)) {
                    c_.in().erase(0, at);
                    at = 0;
                }
                continue;
            }
            if (p == sync::Parse::Done) {
                c_.in().erase(0, at + used);
                return true;
            }
            if (p == sync::Parse::Bad) return fail("a malformed listing from the guest", why);
            if (!c_.want(c_.in().size() + 1, why)) return false;
        }
    }

    Connection& connection() { return c_; }

    void quit()
    {
        if (quit_) return;
        quit_ = true;
        std::string ignored;
        if (c_.opened() && !c_.peer_closed()) c_.write(sync::request(sync::kQuit, {}), &ignored);
        c_.close();
    }

private:
    Connection c_;
    bool stat_v2_ = false;
    bool ls_v2_ = false;
    bool quit_ = false;
};

Entry entry_of(const std::string& name, const sync::Stat& st)
{
    Entry e;
    e.name = name;
    e.mode = st.mode;
    e.size = st.size;
    e.mtime = st.mtime;
    e.symlink = (st.mode & S_IFMT) == S_IFLNK;
    e.type = type_of(st.mode);
    return e;
}

std::string join(const std::string& dir, const std::string& name) { return dir == "/" ? "/" + name : dir + "/" + name; }

double seconds_since(Clock::time_point t0) { return std::chrono::duration<double>(Clock::now() - t0).count(); }

double mib(uint64_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

bool host_mtime(int fd, uint32_t* mtime, uint64_t* size)
{
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    *mtime = static_cast<uint32_t>(st.st_mtime);
    *size = static_cast<uint64_t>(st.st_size);
    return true;
}

// Bytes to a guest path over an open sync session: `next` fills a buffer
// (0 at the end, -1 with the reason); `counted`: they are the operation's
// copy (its progress, of `size`), else they go without a report (a small
// file after the counted one)
bool send_stream(Op& op, Sync& s, const std::function<ssize_t(char*, size_t, std::string*)>& next, uint64_t size,
                 bool counted, uint32_t mtime, const std::string& guest, std::string* why)
{
    Connection& c = s.connection();
    if (counted) {
        op.phase = Phase::Copy;
        op.total = size;
        op.done = 0;
        op.report();
    }
    // the file's mode as adb's host sends it (a regular file, 0644)
    // a FAIL the guest sent early (it could not create the file) is the
    // reason, also when the stream then closed under a write
    auto refused = [&](std::string* reason) {
        std::string message;
        size_t used = 0;
        if (sync::status(c.in(), &message, &used) == sync::Parse::Bad && !message.empty()) *reason = message;
        return false;
    };
    const std::string send = guest + "," + std::to_string(S_IFREG | 0644);
    // adbd refuses a request whose argument is over kPathMax
    if (send.size() > sync::kPathMax) return fail(kPushPathTooLong, why);
    if (!c.write(sync::request(sync::kSend, send), why)) return refused(why);
    std::string buf(4 * sync::kDataMax, '\0');
    for (;;) {
        const ssize_t n = next(buf.data(), buf.size(), why);
        if (n < 0) return false;
        if (n == 0) break;
        if (!c.write(sync::data(std::string_view(buf.data(), static_cast<size_t>(n))), why)) return refused(why);
        if (counted) op.done += static_cast<uint64_t>(n);
        if (!c.poll(why)) return refused(why);
        if (!c.in().empty()) break;
    }
    if (c.in().empty() && !c.write(sync::done(mtime), why)) return refused(why);
    for (;;) {
        std::string message;
        size_t used = 0;
        const sync::Parse p = sync::status(c.in(), &message, &used);
        if (p == sync::Parse::Item) {
            c.in().erase(0, used);
            return true;
        }
        if (p == sync::Parse::Bad) return fail(message.empty() ? "the guest refused the file" : message, why);
        if (!c.want(c.in().size() + 1, why)) return false;
    }
}

// The host file's bytes to a guest path over an open sync session
bool send_file(Op& op, Sync& s, int fd, uint64_t size, uint32_t mtime, const std::string& guest, std::string* why)
{
    const auto next = [fd](char* buf, size_t len, std::string* reason) -> ssize_t {
        const ssize_t n = ::read(fd, buf, len);
        if (n < 0 && reason) *reason = std::string("reading the host file: ") + std::strerror(errno);
        return n < 0 ? -1 : n;
    };
    return send_stream(op, s, next, size, true, mtime, guest, why);
}

// Bytes in memory (an install's .dm) to a guest path, without a report
bool send_bytes(Op& op, Sync& s, std::string_view bytes, uint32_t mtime, const std::string& guest, std::string* why)
{
    size_t at = 0;
    const auto next = [&](char* buf, size_t len, std::string*) -> ssize_t {
        const size_t n = std::min(len, bytes.size() - at);
        std::memcpy(buf, bytes.data() + at, n);
        at += n;
        return static_cast<ssize_t>(n);
    };
    return send_stream(op, s, next, bytes.size(), false, mtime, guest, why);
}

// The guest's API level (ro.build.version.sdk), 0 when it cannot be told
int guest_api(Op& op)
{
    std::string out, why;
    if (!run(op, "getprop ro.build.version.sdk", &out, &why)) return 0;
    out = trimmed(out);
    if (out.empty() || out.size() > 4 || !std::all_of(out.begin(), out.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return 0;
    return std::atoi(out.c_str());
}

// What a .dm holds, for the log
std::string dm_summary(const profile::DexMetadata& dm)
{
    char b[256];
    std::snprintf(b, sizeof(b), "profile %03d: %u dex files, %u hot, %u startup, %u post-startup methods, %u classes",
                  dm.version, dm.dexes, dm.hot, dm.startup, dm.post_startup, dm.classes);
    return b;
}

// An install session of an APK and its .dm (the guest's copies): pm
// install-create -r -t, install-write of base.apk and base.dm, then
// install-commit, whose shell removes the .dm's copy (the APK's stays for
// a plain install after a refused .dm). False when the guest did not
// answer (why); else *committed says whether it reached the commit, and
// *status and *out are pm's answer (the commit's, or the step that failed:
// its session abandoned).
bool install_session(Op& op, const std::string& apk, uint64_t apk_size, const std::string& dm, uint64_t dm_size,
                     const std::string& filter, bool* committed, int* status, std::string* out, std::string* why)
{
    *committed = false;
    if (!shell(op, "pm install-create -r -t " + filter, op.idle, status, out, why)) return false;
    const uint64_t id = parse_session(*out);
    if (*status != 0 || !id) {
        if (*status == 0) *status = 1;
        return true;
    }
    const std::string sid = std::to_string(id);
    auto abandon = [&] {
        const bool was = op.cleanup;
        op.cleanup = true;
        std::string ignored;
        run(op, "pm install-abandon " + sid, nullptr, &ignored, milliseconds(5000));
        op.cleanup = was;
    };
    const struct {
        const char* name;
        const std::string& path;
        uint64_t size;
    } parts[] = {{"base.apk", apk, apk_size}, {"base.dm", dm, dm_size}};
    for (const auto& p : parts) {
        // the APK's bytes go into the session's file: pm install's bound
        if (!shell(op, "pm install-write -S " + std::to_string(p.size) + " " + sid + " " + p.name + " " + quote(p.path),
                   op.install, status, out, why)) {
            abandon();
            return false;
        }
        if (*status != 0) {
            abandon();
            return true;
        }
    }
    *committed = true;
    return shell(op, "pm install-commit " + sid + "; rc=$?; rm -f -- " + quote(dm) + "; (exit $rc)", op.install,
                 status, out, why);
}

}  // namespace

uint64_t parse_session(std::string_view out)
{
    const size_t open = out.find("session [");
    if (open == std::string_view::npos) return 0;
    uint64_t id = 0;
    size_t at = open + 9;
    for (; at < out.size() && out[at] >= '0' && out[at] <= '9' && id < (1ull << 40); at++)
        id = id * 10 + static_cast<uint64_t>(out[at] - '0');
    return at > open + 9 && at < out.size() && out[at] == ']' ? id : 0;
}

void run_started(dv::VirtioVsock* vsock, uint32_t port, Runtime* rt)
{
    Gate& g = gate();
    std::lock_guard lock(g.mu);
    g.vsock = vsock;
    g.port = port;
    g.rt = rt;
    g.stop.store(false);
    g.open = vsock != nullptr;
}

void run_stopping()
{
    Gate& g = gate();
    std::unique_lock lock(g.mu);
    if (!g.open && !g.ops) return;
    g.open = false;
    g.stop.store(true);
    g.cv.notify_all();
    // the queued transfers leave at once, the running operations within
    // a slice
    if (!g.cv.wait_for(lock, kStopWait, [&g] { return g.ops == 0; })) {
        if (g.rt) g.rt->log("android: files: an operation did not end within 10 s of the run's stop");
        std::fprintf(stderr, "van: a guest file operation did not end within 10 s of the run's stop\n");
        std::abort();
    }
    g.vsock = nullptr;
    g.rt = nullptr;
}

void set_bounds(const Bounds& bounds)
{
    Gate& g = gate();
    std::lock_guard lock(g.mu);
    g.bounds = bounds;
}

bool list(const std::string& dir_in, std::vector<Entry>* out, std::string* why)
{
    std::string dir;
    if (!normalize(dir_in, &dir, why)) return false;
    Op op(Lane::Quick, nullptr, why);
    if (!op.held()) return false;
    std::vector<sync::Dent> dents;
    bool v2 = false;
    {
        Sync s(op);
        if (!s.open(why)) return false;
        v2 = s.stat_v2();
        sync::Stat st;
        if (!s.stat(dir, true, &st, why)) return false;
        if (st.error) return fail(errno_text(st.error), why);
        if (v2 && type_of(st.mode) != Type::Directory) return fail("not a folder", why);
        if (!s.list(dir, &dents, why)) return false;
    }
    if (dents.empty()) {
        // an empty listing is also what a folder the shell user cannot read gives
        std::string ignored;
        int status = 0;
        if (shell(op, "ls -a -- " + quote(dir) + " >/dev/null", op.idle, &status, &ignored, why) && status != 0)
            return fail("no access", why);
    }
    std::vector<Entry> entries;
    entries.reserve(dents.size());
    std::vector<size_t> links;
    for (const sync::Dent& d : dents) {
        entries.push_back(entry_of(d.name, d.st));
        if (entries.back().symlink && v2) links.push_back(entries.size() - 1);
    }
    if (!links.empty()) {
        // a link's target (in a session of its own: the listing's end is done)
        Sync s(op);
        if (!s.open(why)) return false;
        for (size_t i : links) {
            sync::Stat st;
            if (!s.stat(join(dir, entries[i].name), true, &st, why)) return false;
            if (!st.error) {
                entries[i].type = type_of(st.mode);
                entries[i].size = st.size;
                entries[i].mtime = st.mtime;
            }
        }
    }
    *out = std::move(entries);
    return true;
}

int stat(const std::string& path_in, Entry* out, std::string* why)
{
    std::string path;
    if (!normalize(path_in, &path, why)) return -1;
    Op op(Lane::Quick, nullptr, why);
    if (!op.held()) return -1;
    Sync s(op);
    sync::Stat st;
    if (!s.open(why) || !s.stat(path, true, &st, why)) return -1;
    if (st.error == 2 || st.error == 20) return 0;
    if (st.error) {
        if (why) *why = errno_text(st.error);
        return -1;
    }
    const size_t slash = path.rfind('/');
    *out = entry_of(path.substr(slash + 1), st);
    return 1;
}

bool space(const std::string& path_in, uint64_t* available, uint64_t* total, std::string* why)
{
    std::string path;
    if (!normalize(path_in, &path, why)) return false;
    Op op(Lane::Quick, nullptr, why);
    if (!op.held()) return false;
    std::string out;
    if (!run(op, "df -k -- " + quote(path), &out, why)) return false;
    if (!parse_df(out, available, total)) return fail("df gave no sizes", why);
    return true;
}

bool make_dir(const std::string& path_in, std::string* why)
{
    std::string path;
    if (!normalize(path_in, &path, why)) return false;
    if (!in_storage(path, false)) return fail("not within the shared storage", why);
    Op op(Lane::Quick, nullptr, why);
    if (!op.held()) return false;
    return run(op, "mkdir -- " + quote(path), nullptr, why);
}

bool keys(const std::vector<int>& keycodes, std::string* why)
{
    if (keycodes.empty()) return fail("no Android key code", why);
    std::string command = keycodes.size() == 1 ? "cmd input keyevent" : "cmd input keycombination";
    for (int keycode : keycodes) {
        if (keycode <= 0) return fail("not an Android key code", why);
        command += " " + std::to_string(keycode);
    }
    Op op(Lane::Quick, nullptr, why);
    if (!op.held()) return false;
    return run(op, command, nullptr, why);
}

bool rename(const std::string& from_in, const std::string& to_in, std::string* why)
{
    std::string from, to;
    if (!normalize(from_in, &from, why) || !normalize(to_in, &to, why)) return false;
    if (!in_storage(from, false) || !in_storage(to, false)) return fail("not within the shared storage", why);
    Op op(Lane::Quick, nullptr, why);
    if (!op.held()) return false;
    const std::string q = quote(to);
    return run(op,
               "if [ -e " + q + " ] || [ -L " + q + " ]; then echo 'already exists'; false; else mv -- " + quote(from) +
                   " " + q + "; fi",
               nullptr, why);
}

namespace {

// rm -v names each entry it removed: a line of "." every 64 of them keeps a
// long removal within the bound without progress; its errors ("rm: ...")
// pass; rm -f says nothing of what it could not remove: what is left fails
// it
bool remove_tree(Op& op, const std::string& path, std::string* why)
{
    const std::string q = quote(path);
    return run(op,
               "rm -rfv -- " + q +
                   " 2>&1 | { n=0; while IFS= read -r l; do case $l in 'rm: '*) echo \"$l\";; *) n=$((n+1)); "
                   "[ $((n % 64)) -ne 0 ] || echo .;; esac; done; }; if [ -e " +
                   q + " ] || [ -L " + q + " ]; then echo 'some of it could not be removed'; false; fi",
               nullptr, why);
}

}  // namespace

bool remove(const std::string& path_in, std::string* why)
{
    std::string path;
    if (!normalize(path_in, &path, why)) return false;
    if (!in_storage(path, false)) return fail("not within the shared storage", why);
    // its place among the transfers at its call (a folder's removal is one)
    Place place;
    {
        // what is there (the entry itself: a link is no folder): anything
        // but a folder goes on the quick lane, its place given back
        Op op(Lane::Quick, nullptr, why);
        if (!op.held()) return false;
        sync::Stat st;
        {
            Sync s(op);
            if (!s.open(why) || !s.stat(path, false, &st, why)) return false;
        }
        if (st.error || type_of(st.mode) != Type::Directory) {
            place.give_back();
            return remove_tree(op, path, why);
        }
    }
    // a folder: a transfer, in its turn
    Op op(Lane::Transfer, nullptr, why, place.take());
    if (!op.held()) return false;
    return remove_tree(op, path, why);
}

bool push(const std::string& host, const std::string& guest_in, const Progress& progress, std::string* why)
{
    std::string guest;
    if (!normalize(guest_in, &guest, why)) return false;
    if (!in_storage(guest, false)) return fail("not within the shared storage", why);
    const int fd = ::open(host.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail("cannot open the host file: " + std::string(std::strerror(errno)), why);
    uint32_t mtime = 0;
    uint64_t size = 0;
    if (!host_mtime(fd, &mtime, &size)) {
        ::close(fd);
        return fail("the host file is not a regular file", why);
    }
    Op op(Lane::Transfer, &progress, why);
    bool ok = false;
    if (op.held()) {
        // written under a hidden name beside it, then renamed over it: a
        // file it replaces stays whole until the copy is
        static std::atomic<unsigned> serial{0};
        const std::string partial = guest.substr(0, guest.rfind('/')) + "/.van-partial-" + std::to_string(::getpid()) +
                                    "-" + std::to_string(serial.fetch_add(1));
        if (partial.size() + 1 + std::to_string(S_IFREG | 0644).size() > sync::kPathMax) {
            ::close(fd);
            return fail(kPushPathTooLong, why);
        }
        const auto t0 = Clock::now();
        {
            Sync s(op);
            ok = s.open(why) && send_file(op, s, fd, size, mtime, partial, why);
        }
        const std::string p = quote(partial), q = quote(guest);
        if (ok) {
            op.cleanup = true;  // what was sent is renamed or removed, a cancel now notwithstanding
            // a name the storage refuses (its FUSE: " * : < > ? \ | and
            // control characters) fails the mv: the partial file goes too
            ok = run(op,
                     "if [ -d " + q + " ]; then rm -f -- " + p + "; echo 'a folder has that name'; false; else mv -f -- " +
                         p + " " + q + " 2>/dev/null || { rm -f -- " + p +
                         "; echo 'the storage refused the name'; false; }; fi",
                     nullptr, why);
        } else {
            op.cleanup = true;
            std::string ignored;
            run(op, "rm -f -- " + p, nullptr, &ignored, milliseconds(5000));
        }
        if (ok) {
            op.cleanup = false;
            op.report();
            if (op.rt) op.rt->log("android: files: pushed %.1f MiB in %.1f s", mib(size), seconds_since(t0));
        }
    }
    ::close(fd);
    return ok;
}

bool pull(const std::string& guest_in, const std::string& host, const Progress& progress, std::string* why)
{
    std::string guest;
    if (!normalize(guest_in, &guest, why)) return false;
    Op op(Lane::Transfer, &progress, why);
    if (!op.held()) return false;
    const auto t0 = Clock::now();
    Sync s(op);
    sync::Stat st;
    if (!s.open(why) || !s.stat(guest, true, &st, why)) return false;
    if (st.error) return fail(errno_text(st.error), why);
    if (s.stat_v2() && type_of(st.mode) != Type::Regular) return fail("not a file", why);
    op.total = st.size;
    op.report();
    const std::string part = host + ".partial";
    const int fd = ::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return fail("cannot write the host file: " + std::string(std::strerror(errno)), why);
    Connection& c = s.connection();
    bool ok = c.write(sync::request(sync::kRecv, guest), why);
    while (ok) {
        std::string_view chunk;
        std::string message;
        size_t used = 0;
        const sync::Parse p = sync::recv(c.in(), &chunk, &message, &used);
        if (p == sync::Parse::Need) {
            ok = c.want(c.in().size() + 1, why);
            continue;
        }
        if (p == sync::Parse::Bad) {
            ok = fail(message.empty() ? "the guest refused the file" : message, why);
            break;
        }
        if (p == sync::Parse::Done) {
            c.in().erase(0, used);
            break;
        }
        size_t at = 0;
        while (at < chunk.size()) {
            const ssize_t n = ::write(fd, chunk.data() + at, chunk.size() - at);
            if (n <= 0) {
                ok = fail("writing the host file: " + std::string(std::strerror(errno)), why);
                break;
            }
            at += static_cast<size_t>(n);
        }
        op.done += chunk.size();
        c.in().erase(0, used);
    }
    if (::close(fd) != 0 && ok) ok = fail("writing the host file: " + std::string(std::strerror(errno)), why);
    if (ok && ::rename(part.c_str(), host.c_str()) != 0)
        ok = fail("renaming the host file: " + std::string(std::strerror(errno)), why);
    if (!ok) {
        ::unlink(part.c_str());
        return false;
    }
    op.report();
    if (op.rt) op.rt->log("android: files: pulled %.1f MiB in %.1f s", mib(op.done), seconds_since(t0));
    return true;
}

namespace {

// pm install's --dexopt-compiler-filter is Android 15's (API 35)
constexpr int kFirstFilterOptionApi = 35;

}  // namespace

bool install(const std::string& host, const std::string& guest_in, uint32_t flags, const Progress& progress,
             InstallResult* result)
{
    InstallResult r;
    auto done = [&](bool ok) {
        if (result) *result = r;
        return ok;
    };
    if (host.empty() == guest_in.empty()) {
        r.message = "an install takes a host file or a guest file";
        return done(false);
    }
    std::string guest;
    if (!guest_in.empty() && !normalize(guest_in, &guest, &r.message)) return done(false);
    int fd = -1;
    uint32_t mtime = 0;
    uint64_t size = 0;
    if (!host.empty()) {
        fd = ::open(host.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            r.message = "cannot open the APK: " + std::string(std::strerror(errno));
            return done(false);
        }
        if (!host_mtime(fd, &mtime, &size)) {
            ::close(fd);
            r.message = "the APK is not a regular file";
            return done(false);
        }
    }
    Op op(Lane::Transfer, &progress, &r.message);
    if (!op.held()) {
        if (fd >= 0) ::close(fd);
        return done(false);
    }
    const auto t0 = Clock::now();
    static std::atomic<unsigned> serial{0};
    const std::string stem = "/data/local/tmp/van-install-" + std::to_string(::getpid()) + "-" +
                             std::to_string(serial.fetch_add(1));
    const std::string tmp = stem + ".apk", tmp_dm = stem + ".dm";
    std::string why;
    std::string before;
    bool ok = run(op, "pm list packages -f", &before, &why);
    // the verify filter: pm install's option from API 35 on; before, the
    // install takes the guest's own filter and the package is compiled with
    // verify after it (pm compile -m verify -f; one package's, the guest's
    // defaults unchanged)
    const bool verify = (flags & kInstallVerify) != 0;
    const int api = ok && (verify || fd >= 0) ? guest_api(op) : 0;
    const bool verify_after = verify && api > 0 && api < kFirstFilterOptionApi;
    const std::string filter = verify && !verify_after ? "--dexopt-compiler-filter verify " : "";
    // a host APK's baseline profile as the .dm of the guest's ART version;
    // none with the verify filter before API 35, where the install's own
    // dexopt would compile the profile's methods
    profile::DexMetadata dm;
    if (ok && fd >= 0) {
        if (verify_after) {
            dm.reason = "the verify filter before API 35";
        } else if (api) {
            const profile::Reader read = [fd](uint64_t offset, void* buf, size_t len) {
                size_t got = 0;
                while (got < len) {
                    const ssize_t n =
                        ::pread(fd, static_cast<char*>(buf) + got, len - got, static_cast<off_t>(offset + got));
                    if (n <= 0) return false;
                    got += static_cast<size_t>(n);
                }
                return true;
            };
            dm = profile::make_dm(read, size, api);
        } else {
            dm.reason = "the guest's API level is not known";
        }
    } else if (ok) {
        dm.reason = "the APK is the guest's file";
    }
    bool with_dm = !dm.dm.empty();
    r.profile = with_dm ? dm_summary(dm) : dm.reason;
    // the copies in /data/local/tmp, which the installer reads
    if (ok && fd >= 0) {
        Sync s(op);
        ok = s.open(&why) && send_file(op, s, fd, size, mtime, tmp, &why) &&
             (!with_dm || send_bytes(op, s, dm.dm, mtime, tmp_dm, &why));
    } else if (ok) {
        op.phase = Phase::Copy;
        op.report();
        // a big APK's copy says nothing for long: pm install's bound (a
        // cancel still ends it)
        ok = run(op, "cp -- " + quote(guest) + " " + quote(tmp) + " && chmod 644 " + quote(tmp), nullptr, &why,
                 op.install);
    }
    if (fd >= 0) ::close(fd);
    const double copied = seconds_since(t0);
    const std::string copies = quote(tmp) + " " + quote(tmp_dm);
    auto remove_copies = [&] {
        op.cleanup = true;
        std::string ignored;
        run(op, "rm -f -- " + copies, nullptr, &ignored, milliseconds(5000));
    };
    if (!ok) {
        r.message = why;
        remove_copies();
        return done(false);
    }
    op.phase = Phase::Install;
    op.done = op.total = 0;
    op.report();
    int status = 0;
    std::string out;
    const auto t1 = Clock::now();
    bool installed = false;  // pm's answer is in status and out
    if (with_dm) {
        bool committed = false;
        ok = install_session(op, tmp, size, tmp_dm, dm.dm.size(), filter, &committed, &status, &out, &why);
        const std::string code = install_code(out);
        if (ok && committed && code != "INSTALL_FAILED_BAD_DEX_METADATA") {
            installed = true;
            remove_copies();
            op.cleanup = false;
        } else if (ok) {
            // a session that failed before its commit, or a refused .dm:
            // the plain install, as without a profile
            const std::string words = code.empty() ? trimmed(plain_message(out)) : code;
            r.profile = "the guest refused the .dm: " + (words.empty() ? "exit status " + std::to_string(status) : words);
            if (op.rt) op.rt->log("android: files: %s; installing without it", r.profile.c_str());
            with_dm = false;
        }
    }
    if (ok && !installed)
        ok = shell(op, "pm install -r -t " + filter + quote(tmp) + "; rc=$?; rm -f -- " + copies + "; (exit $rc)",
                   op.install, &status, &out, &why);
    const double installing = seconds_since(t1);
    if (!ok) {
        r.message = why;
        remove_copies();
        return done(false);
    }
    r.dm = with_dm;
    r.message = plain_message(out);
    r.code = install_code(out);
    const bool success = status == 0 && out.find("Success") != std::string::npos;
    if (op.rt)
        op.rt->log("android: files: install of a %.1f MiB APK%s %s (%s): copied in %.1f s, pm install %.1f s: %s",
                   mib(size), (flags & kInstallVerify) ? " (verify filter)" : "",
                   with_dm ? "with a .dm of its baseline profile" : "without a .dm", r.profile.c_str(), copied,
                   installing, success ? "Success" : (r.code.empty() ? "failed" : r.code.c_str()));
    if (!success) {
        if (r.message.empty()) r.message = "pm install ended with status " + std::to_string(status);
        return done(false);
    }
    std::string after;
    if (run(op, "pm list packages -f", &after, &why)) {
        const auto changed = changed_packages(parse_packages(before), parse_packages(after));
        if (!changed.empty()) r.package = changed.front();
    }
    if (!r.package.empty()) {
        std::string dump;
        if (run(op, "dumpsys package " + quote(r.package) + " | grep -m 1 versionName=", &dump, &why))
            r.version = parse_version(dump);
    }
    if (verify_after && !r.package.empty()) {
        const auto t2 = Clock::now();
        std::string compiled;
        const bool ok_compile = run(op, "pm compile -m verify -f " + quote(r.package), &compiled, &why, op.install);
        if (op.rt)
            op.rt->log("android: files: %s compiled with the verify filter after its install (API %d): %s in %.1f s",
                       r.package.c_str(), api, ok_compile ? "Success" : "failed", seconds_since(t2));
    }
    if (!r.package.empty()) {
        // its dexopt status (run-from-apk: dex2oat did not finish, as
        // installd's time limit ends it): pm art is Android 14's ART
        // service; Android 13's package dump has the same line in its
        // Dexopt state
        std::string dump;
        if (run(op, "pm art dump " + quote(r.package), &dump, &why)) r.dexopt = parse_dexopt(dump);
        if (r.dexopt.empty() &&
            run(op, "dumpsys package " + quote(r.package) + " | grep -A 3 'Dexopt state:'", &dump, &why))
            r.dexopt = parse_dexopt(dump);
        if (op.rt)
            op.rt->log("android: files: installed %s %s: dexopt %s", r.package.c_str(), r.version.c_str(),
                       r.dexopt.empty() ? "unknown" : r.dexopt.c_str());
    }
    return done(true);
}

}  // namespace van::runtime::android::files
