// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-guest-notifications: the guest's notifications to the host
// (android/guest_notifications.h). The channel's frames (big-endian
// lengths written out by hand here; split byte by byte, joined, a length
// of 0 or past 256 KiB and a field past its frame refused, a field cut at
// a UTF-8 character's start); the helper's messages (each kind, missing
// fields and numbers refused, a later protocol's extra fields ignored, a
// post's image id and kind, an image refused without a hex id or with
// bytes that are no PNG or JPEG); images' formats and sizes (a PNG's IHDR,
// a JPEG's frame header past other segments and fill bytes; truncated,
// zero, oversized or other bytes none); the channel's image cache (the
// least recently used dropped past 32);
// the guest's state of the helper from the API 37 notification service's
// dump lines and sha256sum's lines of its files (fresh data, allowed, its
// access turned off in Settings, uninstalled, other listeners beside it,
// other users, the short form of the component, a dump without the lines;
// the embedded APK, another APK, a split beside it, a file that cannot be
// read, no file); the helper's install, allow and removal
// (ensure_notification_helper) against a model of the guest's packages,
// files and listeners across boots: fresh data installed (the embedded APK
// byte for byte) and allowed; kept at the next boot; a turn-off in
// Android's Settings kept (never allowed again); an older version updated;
// the same version with other bytes, a split beside ours and a newer
// version (anyone's, AOSP's test key is public) replaced, never allowed
// while not ours, a grant kept and a turn-off kept; another signer's
// uninstalled and installed anew, its user's turn-off recorded again after
// the uninstall (also by the next try when that was lost); an install that
// leaves another APK and a file that cannot be hashed never allowed; off
// the uninstall alone, read back, which clears Android's record so a later
// on allows it again (also on Android 13 and 14, whose uninstall keeps the
// user-set record); an uninstall that fails or keeps the package leaving
// the access as it was (no user-set turn-off); nothing to remove; an image
// older than API 28 skipped; a failed read, install (also with its answer
// lost) or allow leaves it to the next try; a key in a log line as its
// package and FNV-1a, never its tag. The worker (GuestNotifications) with a
// scripted shell and a scripted helper channel: the state, the messages to
// the host in order (connecting, the history, synced, connected, a post, a
// removal), a tap (open, ready, am start with the ticket, opened), a tap
// that gets no answer, the taps' log lines without their keys, the channel
// ending and the turn-off in Settings told (never allowed again), a helper
// changed in the guest replaced before the next connection, a change to
// off removing the helper at once, a helper of another protocol not read,
// untouched doing nothing, a stop within its bound, posts with their image
// (sent once, then named; one the channel was not sent: the post without
// it, told once; a new
// connection's cache empty). The adb service stream (ServiceSession, its messages:
// the OPEN of the service, writes held until the stream opened and one
// WRTE at a time, cut at the device's payload; refused before it opened;
// and guest_service_stream() both ways over a guest's vsock driver with a
// scripted adbd and helper).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "guest_adb.h"
#include "guest_notifications.h"
#include "van/devices/irq.h"
#include "van/devices/virtio/mmio_transport.h"
#include "van/devices/virtio/vsock.h"
#include "vsock_guest.h"

using namespace van::runtime::android;
namespace dv = van::devices::virtio;
namespace vs = van::devices::virtio::vsock;
using van_test::GuestVsock;
using van_test::VsockPacket;

namespace {

using Clock = std::chrono::steady_clock;
using ms = std::chrono::milliseconds;

std::string be32(uint32_t v)
{
    std::string s;
    for (int i = 3; i >= 0; i--) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
    return s;
}

std::string be16(uint32_t v)
{
    return std::string{static_cast<char>((v >> 8) & 0xff), static_cast<char>(v & 0xff)};
}

// A frame written out by hand (the oracle of encode_frame())
std::string hand_frame(const std::vector<std::string>& fields)
{
    std::string body;
    for (const auto& f : fields) body += be16(static_cast<uint32_t>(f.size())) + f;
    return be32(static_cast<uint32_t>(body.size())) + body;
}

std::vector<std::vector<std::string>> read_all(FrameReader& r)
{
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> f;
    while (r.next(f)) out.push_back(f);
    return out;
}

const char* kPm = "pm list packages --show-versioncode org.virtualandroidnext.notifications 2>&1";
const char* kFull = "org.virtualandroidnext.notifications/org.virtualandroidnext.notifications.NotificationsListener";
const char* kOther = "com.example.wear/com.example.wear.Bridge";

// The notification service's listener lines as API 37.0 r6 prints them
// (ManagedServices.dump, sed's range), the approved list ':' apart, the
// user set as an ArraySet
std::string dump_lines(const std::set<std::string>& allowed, const std::set<std::string>& user_set)
{
    auto join = [](const std::set<std::string>& s, const char* sep) {
        std::string out;
        for (const auto& x : s) out += (out.empty() ? "" : sep) + x;
        return out;
    };
    return "    Allowed notification listeners:\n      " + join(allowed, ":") +
           " (user: 0 isPrimary: true)\n    Approved uids for user 0: [10156]\n    Has user set:\n      userId=0 value={" +
           join(user_set, ", ") + "}\n    All notification listeners (" + std::to_string(allowed.size()) +
           ") enabled for current profiles:\n";
}

// The guest's packages and listeners as pm and the notification service
// keep them, answering the helper's commands (written out by hand here)
struct Guest {
    std::optional<unsigned> version;   // the helper installed
    bool other_signer = false;         // ... by another key
    std::string apk;                   // its base APK's SHA-256 ("" another than ours)
    int splits = 0;                    // its split APKs
    bool unreadable = false;           // sha256sum cannot read its files
    int fail_uninstall = 0;            // the next n uninstalls fail, the package kept
    bool allowed_foreign = false;      // allow_listener ran while another APK was installed
    int fail_disallow = 0;             // the next n disallow_listener commands do not run
    bool install_other = false;        // an install answers Success, the files another APK
    bool uninstall_keeps = false;      // an uninstall answers Success, the package kept
    bool keeps_user_set = false;       // Android 13 and 14: an uninstall keeps the user-set record
    std::set<std::string> allowed;     // approved listeners of user 0
    std::set<std::string> user_set;    // their user-set record
    bool older_sdk = false;            // an image older than API 28
    bool no_dump = false;              // a dump without the listeners' lines
    int fail_state = 0;                // the next n state reads do not run
    bool lose_install_answer = false;  // the install runs, its answer is lost
    bool fail_allow = false;
    std::string installed_apk;         // the bytes the install command carried
    std::vector<std::string> commands;

    bool ours() const { return version && apk == notification_helper_apk_sha256() && splits == 0; }
    std::string state() const
    {
        std::string pm = version ? "package:org.virtualandroidnext.notifications versionCode:" +
                                       std::to_string(*version) + "\n"
                                 : "";
        // a longer name the filter also matches
        pm += "package:org.virtualandroidnext.notifications.test versionCode:9\n";
        // sha256sum of each file pm path names
        std::string files;
        if (version) {
            const std::string dir = "/data/app/~~Zm9vYmFyMTIzNA==/org.virtualandroidnext.notifications-cXV4MTIz==/";
            const std::string base = apk.empty() ? std::string(64, '1') : apk;
            files = unreadable ? "sha256sum: " + dir + "base.apk: Permission denied\n" : base + "  " + dir + "base.apk\n";
            for (int i = 0; i < splits && !unreadable; i++) {
                files += std::string(64, static_cast<char>('a' + i)) + "  " + dir + "split_" + std::to_string(i) +
                         ".apk\n";
            }
        }
        return pm + "~\n" + (no_dump ? std::string("Can't find service: notification\n") : dump_lines(allowed, user_set)) +
               "~\n" + files;
    }
    static std::string state_command()
    {
        return std::string(kPm) + "; echo '~'; dumpsys notification p org.virtualandroidnext.notifications 2>&1 | "
                                  "sed -n '/^    Allowed notification listeners:/,/^    All notification listeners/p'; "
                                  "echo '~'; for f in $(pm path org.virtualandroidnext.notifications 2>/dev/null | "
                                  "sed -n 's/^package://p'); do sha256sum \"$f\" 2>&1; done";
    }
    void uninstall()
    {
        version.reset();
        other_signer = false;
        apk.clear();
        splits = 0;
        allowed.erase(kFull);
        if (!keeps_user_set) user_set.erase(kFull);
    }
    bool shell(const std::string& c, std::string* out, std::string* why)
    {
        commands.push_back(c);
        const std::string allow =
            "cmd notification allow_listener org.virtualandroidnext.notifications/.NotificationsListener 0 2>&1; "
            "echo '~'; ";
        const std::string disallow =
            "cmd notification disallow_listener org.virtualandroidnext.notifications/.NotificationsListener 0 2>&1; "
            "echo '~'; ";
        const std::string install_tail = "' | base64 -d | pm install -r -S " +
                                         std::to_string(notification_helper_apk_size()) + " 2>&1";
        if (c == state_command()) {
            if (fail_state > 0) {
                fail_state--;
                *why = "no answer within 60000 ms";
                return false;
            }
            *out = state();
            return true;
        }
        if (c.rfind("echo '", 0) == 0 && c.size() > install_tail.size() &&
            c.compare(c.size() - install_tail.size(), install_tail.size(), install_tail) == 0) {
            installed_apk = c.substr(6, c.size() - 6 - install_tail.size());
            if (older_sdk) {
                *out = "Failure [INSTALL_FAILED_OLDER_SDK: Requires newer sdk version #28 (current version is #27)]\n";
                return true;
            }
            if (version && other_signer) {
                *out = "Failure [INSTALL_FAILED_UPDATE_INCOMPATIBLE: Existing package "
                       "org.virtualandroidnext.notifications signatures do not match newer version; ignoring!]\n";
                return true;
            }
            if (version && *version > kNotificationHelperVersion) {
                *out = "Failure [INSTALL_FAILED_VERSION_DOWNGRADE: Downgrade detected: Update version code " +
                       std::to_string(kNotificationHelperVersion) + " is older than current " +
                       std::to_string(*version) + "]\n";
                return true;
            }
            // a full install: the embedded APK, no splits; an update keeps the listener's record
            version = kNotificationHelperVersion;
            apk = install_other ? std::string(64, 'd') : std::string(notification_helper_apk_sha256());
            splits = 0;
            if (lose_install_answer) {
                lose_install_answer = false;
                *why = "the guest closed the connection";
                return false;
            }
            *out = "Success\n";
            return true;
        }
        if (c == "pm uninstall org.virtualandroidnext.notifications 2>&1") {
            if (!version || fail_uninstall > 0) {
                if (fail_uninstall > 0) fail_uninstall--;
                *out = "Failure [DELETE_FAILED_INTERNAL_ERROR]\n";
                return true;
            }
            if (!uninstall_keeps) uninstall();
            *out = "Success\n";
            return true;
        }
        if (c == allow + state_command()) {
            if (fail_allow) {
                *out = "Error occurred. Check logcat for details. Caller must hold MANAGE_NOTIFICATION_LISTENERS\n~\n" +
                       state();
                return true;
            }
            // the notification service approves a component whether or not it is installed
            if (version && !ours()) allowed_foreign = true;
            allowed.insert(kFull);
            user_set.insert(kFull);
            *out = "~\n" + state();
            return true;
        }
        if (c == disallow + state_command()) {
            if (fail_disallow > 0) {
                fail_disallow--;
                *why = "the guest closed the connection";
                return false;
            }
            // ... and records its turn-off alike (userSet)
            allowed.erase(kFull);
            user_set.insert(kFull);
            *out = "~\n" + state();
            return true;
        }
        *why = "an unexpected command: " + c.substr(0, 120);
        return false;
    }
    HelperOutcome boot(bool on, bool* keep_off = nullptr)
    {
        commands.clear();
        return ensure_notification_helper(
            [this](const std::string& c, std::string* o, std::string* w) { return shell(c, o, w); }, on, keep_off);
    }
    // the index of the first command with part (-1 none)
    int index_of(const char* part) const
    {
        for (size_t i = 0; i < commands.size(); i++) {
            if (commands[i].find(part) != std::string::npos) return static_cast<int>(i);
        }
        return -1;
    }
    // a user's turn-off in Android's Settings (Settings' toggle: userSet)
    void user_turns_off()
    {
        allowed.erase(kFull);
        user_set.insert(kFull);
    }
};

bool any_command(const std::vector<std::string>& cs, const char* part)
{
    return std::any_of(cs.begin(), cs.end(), [part](const std::string& c) { return c.find(part) != std::string::npos; });
}

// an allow_listener among the commands (disallow_listener is not one)
bool allows(const std::vector<std::string>& cs)
{
    return std::any_of(cs.begin(), cs.end(),
                       [](const std::string& c) { return c.rfind("cmd notification allow_listener ", 0) == 0; });
}

std::string decode_base64(const std::string& in)
{
    static const std::string chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=') break;
        const size_t v = chars.find(c);
        if (v == std::string::npos) continue;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xff));
        }
    }
    return out;
}

// ---- the worker's rig: a scripted shell (the Guest model, and am start)
// and a scripted helper channel ----

struct Helper {
    std::mutex mu;
    std::deque<std::string> to_host;  // frames the helper sends next
    std::string from_host;            // what the host wrote
    bool close = false;               // the helper closes the stream
    std::string protocol = "1";
    unsigned connects = 0;
    bool answer_opens = true;         // ready to each open, opened once am start ran
    std::vector<std::string> opens;   // the opens' keys
    std::map<std::string, std::string> tickets;
};

struct WorkerRig {
    Guest guest;
    Helper helper;
    std::mutex mu;
    std::vector<HostNotification> got;
    std::vector<std::string> logs;
    std::vector<std::string> starts;  // am start commands
    std::condition_variable cv;

    GuestNotifications::Options options()
    {
        GuestNotifications::Options o;
        o.shell = [this](const std::string& c, ms, const std::atomic<bool>& cancel, std::string* out, std::string* why) {
            if (cancel.load()) {
                *why = "cancelled";
                return false;
            }
            if (c.rfind("input keyevent KEYCODE_WAKEUP; am start -n ", 0) == 0) {
                {
                    std::lock_guard lock(mu);
                    starts.push_back(c);
                }
                // the ticket's activity fires the intent: the helper answers
                std::lock_guard lock(helper.mu);
                for (const auto& [key, ticket] : helper.tickets) {
                    if (helper.answer_opens && c.find("--es ticket " + ticket + " ") != std::string::npos) {
                        helper.to_host.push_back(encode_frame({"opened", key, "sent"}));
                    }
                }
                *out = "Starting: Intent { cmp=org.virtualandroidnext.notifications/.OpenActivity (has extras) }\n";
                return true;
            }
            std::lock_guard lock(mu);
            return guest.shell(c, out, why);
        };
        o.stream = [this](const std::string& service, const ServiceStream& s, const std::atomic<bool>& cancel,
                          std::string* why) {
            bool listening;
            {
                std::lock_guard lock(mu);
                listening = service == "localabstract:virtualandroidnext.notifications" && guest.version &&
                            guest.allowed.count(kFull);
            }
            if (!listening) {
                *why = "the guest's adbd refused the stream";
                return false;
            }
            {
                std::lock_guard lock(helper.mu);
                helper.connects++;
                helper.close = false;
                helper.from_host.clear();
                // as the helper sends at a connection
                helper.to_host.push_front(encode_frame({"synced", "1"}));
                helper.to_host.push_front(encode_frame({"posted", "-1|android|19|null|1000", "android",
                                                        "Android System", "qwerty2 configured",
                                                        "Keyboard layout set to English (US). Tap to change.",
                                                        "1795663502615", "3"}));
                helper.to_host.push_front(encode_frame({"hello", helper.protocol, "1"}));
            }
            if (s.on_open) s.on_open();
            FrameReader in;
            while (!cancel.load()) {
                std::deque<std::string> out;
                bool close;
                {
                    std::lock_guard lock(helper.mu);
                    out.swap(helper.to_host);
                    close = helper.close;
                }
                for (const auto& f : out) {
                    // split in two pieces, as a stream may cut it
                    s.on_output(std::string_view(f).substr(0, f.size() / 2));
                    s.on_output(std::string_view(f).substr(f.size() / 2));
                }
                if (close) return true;
                const std::string w = s.input();
                if (!w.empty()) {
                    in.feed(w);
                    std::vector<std::string> f;
                    std::lock_guard lock(helper.mu);
                    helper.from_host += w;
                    while (in.next(f)) {
                        if (f.size() == 3 && f[0] == "open") {
                            helper.opens.push_back(f[1]);
                            helper.tickets[f[1]] = f[2];
                            if (helper.answer_opens) helper.to_host.push_back(encode_frame({"ready", f[1]}));
                        }
                    }
                }
                std::this_thread::sleep_for(ms(5));
            }
            *why = "cancelled";
            return false;
        };
        o.deliver = [this](const HostNotification& n) {
            std::lock_guard lock(mu);
            got.push_back(n);
            cv.notify_all();
        };
        o.log = [this](const std::string& line) {
            std::lock_guard lock(mu);
            logs.push_back(line);
        };
        o.tries = 2;
        o.retry = ms(20);
        o.reconnect = ms(20);
        o.reconnect_max = ms(80);
        o.open_timeout = ms(300);
        o.slice = ms(10);
        o.ticket = [] {
            static std::atomic<int> n{0};
            return "00112233445566778899aabbccddee" + std::to_string(10 + n.fetch_add(1));
        };
        return o;
    }

    // waits until pred holds over what the host got (bounded)
    bool wait(const std::function<bool(const std::vector<HostNotification>&)>& pred, ms limit = ms(5000))
    {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, limit, [&] { return pred(got); });
    }
    static bool has_state(const std::vector<HostNotification>& g, HelperLink l)
    {
        return std::any_of(g.begin(), g.end(), [l](const HostNotification& n) {
            return n.kind == HostNotification::Kind::State && n.state == static_cast<int32_t>(l);
        });
    }
    static size_t count(const std::vector<HostNotification>& g, HostNotification::Kind k)
    {
        return static_cast<size_t>(
            std::count_if(g.begin(), g.end(), [k](const HostNotification& n) { return n.kind == k; }));
    }
    std::vector<std::string> commands()
    {
        std::lock_guard lock(mu);
        return guest.commands;
    }
};

}  // namespace

// ---- frames ----

TEST(frames_as_written_out)
{
    CHECK(encode_frame({"hello", "1", "1"}) == hand_frame({"hello", "1", "1"}));
    CHECK(encode_frame({"open", "0|com.example|1|null|10100", "0123456789abcdef"}) ==
          be32(2 + 4 + 2 + 26 + 2 + 16) + be16(4) + "open" + be16(26) + "0|com.example|1|null|10100" + be16(16) +
              "0123456789abcdef");
    // an empty field is a field
    CHECK(encode_frame({"posted", ""}) == hand_frame({"posted", ""}));
    // no fields, or too much: none
    CHECK(encode_frame({}).empty());
    CHECK(encode_frame(std::vector<std::string>(5, std::string(60000, 'a'))).empty());
    // a field past kMaxField cut at a UTF-8 character's start (3-byte 通)
    std::string chinese;
    while (chinese.size() < kMaxField + 2) chinese += "通";
    const std::string f = encode_frame({chinese});
    REQUIRE(f.size() > 6);
    const size_t len = (size_t{static_cast<uint8_t>(f[4])} << 8) | static_cast<uint8_t>(f[5]);
    CHECK(len <= kMaxField && len % 3 == 0 && len > kMaxField - 3);
}

TEST(frames_read_split_and_joined)
{
    const std::string a = hand_frame({"posted", "k", "pkg", "App", "Title", "Text 通知", "1795663502615", "0"});
    const std::string b = hand_frame({"removed", "k", "18"});
    FrameReader r;
    std::vector<std::vector<std::string>> got;
    for (char c : a + b) {
        r.feed(std::string_view(&c, 1));
        for (auto& f : read_all(r)) got.push_back(f);
    }
    REQUIRE(got.size() == 2u);
    CHECK(got[0].size() == 8u && got[0][5] == "Text 通知");
    CHECK(got[1] == (std::vector<std::string>{"removed", "k", "18"}));
    FrameReader j;
    j.feed(a + b + a);
    CHECK(read_all(j).size() == 3u);
    CHECK(!j.bad());
}

TEST(frames_refused)
{
    {
        FrameReader r;
        r.feed(be32(0));
        std::vector<std::string> f;
        CHECK(!r.next(f) && r.bad());
    }
    {
        FrameReader r;
        r.feed(be32(kMaxFrame + 1) + "x");
        std::vector<std::string> f;
        CHECK(!r.next(f) && r.bad());
    }
    {
        // a field's length past its frame
        FrameReader r;
        r.feed(be32(4) + be16(9) + "ab");
        std::vector<std::string> f;
        CHECK(!r.next(f) && r.bad() && r.error() == "a field past its frame");
    }
    {
        // a lone byte of a length
        FrameReader r;
        r.feed(be32(1) + "a");
        std::vector<std::string> f;
        CHECK(!r.next(f) && r.bad());
    }
    {
        // not complete yet: no frame, not bad
        FrameReader r;
        r.feed(be32(10) + be16(5));
        std::vector<std::string> f;
        CHECK(!r.next(f) && !r.bad());
    }
}

TEST(helper_messages)
{
    using Kind = HelperMessage::Kind;
    std::string why;
    auto m = parse_helper_message({"hello", "1", "1"}, &why);
    REQUIRE(m);
    CHECK(m->kind == Kind::Hello && m->protocol == "1" && m->version == 1);
    m = parse_helper_message({"posted", "0|p|1|t|10100", "p", "App", "T", "X", "1795663502615", "5", "later"}, &why);
    REQUIRE(m);
    CHECK(m->kind == Kind::Posted && m->key == "0|p|1|t|10100" && m->package == "p" && m->app == "App" &&
          m->title == "T" && m->text == "X" && m->post_time_ms == 1795663502615LL && m->flags == 5);
    m = parse_helper_message({"removed", "k", "10"}, &why);
    REQUIRE(m);
    CHECK(m->kind == Kind::Removed && m->reason == 10);
    m = parse_helper_message({"synced", "3"}, &why);
    REQUIRE(m);
    CHECK(m->kind == Kind::Synced && m->count == 3);
    m = parse_helper_message({"ready", "k"}, &why);
    CHECK(m && m->kind == Kind::Ready && m->key == "k");
    m = parse_helper_message({"opened", "k", "locked"}, &why);
    CHECK(m && m->kind == Kind::Opened && m->result == "locked");
    // refused
    CHECK(!parse_helper_message({}, &why));
    CHECK(!parse_helper_message({"hello", "1"}, &why));
    CHECK(!parse_helper_message({"hello", "1", "x"}, &why));
    CHECK(!parse_helper_message({"posted", "k", "p", "A", "T", "X", "soon", "0"}, &why));
    CHECK(!parse_helper_message({"posted", "k", "p", "A", "T", "X", "1"}, &why));
    CHECK(!parse_helper_message({"removed", "k"}, &why));
    CHECK(!parse_helper_message({"ready", ""}, &why) && why == "ready without a key");
    CHECK(!parse_helper_message({"bye"}, &why) && why.find("unknown") != std::string::npos);
}

// A PNG's first bytes: its signature and IHDR (the rest does not matter here)
std::string png_head(uint32_t w, uint32_t h, size_t pad = 0)
{
    return std::string("\x89PNG\r\n\x1a\n", 8) + be32(13) + "IHDR" + be32(w) + be32(h) +
           std::string("\x08\x06\x00\x00\x00", 5) + be32(0) + std::string(pad, 'p');
}

// A JPEG's first bytes: SOI, an APP0 segment, a fill byte, SOF0
std::string jpeg_head(uint32_t w, uint32_t h, uint8_t sof = 0xc0)
{
    std::string app0 = std::string("\xff\xe0", 2) + be16(16) + std::string("JFIF\0\x01\x01\0\0\x01\0\x01\0\0", 14);
    std::string sof_seg = std::string("\xff", 1) + static_cast<char>(sof) + be16(17) + "\x08" + be16(h) + be16(w) +
                          std::string(10, '\x01');
    return std::string("\xff\xd8", 2) + app0 + "\xff" + sof_seg + std::string("\xff\xda", 2) + be16(2);
}

TEST(images_formats_and_sizes)
{
    auto i = image_info(png_head(144, 72));
    REQUIRE(i);
    CHECK(i->format == ImageInfo::Format::png && i->width == 144 && i->height == 72);
    i = image_info(jpeg_head(480, 240));
    REQUIRE(i);
    CHECK(i->format == ImageInfo::Format::jpeg && i->width == 480 && i->height == 240);
    i = image_info(jpeg_head(320, 640, 0xc2));  // progressive
    CHECK(i && i->width == 320 && i->height == 640);
    // a DHT before the frame header is skipped, not read as one
    std::string dht = std::string("\xff\xd8\xff\xc4", 4) + be16(4) + "ab" + jpeg_head(96, 96).substr(2);
    i = image_info(dht);
    CHECK(i && i->width == 96 && i->height == 96);
    // none
    CHECK(!image_info(""));
    CHECK(!image_info(png_head(144, 72).substr(0, 30)));
    CHECK(!image_info(png_head(0, 72)));
    CHECK(!image_info(png_head(5000, 72)));
    CHECK(!image_info(jpeg_head(480, 240).substr(0, 24)));
    CHECK(!image_info(std::string("\xff\xd8\xff\xda", 4) + be16(2)));  // a scan before any frame header
    CHECK(!image_info("GIF89a....................................."));
    CHECK(image_kind_from("large") == ImageKind::large && image_kind_from("sender") == ImageKind::sender &&
          image_kind_from("app") == ImageKind::app && image_kind_from("picture") == ImageKind::picture);
    CHECK(!image_kind_from("small") && !image_kind_from(""));
}

TEST(image_cache_keeps_the_recently_used)
{
    ImageCache c;
    for (int i = 0; i < 32; i++) c.put("id" + std::to_string(i), "b" + std::to_string(i));
    CHECK(c.size() == 32u);
    REQUIRE(c.get("id0"));
    CHECK(*c.get("id0") == "b0");
    c.put("id32", "b32");  // id1, the least recently used, goes
    CHECK(c.size() == 32u);
    CHECK(c.get("id0") && !c.get("id1") && c.get("id32"));
    c.put("id0", "new");  // put again: replaced, not doubled
    CHECK(c.size() == 32u && *c.get("id0") == "new");
    ImageCache small(2);
    small.put("a", "1");
    small.put("b", "2");
    small.get("a");
    small.put("c", "3");
    CHECK(small.get("a") && !small.get("b") && small.get("c"));
}

TEST(helper_messages_with_images)
{
    using Kind = HelperMessage::Kind;
    std::string why;
    const std::string id = "0123456789abcdef0123456789abcdef";
    auto m = parse_helper_message({"posted", "k", "p", "A", "T", "X", "1", "0", id, "large"}, &why);
    REQUIRE(m);
    CHECK(m->kind == Kind::Posted && m->image_id == id && m->image_kind == ImageKind::large);
    m = parse_helper_message({"posted", "k", "p", "A", "T", "X", "1", "0", "", ""}, &why);
    CHECK(m && m->image_id.empty() && m->image_kind == ImageKind::none);
    // not an id, or another kind: the post without an image
    m = parse_helper_message({"posted", "k", "p", "A", "T", "X", "1", "0", "XYZ", "app"}, &why);
    CHECK(m && m->image_id.empty());
    m = parse_helper_message({"posted", "k", "p", "A", "T", "X", "1", "0", id, "small"}, &why);
    CHECK(m && m->image_id.empty() && m->image_kind == ImageKind::none);
    // version 1's post: none
    m = parse_helper_message({"posted", "k", "p", "A", "T", "X", "1", "0"}, &why);
    CHECK(m && m->image_id.empty());
    const std::string png = png_head(144, 144, 100);
    m = parse_helper_message({"image", id, png}, &why);
    REQUIRE(m);
    CHECK(m->kind == Kind::Image && m->image_id == id && m->data == png);
    CHECK(parse_helper_message({"image", id, jpeg_head(480, 240)}, &why));
    CHECK(!parse_helper_message({"image", id}, &why));
    CHECK(!parse_helper_message({"image", "short", png}, &why) && why == "image without its id");
    CHECK(!parse_helper_message({"image", id, ""}, &why));
    CHECK(!parse_helper_message({"image", id, "not an image at all, just text......"}, &why) &&
          why.find("no PNG or JPEG") != std::string::npos);
    CHECK(!parse_helper_message({"image", id, png_head(144, 144, kMaxImage)}, &why));
    // an image's frame carries its bytes, NUL and high bytes too
    FrameReader r;
    r.feed(encode_frame({"image", id, png}));
    std::vector<std::string> f;
    REQUIRE(r.next(f));
    CHECK(f.size() == 3u && f[2] == png);
}

// ---- the guest's state ----

TEST(helper_messages_with_a_conversation)
{
    std::string why;
    const std::string a = "0123456789abcdef0123456789abcdef", g = "fedcba9876543210fedcba9876543210";
    auto posted = [&](std::vector<std::string> extra) {
        std::vector<std::string> f = {"posted", "k", "p", "A", "VAN group: Bob", "hi", "1", "0", a, "sender"};
        f.insert(f.end(), extra.begin(), extra.end());
        return parse_helper_message(f, &why);
    };
    // a group's (helper version 6): every field
    auto m = posted({"Bob", a, "VAN group", "1", g, "shortcut-7", "Cara\nDan"});
    REQUIRE(m);
    CHECK(m->sender == "Bob" && m->avatar_id == a && m->conversation == "VAN group" && m->group &&
          m->group_icon_id == g && m->conversation_id == "shortcut-7");
    CHECK((m->participants == std::vector<std::string>{"Cara", "Dan"}));
    CHECK(m->image_id == a && m->image_kind == ImageKind::sender);
    // one-to-one, no avatar: none of its ids
    m = posted({"Ann", "", "", "0", "", "", ""});
    REQUIRE(m);
    CHECK(m->sender == "Ann" && m->avatar_id.empty() && !m->group && m->group_icon_id.empty() &&
          m->participants.empty());
    // another notification's: empty fields
    m = posted({"", "", "", "0", "", "", ""});
    CHECK(m && m->sender.empty() && !m->group);
    // an id that is no id: none; the post and the rest kept
    m = posted({"Ann", "not-an-id", "", "0", "XYZ", "", ""});
    CHECK(m && m->sender == "Ann" && m->avatar_id.empty() && m->group_icon_id.empty());
    // a group flag other than 0 or 1, or fields missing: no conversation
    m = posted({"Ann", a, "", "yes", "", "", ""});
    CHECK(m && m->sender.empty() && m->avatar_id.empty() && !m->group);
    m = posted({"Ann", a, "VAN group", "1", g, ""});
    CHECK(m && m->sender.empty() && !m->group);
    // empty names dropped, at most kMaxParticipants, later fields ignored
    m = posted({"Bob", a, "T", "1", "", "", "\nC1\n\nC2\nC3\nC4\nC5\nC6\nC7\nC8\nC9\n", "a later field"});
    REQUIRE(m);
    CHECK(m->participants.size() == kMaxParticipants && m->participants.front() == "C1" &&
          m->participants.back() == "C8");
}

TEST(helper_state_from_the_dump)
{
    HelperState st;
    std::string why;
    // the third section: sha256sum's lines of the package's files
    const std::string base = "/data/app/~~Zm9vYmFyMTIzNA==/org.virtualandroidnext.notifications-cXV4MTIz==/base.apk";
    const std::string ours = std::string(notification_helper_apk_sha256()) + "  " + base + "\n";
    auto state = [](const std::string& two, const std::string& files = "") { return two + "~\n" + files; };
    // fresh data: not installed, nothing allowed, no file
    CHECK(parse_helper_state(state(std::string("~\n") + dump_lines({}, {})), &st, &why));
    CHECK(!st.version && !st.allowed && !st.user_set && st.files.empty() && !st.ours());
    // installed and allowed by the shell's allow_listener (user set), the embedded APK
    CHECK(parse_helper_state(state("package:org.virtualandroidnext.notifications versionCode:1\n~\n" +
                                       dump_lines({kFull, kOther}, {kFull}),
                                   ours),
                             &st, &why));
    CHECK(st.version == 1u && st.allowed && st.user_set && st.files.size() == 1u && st.ours());
    // another APK, or ours with a split, or a file sha256sum cannot read: not ours
    const std::string installed = "package:org.virtualandroidnext.notifications versionCode:3\n~\n" + dump_lines({}, {});
    CHECK(parse_helper_state(state(installed, std::string(64, 'f') + "  " + base + "\n"), &st, &why));
    CHECK(st.version == 3u && st.files.size() == 1u && !st.ours());
    CHECK(parse_helper_state(state(installed, ours + std::string(64, '0') + "  /data/app/x/split_a.apk\n"), &st,
                             &why));
    CHECK(st.files.size() == 2u && !st.ours());
    CHECK(parse_helper_state(state(installed, "sha256sum: " + base + ": Permission denied\n"), &st, &why));
    CHECK(st.files.empty() && st.unread.find("Permission denied") != std::string::npos && !st.ours());
    CHECK(parse_helper_state(state(installed, std::string(63, 'a') + "  " + base + "\n"), &st, &why));
    CHECK(st.files.empty() && !st.unread.empty());
    // installed, its files not listed (pm path gave none): not ours
    CHECK(parse_helper_state(state(installed), &st, &why));
    CHECK(st.version && st.files.empty() && st.unread.empty() && !st.ours());
    // turned off in Settings: set, not allowed (API 37.0 r6's own lines)
    const std::string revoked =
        "package:org.virtualandroidnext.notifications versionCode:1\n~\n"
        "    Allowed notification listeners:\n"
        "       (user: 0 isPrimary: true)\n"
        "    Approved uids for user 0: []\n"
        "    Has user set:\n"
        "      userId=0 value={org.virtualandroidnext.notifications/"
        "org.virtualandroidnext.notifications.NotificationsListener}\n"
        "    All notification listeners (0) enabled for current profiles:\n";
    CHECK(parse_helper_state(state(revoked, ours), &st, &why));
    CHECK(st.version == 1u && !st.allowed && st.user_set);
    // after an uninstall: the user set emptied (API 37.0 r6)
    CHECK(parse_helper_state(state("~\n    Allowed notification listeners:\n       (user: 0 isPrimary: true)\n"
                                   "    Approved uids for user 0: []\n    Has user set:\n      userId=0 value={}\n"
                                   "    All notification listeners (0) enabled for current profiles:\n"),
                             &st, &why));
    CHECK(!st.version && !st.allowed && !st.user_set);
    // another user's or a secondary list's, the short form, another listener only
    CHECK(parse_helper_state(state("~\n    Allowed notification listeners:\n      " + std::string(kFull) +
                                   " (user: 10 isPrimary: true)\n      " + kFull +
                                   " (user: 0 isPrimary: false)\n      " + kOther +
                                   " (user: 0 isPrimary: true)\n    Has user set:\n      userId=10 value={" + kFull +
                                   "}\n"),
                             &st, &why));
    CHECK(!st.allowed && !st.user_set);
    CHECK(parse_helper_state(state("~\n    Allowed notification listeners:\n      "
                                   "org.virtualandroidnext.notifications/.NotificationsListener (user: 0 isPrimary: "
                                   "true)\n"),
                             &st, &why));
    CHECK(st.allowed);
    // refused: not the three sections, no listeners' lines, a version that is no number
    CHECK(!parse_helper_state("package:x\n", &st, &why));
    CHECK(!parse_helper_state(std::string("~\n") + dump_lines({}, {}), &st, &why));
    CHECK(!parse_helper_state(state("~\nCan't find service: notification\n"), &st, &why) &&
          why.find("no listeners' lines") != std::string::npos);
    CHECK(!parse_helper_state(state("package:org.virtualandroidnext.notifications versionCode:one\n~\n" +
                                    dump_lines({}, {})),
                              &st, &why));
    // a longer name the filter matches is not the helper
    CHECK(parse_helper_state(state("package:org.virtualandroidnext.notifications.test versionCode:4\n~\n" +
                                   dump_lines({}, {})),
                             &st, &why));
    CHECK(!st.version);
}

TEST(helper_commands)
{
    CHECK(helper_state_command() == Guest::state_command());
    CHECK(notification_helper_apk_sha256().size() == 64u);
    CHECK(helper_open_command("0123456789abcdef") ==
          "input keyevent KEYCODE_WAKEUP; am start -n org.virtualandroidnext.notifications/.OpenActivity --es "
          "ticket 0123456789abcdef 2>&1");
    CHECK(helper_open_started("Starting: Intent { cmp=org.virtualandroidnext.notifications/.OpenActivity (has "
                              "extras) }\n"));
    CHECK(!helper_open_started("Starting: Intent { ... }\nError type 3\nError: Activity class does not exist.\n"));
    CHECK(!helper_open_started("Security exception: Permission Denial\n"));
    // the off is the uninstall alone; disallow_listener reads the state back
    CHECK(helper_uninstall_command() == "pm uninstall org.virtualandroidnext.notifications 2>&1");
    CHECK(helper_disallow_command().rfind(
              "cmd notification disallow_listener org.virtualandroidnext.notifications/.NotificationsListener 0 2>&1; "
              "echo '~'; ",
              0) == 0);
    for (const std::string& c : {helper_state_command(), helper_install_command(), helper_allow_command(),
                                 helper_disallow_command(), helper_uninstall_command(),
                                 helper_open_command("0123456789abcdef")}) {
        CHECK(c.find("force-stop") == std::string::npos);
        CHECK(c.find("settings put") == std::string::npos);
        CHECK(c.find("su ") == std::string::npos);
    }
    // a key in a log line: its package and its FNV-1a (the helper's and the app's tests pin the same), never its tag
    CHECK(notification_key_label("0|com.example.mail|7|ann@example.org|10123") == "com.example.mail #c1ce2180");
    // FNV-1a's own test vector ("a": e40c292c), as the helper's and the app's
    CHECK(notification_key_label("a") == "? #e40c292c");
    CHECK(notification_key_label("-1|android|19|null|1000").rfind("android #", 0) == 0);
    CHECK(notification_key_label("").rfind("? #", 0) == 0);
}

TEST(helper_once_per_data)
{
    using Outcome = HelperOutcome::Outcome;
    Guest g;
    // fresh data: installed (the embedded APK byte for byte) and allowed
    auto r = g.boot(true);
    CHECK(r.outcome == Outcome::Installed && r.detail.empty() && r.version == kNotificationHelperVersion);
    CHECK(g.allowed.count(kFull) && g.version == kNotificationHelperVersion);
    CHECK(decode_base64(g.installed_apk).size() == notification_helper_apk_size());
    CHECK(decode_base64(g.installed_apk) == decode_base64(std::string(notification_helper_apk_base64())));
    CHECK(g.commands.size() == 4u);  // state, install, state, allow (+ state)
    // the next boot: kept, one read
    r = g.boot(true);
    CHECK(r.outcome == Outcome::Kept && g.commands.size() == 1u);
    // the user turns it off in Android's Settings: kept so, never allowed again
    g.user_turns_off();
    for (int i = 0; i < 2; i++) {
        r = g.boot(true);
        CHECK(r.outcome == Outcome::Revoked && g.commands.size() == 1u);
        CHECK(!allows(g.commands));
    }
    // off: uninstalled (read back); Android's record goes with it
    r = g.boot(false);
    CHECK(r.outcome == Outcome::Removed && r.detail == std::to_string(kNotificationHelperVersion));
    CHECK(!g.version && !g.allowed.count(kFull) && !g.user_set.count(kFull));
    CHECK(g.commands.size() == 3u && !any_command(g.commands, "disallow_listener"));
    r = g.boot(false);
    CHECK(r.outcome == Outcome::Absent && g.commands.size() == 1u);
    // on again: installed and allowed anew
    r = g.boot(true);
    CHECK(r.outcome == Outcome::Installed && g.allowed.count(kFull));
}

// Android 13 and 14 (API 33, 34): the uninstall drops the helper's
// approval but keeps its user-set record (dumpsys notification's "Has user
// set" after an off on API 34): the next on allows it anew, as from
// Android 15 on; a user's turn-off while it is installed is still kept,
// also over a replacement that uninstalls
TEST(helper_off_and_on_again_on_android_13_and_14)
{
    using Outcome = HelperOutcome::Outcome;
    Guest g;
    g.keeps_user_set = true;
    auto r = g.boot(true);
    CHECK(r.outcome == Outcome::Installed && g.allowed.count(kFull));
    r = g.boot(false);
    CHECK(r.outcome == Outcome::Removed && !g.version && !g.allowed.count(kFull) && g.user_set.count(kFull));
    // on again: installed and allowed anew, not taken for a turn-off
    r = g.boot(true);
    CHECK(r.outcome == Outcome::Installed && g.allowed.count(kFull) && allows(g.commands));
    // the user turns it off in Android's Settings: kept so
    g.user_turns_off();
    r = g.boot(true);
    CHECK(r.outcome == Outcome::Revoked && !allows(g.commands));
    // replaced (another APK of ours' version: uninstalled first when its
    // signer differs): the turn-off kept
    g.other_signer = true;
    g.apk.clear();
    r = g.boot(true);
    CHECK(r.outcome == Outcome::Revoked && !allows(g.commands) && !g.allowed.count(kFull));
    // the app's off, then on: allowed anew (the user's new choice in the app)
    r = g.boot(false);
    CHECK(r.outcome == Outcome::Removed && g.user_set.count(kFull));
    r = g.boot(true);
    CHECK(r.outcome == Outcome::Installed && g.allowed.count(kFull));
}

TEST(helper_versions_and_signers)
{
    using Outcome = HelperOutcome::Outcome;
    {
        // an older version, allowed: updated, still allowed (no new grant)
        Guest g;
        g.version = 0;
        g.allowed = {kFull};
        g.user_set = {kFull};
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && r.detail == "0" && g.ours());
        CHECK(!allows(g.commands) && !any_command(g.commands, "pm uninstall"));
    }
    {
        // version 1 (no images), allowed: updated to this one, still allowed
        Guest g;
        g.version = 1;
        g.allowed = {kFull};
        g.user_set = {kFull};
        const auto r = g.boot(true);
        CHECK(kNotificationHelperVersion == 6u);
        CHECK(r.outcome == Outcome::Installed && r.detail == "1" && g.ours());
        CHECK(!allows(g.commands));
    }
    {
        // version 5 (no conversation's fields), allowed: updated, still allowed
        Guest g;
        g.version = 5;
        g.allowed = {kFull};
        g.user_set = {kFull};
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && r.detail == "5" && g.ours());
        CHECK(!allows(g.commands));
    }
    {
        // an older version turned off by the user: updated, kept off
        Guest g;
        g.version = 0;
        g.user_set = {kFull};
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Revoked && r.detail == "0" && g.ours());
        CHECK(!allows(g.commands));
    }
    {
        // another signer's older helper: uninstalled, installed anew, allowed
        Guest g;
        g.version = 0;
        g.other_signer = true;
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && !g.other_signer && g.ours() && g.allowed.count(kFull));
        CHECK(any_command(g.commands, "pm uninstall") && !g.allowed_foreign);
    }
    {
        // another signer's helper that the user turned off: the uninstall
        // drops Android's record, which disallow_listener makes again once
        // ours is installed: kept off, never allowed
        Guest g;
        g.version = 0;
        g.other_signer = true;
        g.user_set = {kFull};
        auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Revoked && r.detail == "0" && g.ours());
        CHECK(!g.allowed.count(kFull) && g.user_set.count(kFull) && !allows(g.commands));
        CHECK(g.index_of("pm uninstall") >= 0 && g.index_of("disallow_listener") > g.index_of("pm uninstall"));
        CHECK(g.index_of("disallow_listener") > static_cast<int>(g.commands.size()) - 3);
        // and so at the next boot
        r = g.boot(true);
        CHECK(r.outcome == Outcome::Revoked && g.commands.size() == 1u);
    }
    {
        // ... its disallow_listener lost: the caller's next try (keep_off) records it
        Guest g;
        g.version = 0;
        g.other_signer = true;
        g.user_set = {kFull};
        g.fail_disallow = 1;
        bool keep_off = false;
        auto r = g.boot(true, &keep_off);
        CHECK(r.outcome == Outcome::Failed && r.detail.find("keeping the user's turn-off") != std::string::npos);
        CHECK(keep_off && g.ours() && !g.allowed.count(kFull) && !g.user_set.count(kFull));
        r = g.boot(true, &keep_off);
        CHECK(r.outcome == Outcome::Revoked && !keep_off && !allows(g.commands) && g.user_set.count(kFull));
    }
    {
        // the same version with other bytes (any key may sign one, AOSP's
        // test key is public), not set: replaced in place, then allowed;
        // never allowed while it was not ours
        Guest g;
        g.version = kNotificationHelperVersion;
        g.apk = std::string(64, 'e');
        auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && g.ours() && g.allowed.count(kFull) && !g.allowed_foreign);
        CHECK(r.detail == std::to_string(kNotificationHelperVersion) + ", another APK");
        CHECK(!any_command(g.commands, "pm uninstall"));
        // the same with a grant: replaced, the grant kept by Android
        Guest h;
        h.version = kNotificationHelperVersion;
        h.apk = std::string(64, 'e');
        h.allowed = {kFull};
        h.user_set = {kFull};
        r = h.boot(true);
        CHECK(r.outcome == Outcome::Installed && h.ours() && !allows(h.commands));
    }
    {
        // the embedded APK with a split APK beside it (code of its own in
        // the helper's process): replaced by the full install
        Guest g;
        g.version = kNotificationHelperVersion;
        g.apk = std::string(notification_helper_apk_sha256());
        g.splits = 1;
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && g.ours() && g.splits == 0 && !g.allowed_foreign);
    }
    {
        // a newer versionCode (another runtime's, or anyone's), not set:
        // pm install refuses the downgrade; uninstalled, installed anew, allowed
        Guest g;
        g.version = kNotificationHelperVersion + 1;
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && r.version == kNotificationHelperVersion && g.ours());
        CHECK(r.detail == std::to_string(kNotificationHelperVersion + 1));
        CHECK(any_command(g.commands, "pm uninstall") && g.allowed.count(kFull) && !g.allowed_foreign);
    }
    {
        // a newer one allowed: replaced, allowed again (ours)
        Guest g;
        g.version = kNotificationHelperVersion + 1;
        g.allowed = {kFull};
        g.user_set = {kFull};
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && g.ours() && g.allowed.count(kFull) && !g.allowed_foreign);
    }
    {
        // a newer one the user turned off: replaced, kept off
        Guest g;
        g.version = kNotificationHelperVersion + 1;
        g.user_set = {kFull};
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Revoked && g.ours() && !g.allowed.count(kFull) && g.user_set.count(kFull));
        CHECK(!allows(g.commands));
    }
    {
        // an install that answers Success and leaves another APK: never allowed
        Guest g;
        g.install_other = true;
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Failed && r.detail.find("not the embedded APK") != std::string::npos);
        CHECK(!allows(g.commands) && !g.allowed.count(kFull));
    }
    {
        // its files cannot be hashed: nothing installed or allowed
        Guest g;
        g.version = kNotificationHelperVersion;
        g.apk = std::string(notification_helper_apk_sha256());
        g.unreadable = true;
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Failed && r.detail.find("Permission denied") != std::string::npos);
        CHECK(g.commands.size() == 1u && !g.allowed.count(kFull));
    }
    {
        // an image older than API 28
        Guest g;
        g.older_sdk = true;
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Skipped && r.detail.find("API 28") != std::string::npos);
    }
}

TEST(helper_failures_left_to_the_next_try)
{
    using Outcome = HelperOutcome::Outcome;
    {
        Guest g;
        g.fail_state = 1;
        auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Failed && r.detail.find("reading the guest's state") != std::string::npos);
        CHECK(g.commands.size() == 1u);
        r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed);
    }
    {
        // the install ran, its answer lost: the next try allows it
        Guest g;
        g.lose_install_answer = true;
        auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Failed && r.detail.find("installing it") != std::string::npos);
        r = g.boot(true);
        CHECK(r.outcome == Outcome::Allowed && g.allowed.count(kFull));
    }
    {
        Guest g;
        g.fail_allow = true;
        auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Failed && r.detail.find("allowing it gave 'Error occurred.") != std::string::npos);
        g.fail_allow = false;
        r = g.boot(true);
        CHECK(r.outcome == Outcome::Allowed);
    }
    {
        Guest g;
        g.no_dump = true;
        const auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Failed && r.detail.find("no listeners' lines") != std::string::npos);
        CHECK(g.commands.size() == 1u);
    }
    {
        // off whose uninstall fails: the access left as it was (no user-set
        // turn-off behind), so a later on keeps it allowed; the next off removes it
        Guest g;
        CHECK(g.boot(true).outcome == Outcome::Installed);
        g.fail_uninstall = 3;
        for (int i = 0; i < 3; i++) {
            const auto r = g.boot(false);
            CHECK(r.outcome == Outcome::Failed &&
                  r.detail == "uninstalling it gave 'Failure [DELETE_FAILED_INTERNAL_ERROR]'");
        }
        CHECK(g.version && g.allowed.count(kFull) && !any_command(g.commands, "disallow_listener"));
        auto r = g.boot(true);
        CHECK(r.outcome == Outcome::Kept);
        r = g.boot(false);
        CHECK(r.outcome == Outcome::Removed && !g.version && !g.user_set.count(kFull));
        r = g.boot(true);
        CHECK(r.outcome == Outcome::Installed && g.allowed.count(kFull));
    }
    {
        // off whose uninstall answers Success and keeps the package: told, access untouched
        Guest g;
        CHECK(g.boot(true).outcome == Outcome::Installed);
        g.uninstall_keeps = true;
        const auto r = g.boot(false);
        CHECK(r.outcome == Outcome::Failed && r.detail == "the uninstall left it installed");
        CHECK(g.version && g.allowed.count(kFull));
    }
}

// ---- the worker ----

TEST(worker_on_delivers_and_taps)
{
    WorkerRig rig;
    GuestNotifications w(rig.options(), NotificationMode::on);
    // nothing before the boot completed
    std::this_thread::sleep_for(ms(50));
    CHECK(rig.commands().empty());
    CHECK(!w.open("-1|android|19|null|1000"));
    w.ready();
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    CHECK(w.link() == HelperLink::connected);
    {
        std::lock_guard lock(rig.mu);
        REQUIRE(rig.got.size() >= 4u);
        // connecting, the history, synced, connected
        CHECK(rig.got[0].kind == HostNotification::Kind::State &&
              rig.got[0].state == static_cast<int32_t>(HelperLink::connecting));
        CHECK(rig.got[1].kind == HostNotification::Kind::Posted && rig.got[1].key == "-1|android|19|null|1000" &&
              rig.got[1].app == "Android System" && rig.got[1].title == "qwerty2 configured" &&
              rig.got[1].flags == (kFlagSilent | kFlagHistory) && rig.got[1].post_time_ms == 1795663502615LL);
        CHECK(rig.got[2].kind == HostNotification::Kind::Synced && rig.got[2].count == 1);
        CHECK(rig.got[3].kind == HostNotification::Kind::State &&
              rig.got[3].state == static_cast<int32_t>(HelperLink::connected));
        CHECK(rig.guest.allowed.count(kFull));
    }
    // a post and a removal
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.to_host.push_back(
            encode_frame({"posted", "0|com.android.shell|2020|ann@example.org|2000", "com.android.shell", "Shell", "Title", "Hi",
                          "1795663562562", "0"}));
        rig.helper.to_host.push_back(encode_frame({"removed", "0|com.android.shell|2020|ann@example.org|2000", "18"}));
    }
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::count(g, HostNotification::Kind::Removed) == 1; }));
    {
        std::lock_guard lock(rig.mu);
        const auto& p = rig.got[rig.got.size() - 2];
        CHECK(p.kind == HostNotification::Kind::Posted && p.package == "com.android.shell" && p.text == "Hi");
        CHECK(rig.got.back().reason == 18);
    }
    // a tap: open, ready, am start with the ticket, opened
    CHECK(w.open("-1|android|19|null|1000"));
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::count(g, HostNotification::Kind::Opened) == 1; }));
    {
        std::lock_guard lock(rig.mu);
        CHECK(rig.got.back().key == "-1|android|19|null|1000" && rig.got.back().detail == "sent");
        REQUIRE(rig.starts.size() == 1u);
        std::lock_guard hl(rig.helper.mu);
        CHECK(rig.starts[0] == helper_open_command(rig.helper.tickets["-1|android|19|null|1000"]));
        CHECK(rig.helper.tickets["-1|android|19|null|1000"].size() >= 16u);
    }
    // a tap that gets no answer: "no answer" after the open timeout
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.answer_opens = false;
    }
    CHECK(w.open("0|com.android.shell|2020|ann@example.org|2000"));
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::count(g, HostNotification::Kind::Opened) == 2; }));
    {
        std::lock_guard lock(rig.mu);
        CHECK(rig.got.back().detail == "no answer");
    }
    CHECK(!w.open(""));
    const auto t0 = Clock::now();
    w.stop();
    CHECK(Clock::now() - t0 < ms(1000));
    CHECK(w.counts().opens == 2);
    // the taps' log lines name the package and the key's hash, never the key (its tag)
    std::lock_guard lock(rig.mu);
    CHECK(std::none_of(rig.logs.begin(), rig.logs.end(), [](const std::string& l) {
        return l.find("ann@example.org") != std::string::npos || l.find("|android|") != std::string::npos;
    }));
    CHECK(std::count(rig.logs.begin(), rig.logs.end(),
                     "android: notifications: open " + notification_key_label("-1|android|19|null|1000") + ": sent") ==
          1);
    CHECK(std::count(rig.logs.begin(), rig.logs.end(),
                     "android: notifications: open " +
                         notification_key_label("0|com.android.shell|2020|ann@example.org|2000") + ": no answer") == 1);
}

TEST(worker_tells_a_turn_off_in_settings)
{
    WorkerRig rig;
    GuestNotifications w(rig.options(), NotificationMode::on);
    w.ready();
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    // the user turns it off: Android unbinds the listener, its channel ends
    {
        std::lock_guard lock(rig.mu);
        rig.guest.user_turns_off();
        rig.guest.commands.clear();
    }
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.close = true;
    }
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::revoked); }));
    CHECK(!w.open("k"));
    std::this_thread::sleep_for(ms(300));
    CHECK(!allows(rig.commands()));
    // turned on again in Settings: the channel comes back by itself
    {
        std::lock_guard lock(rig.mu);
        rig.guest.allowed.insert(kFull);
    }
    REQUIRE(rig.wait([](const auto& g) {
        return !g.empty() && g.back().kind == HostNotification::Kind::State &&
               g.back().state == static_cast<int32_t>(HelperLink::connected);
    }));
    w.stop();
}

TEST(worker_replaces_a_helper_changed_in_the_guest)
{
    WorkerRig rig;
    GuestNotifications w(rig.options(), NotificationMode::on);
    w.ready();
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    // an update of the package in the guest (same key, other bytes): Android
    // keeps its grant and ends the helper's process, so the channel ends
    {
        std::lock_guard lock(rig.mu);
        rig.guest.apk = std::string(64, 'e');
        rig.guest.commands.clear();
        rig.got.clear();
    }
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.close = true;
    }
    // the next state read finds another APK: replaced before the next connection
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    {
        std::lock_guard lock(rig.mu);
        CHECK(rig.guest.ours() && !rig.guest.allowed_foreign);
        CHECK(any_command(rig.guest.commands, "pm install -r"));
        CHECK(std::count(rig.logs.begin(), rig.logs.end(),
                         "android: notifications: the guest's helper is no longer the runtime's APK: the mode applied "
                         "again") == 1);
    }
    w.stop();
}

TEST(worker_off_removes_at_once)
{
    WorkerRig rig;
    GuestNotifications w(rig.options(), NotificationMode::on);
    w.ready();
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    w.set(NotificationMode::off);
    REQUIRE(rig.wait([](const auto& g) {
        return !g.empty() && g.back().kind == HostNotification::Kind::State &&
               g.back().state == static_cast<int32_t>(HelperLink::off);
    }));
    CHECK(w.idle_within(ms(2000)));
    {
        std::lock_guard lock(rig.mu);
        CHECK(!rig.guest.version && !rig.guest.allowed.count(kFull) && !rig.guest.user_set.count(kFull));
    }
    CHECK(!w.open("k"));
    // on again: installed, allowed, connected
    w.set(NotificationMode::on);
    REQUIRE(rig.wait([](const auto& g) {
        return !g.empty() && g.back().kind == HostNotification::Kind::State &&
               g.back().state == static_cast<int32_t>(HelperLink::connected);
    }));
    w.stop();
}

TEST(worker_untouched_and_unavailable)
{
    {
        WorkerRig rig;
        GuestNotifications w(rig.options(), NotificationMode::untouched);
        w.ready();
        CHECK(w.idle_within(ms(2000)));
        CHECK(rig.commands().empty());
        std::lock_guard lock(rig.mu);
        CHECK(rig.got.empty());
    }
    {
        // the reads fail each try: unavailable, nothing more
        WorkerRig rig;
        rig.guest.fail_state = 100;
        GuestNotifications w(rig.options(), NotificationMode::on);
        w.ready();
        REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::unavailable); }));
        CHECK(w.idle_within(ms(2000)));
        CHECK(rig.commands().size() == 2u);  // two tries
    }
    {
        // a helper of another protocol is not read
        WorkerRig rig;
        rig.helper.protocol = "2";
        GuestNotifications w(rig.options(), NotificationMode::on);
        w.ready();
        REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::unavailable); }));
        std::this_thread::sleep_for(ms(200));
        std::lock_guard lock(rig.mu);
        CHECK(WorkerRig::count(rig.got, HostNotification::Kind::Posted) == 0);
        CHECK(rig.helper.connects == 1);
    }
}

TEST(worker_stop_while_connected)
{
    WorkerRig rig;
    GuestNotifications w(rig.options(), NotificationMode::on);
    w.ready();
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    const auto t0 = Clock::now();
    w.stop();
    CHECK(Clock::now() - t0 < ms(1000));
    const size_t n = [&] {
        std::lock_guard lock(rig.mu);
        return rig.got.size();
    }();
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.to_host.push_back(encode_frame({"removed", "k", "1"}));
    }
    std::this_thread::sleep_for(ms(100));
    std::lock_guard lock(rig.mu);
    CHECK(rig.got.size() == n);
}

TEST(worker_posts_with_their_images)
{
    WorkerRig rig;
    GuestNotifications w(rig.options(), NotificationMode::on);
    w.ready();
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    const std::string a = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    const std::string png = png_head(144, 144, 3000), jpeg = jpeg_head(480, 270);
    auto post = [](const std::string& key, const std::string& id, const std::string& kind) {
        return encode_frame({"posted", key, "com.example.chat", "Chat", "Ann", "Hi", "1795663562562", "0", id, kind});
    };
    auto posts = [](const std::vector<HostNotification>& g) {
        std::vector<HostNotification> out;
        for (const auto& n : g) {
            if (n.kind == HostNotification::Kind::Posted && n.package == "com.example.chat") out.push_back(n);
        }
        return out;
    };
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.to_host.push_back(encode_frame({"image", a, png}));
        rig.helper.to_host.push_back(post("k1", a, "large"));
        rig.helper.to_host.push_back(post("k2", a, "large"));  // named alone: the cache has it
        rig.helper.to_host.push_back(encode_frame({"image", b, jpeg}));
        rig.helper.to_host.push_back(post("k3", b, "picture"));
        rig.helper.to_host.push_back(post("k4", "cccccccccccccccccccccccccccccccc", "app"));  // never sent
        rig.helper.to_host.push_back(post("k5", "cccccccccccccccccccccccccccccccc", "app"));
        rig.helper.to_host.push_back(post("k6", "", ""));
    }
    REQUIRE(rig.wait([&](const auto& g) { return posts(g).size() == 6; }));
    {
        std::lock_guard lock(rig.mu);
        const auto p = posts(rig.got);
        CHECK(p[0].image == png && p[0].image_id == a && p[0].image_kind == ImageKind::large);
        CHECK(p[1].image == png && p[1].image_id == a);
        CHECK(p[2].image == jpeg && p[2].image_kind == ImageKind::picture);
        CHECK(p[3].image.empty() && p[3].image_id.empty() && p[3].image_kind == ImageKind::none);
        CHECK(p[4].image.empty() && p[5].image.empty());
        CHECK(std::count_if(rig.logs.begin(), rig.logs.end(), [](const std::string& l) {
                  return l.find("image cccccccccccccccccccccccccccccccc of a post not received") != std::string::npos;
              }) == 1);
    }
    {
        std::lock_guard lock(rig.mu);
        CHECK(std::count(rig.logs.begin(), rig.logs.end(),
                         "android: notifications: image " + a + ": PNG 144x144, " + std::to_string(png.size()) +
                             " bytes") == 1);
        CHECK(std::count(rig.logs.begin(), rig.logs.end(),
                         "android: notifications: image " + b + ": JPEG 480x270, " + std::to_string(jpeg.size()) +
                             " bytes") == 1);
    }
    auto c = w.counts();
    CHECK(c.images == 2 && c.imaged == 3 && c.unresolved == 2);
    // a new connection: its cache is empty, the helper sends its images again
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.close = true;
    }
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::count(g, HostNotification::Kind::Synced) == 2; }));
    {
        std::lock_guard lock(rig.helper.mu);
        rig.helper.to_host.push_back(post("k7", a, "large"));
    }
    REQUIRE(rig.wait([&](const auto& g) { return posts(g).size() == 7; }));
    {
        std::lock_guard lock(rig.mu);
        CHECK(posts(rig.got).back().image.empty());
    }
    w.stop();
}

TEST(worker_posts_a_conversation_with_its_avatar)
{
    WorkerRig rig;
    GuestNotifications w(rig.options(), NotificationMode::on);
    w.ready();
    REQUIRE(rig.wait([](const auto& g) { return WorkerRig::has_state(g, HelperLink::connected); }));
    const std::string a = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
                      g = "dddddddddddddddddddddddddddddddd";
    const std::string avatar = png_head(96, 96, 500), large = png_head(144, 144, 700),
                      group = png_head(100, 100, 600);
    auto posts = [](const std::vector<HostNotification>& got) {
        std::vector<HostNotification> out;
        for (const auto& n : got) {
            if (n.kind == HostNotification::Kind::Posted && n.package == "com.example.chat") out.push_back(n);
        }
        return out;
    };
    {
        std::lock_guard lock(rig.helper.mu);
        // one-to-one: the large icon the image, the sender's picture the avatar
        rig.helper.to_host.push_back(encode_frame({"image", b, large}));
        rig.helper.to_host.push_back(encode_frame({"image", a, avatar}));
        rig.helper.to_host.push_back(encode_frame({"posted", "k1", "com.example.chat", "Chat", "Ann", "Hi",
                                                   "1795663562562", "0", b, "large", "Ann", a, "", "0", "", "c-1",
                                                   ""}));
        // a group: its icon, the avatar named again (the cache has it)
        rig.helper.to_host.push_back(encode_frame({"image", g, group}));
        rig.helper.to_host.push_back(encode_frame({"posted", "k2", "com.example.chat", "Chat", "Team: Bob", "Yo",
                                                   "1795663562563", "0", a, "sender", "Bob", a, "Team", "1", g, "",
                                                   "Cara\nDan"}));
        // an avatar never sent: the post without it
        rig.helper.to_host.push_back(encode_frame({"posted", "k3", "com.example.chat", "Chat", "Eve", "Hey",
                                                   "1795663562564", "0", "", "", "Eve",
                                                   "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee", "", "0", "", "", ""}));
    }
    REQUIRE(rig.wait([&](const auto& got) { return posts(got).size() == 3; }));
    {
        std::lock_guard lock(rig.mu);
        const auto p = posts(rig.got);
        CHECK(p[0].image == large && p[0].image_kind == ImageKind::large && p[0].sender == "Ann" &&
              p[0].avatar == avatar && p[0].avatar_id == a && !p[0].group && p[0].group_icon.empty() &&
              p[0].conversation_id == "c-1" && p[0].participants.empty());
        CHECK(p[1].image == avatar && p[1].avatar == avatar && p[1].group && p[1].conversation == "Team" &&
              p[1].group_icon == group && p[1].group_icon_id == g && p[1].participants == "Cara\nDan");
        CHECK(p[2].sender == "Eve" && p[2].avatar.empty() && p[2].avatar_id.empty());
        CHECK(std::count_if(rig.logs.begin(), rig.logs.end(), [](const std::string& l) {
                  return l.find("image eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee of a post not received") != std::string::npos;
              }) == 1);
        // no name in the log
        CHECK(std::none_of(rig.logs.begin(), rig.logs.end(), [](const std::string& l) {
            return l.find("Ann") != std::string::npos || l.find("Cara") != std::string::npos;
        }));
    }
    const auto c = w.counts();
    CHECK(c.images == 3 && c.avatars == 2 && c.unresolved == 1);
    w.stop();
}

// ---- the adb service stream ----

TEST(service_session_messages)
{
    adb::ServiceSession s("localabstract:virtualandroidnext.notifications");
    auto out = s.start();
    REQUIRE(out.size() == 1u && out[0].command == adb::kCnxn);
    // a write before the stream opened is held
    CHECK(s.write("abc").empty());
    out = s.on_message({adb::kCnxn, adb::kVersion, 4, "device::\0"});
    // a name longer than the device's payload
    CHECK(s.failed() && s.error().find("longer than") != std::string::npos);
    adb::ServiceSession t("localabstract:virtualandroidnext.notifications");
    t.start();
    CHECK(t.write(std::string(10, 'x')).empty());
    out = t.on_message({adb::kCnxn, adb::kVersion, 64, "device::\0"});
    REQUIRE(out.size() == 1u && out[0].command == adb::kOpen);
    CHECK(out[0].data == std::string("localabstract:virtualandroidnext.notifications\0", 47));
    // open: the held bytes go, one WRTE
    out = t.on_message({adb::kOkay, 9, 1, {}});
    CHECK(t.opened());
    REQUIRE(out.size() == 1u && out[0].command == adb::kWrte && out[0].arg0 == 1 && out[0].arg1 == 9);
    CHECK(out[0].data == std::string(10, 'x'));
    // the next waits for the device's OKAY, then cut at its payload
    CHECK(t.write(std::string(100, 'y')).empty());
    CHECK(t.unsent() == 110u);
    out = t.on_message({adb::kOkay, 9, 1, {}});
    REQUIRE(out.size() == 1u && out[0].data == std::string(64, 'y'));
    out = t.on_message({adb::kOkay, 9, 1, {}});
    REQUIRE(out.size() == 1u && out[0].data == std::string(36, 'y'));
    out = t.on_message({adb::kOkay, 9, 1, {}});
    CHECK(out.empty() && t.unsent() == 0u);
    // the device writes: taken, acknowledged
    out = t.on_message({adb::kWrte, 9, 1, "hello"});
    REQUIRE(out.size() == 1u && out[0].command == adb::kOkay);
    CHECK(t.take_output() == "hello");
    // the device closes
    out = t.on_message({adb::kClse, 9, 1, {}});
    CHECK(t.done() && out.size() == 1u && out[0].command == adb::kClse);
    // nothing listens: refused before it opened
    adb::ServiceSession u("localabstract:none");
    u.start();
    u.on_message({adb::kCnxn, adb::kVersion, 4096, "device::\0"});
    u.on_message({adb::kClse, 0, 1, {}});
    CHECK(u.failed() && u.error() == "the guest's adbd refused the stream");
}

namespace {

struct Rig {
    van_test::FakeGuest guest{16 << 20};
    van::devices::IrqController irqs;
    dv::VirtioVsock vsock;
    dv::VirtioMmioTransport transport{guest.memory, van::devices::IrqLine(&irqs, 96), &vsock};
    GuestVsock g{transport, guest};
};

// adbd with the helper's socket behind it, for one connection: hello at
// the open, an echo of each frame the host writes as "ready <key>", and a
// close once it echoed `closes_after` of them; refuse: nothing listens
struct FakeAdbd {
    bool refuse = false;
    unsigned closes_after = 1;
    std::string service;
    uint32_t host_port = 0;
    adb::Reader reader;
    FrameReader frames;
    unsigned echoed = 0;
    bool closed = false;

    void send(GuestVsock& g, const adb::Message& m) { g.send_rw(vs::kAdbGuestPort, host_port, adb::encode(m)); }

    void step(GuestVsock& g)
    {
        VsockPacket p;
        if (!host_port && g.take(vs::kOpRequest, p)) {
            host_port = p.h.src_port;
            g.send(g.to_host(vs::kAdbGuestPort, host_port, vs::kOpResponse));
        }
        if (!host_port) return;
        const std::string bytes = g.take_data(host_port, vs::kAdbGuestPort);
        reader.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        adb::Message m;
        while (reader.next(m)) {
            if (m.command == adb::kCnxn) {
                send(g, {adb::kCnxn, adb::kVersion, 4096, std::string("device::\0", 9)});
            } else if (m.command == adb::kOpen) {
                service = m.data;
                if (refuse) {
                    send(g, {adb::kClse, 0, m.arg0, {}});
                    continue;
                }
                send(g, {adb::kOkay, 7, m.arg0, {}});
                send(g, {adb::kWrte, 7, m.arg0, encode_frame({"hello", "1", "1"})});
            } else if (m.command == adb::kWrte && m.arg1 == 7) {
                send(g, {adb::kOkay, 7, m.arg0, {}});
                frames.feed(m.data);
                std::vector<std::string> f;
                while (frames.next(f)) {
                    send(g, {adb::kWrte, 7, m.arg0, encode_frame({"ready", f.size() > 1 ? f[1] : ""})});
                    if (++echoed >= closes_after && !closed) {
                        closed = true;
                        send(g, {adb::kClse, 7, m.arg0, {}});
                    }
                }
            }
        }
    }
};

}  // namespace

TEST(service_stream_over_the_guest_vsock)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    {
        FakeAdbd adbd;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        bool ok = false;
        std::string why;
        std::vector<std::vector<std::string>> got;
        bool opened = false;
        std::thread t([&] {
            FrameReader r;
            bool sent = false;
            ServiceStream s;
            s.open_timeout = ms(5000);
            s.idle_slice = ms(20);
            s.on_open = [&] { opened = true; };
            s.on_output = [&](std::string_view piece) {
                r.feed(piece);
                for (auto& f : read_all(r)) got.push_back(f);
            };
            s.input = [&]() -> std::string {
                if (sent || got.empty()) return {};
                sent = true;
                return encode_frame({"open", "0|p|1|null|10100", "0123456789abcdef"});
            };
            ok = guest_service_stream(rig.vsock, vs::kAdbGuestPort, "localabstract:virtualandroidnext.notifications",
                                      s, cancel, &why);
            done.store(true);
        });
        const auto limit = Clock::now() + ms(8000);
        while (!done.load() && Clock::now() < limit) {
            adbd.step(rig.g);
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        t.join();
        CHECK(ok);
        if (!ok) std::fprintf(stderr, "guest_service_stream: %s\n", why.c_str());
        CHECK(opened);
        CHECK(adbd.service == std::string("localabstract:virtualandroidnext.notifications\0", 47));
        REQUIRE(got.size() == 2u);
        CHECK(got[0] == (std::vector<std::string>{"hello", "1", "1"}));
        CHECK(got[1] == (std::vector<std::string>{"ready", "0|p|1|null|10100"}));
    }
    {
        // nothing listens: refused at once
        FakeAdbd adbd;
        adbd.refuse = true;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        bool ok = true;
        std::string why;
        const auto t0 = Clock::now();
        std::thread t([&] {
            ServiceStream s;
            s.open_timeout = ms(5000);
            ok = guest_service_stream(rig.vsock, vs::kAdbGuestPort, "localabstract:virtualandroidnext.notifications",
                                      s, cancel, &why);
            done.store(true);
        });
        while (!done.load() && Clock::now() - t0 < ms(8000)) {
            adbd.step(rig.g);
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        t.join();
        CHECK(!ok && why == "the guest's adbd refused the stream" && Clock::now() - t0 < ms(3000));
    }
    {
        // open and idle: a cancel ends it within its slice
        FakeAdbd adbd;
        adbd.closes_after = 100;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        bool ok = true;
        std::string why;
        std::thread t([&] {
            ServiceStream s;
            s.idle_slice = ms(100);
            s.on_output = [](std::string_view) {};
            ok = guest_service_stream(rig.vsock, vs::kAdbGuestPort, "localabstract:virtualandroidnext.notifications",
                                      s, cancel, &why);
            done.store(true);
        });
        const auto t0 = Clock::now();
        Clock::time_point cancelled_at{};
        while (!done.load() && Clock::now() - t0 < ms(8000)) {
            adbd.step(rig.g);
            if (cancelled_at == Clock::time_point{} && Clock::now() - t0 > ms(400)) {
                cancel.store(true);
                cancelled_at = Clock::now();
            }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        t.join();
        CHECK(!ok && why == "cancelled");
        CHECK(Clock::now() - cancelled_at < ms(600));
    }
}
