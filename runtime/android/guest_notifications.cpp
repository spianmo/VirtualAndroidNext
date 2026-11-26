// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's notifications to the host (guest_notifications.h).
#include "guest_notifications.h"

#include <algorithm>
#include <cstring>
#include <random>
#include <set>
#include <tuple>
#include <utility>

namespace van::runtime::android {

namespace {

#include "helpers/notification_helper_apk.inc"

using Clock = std::chrono::steady_clock;

// The output's lines without their line endings
std::vector<std::string> lines_of(const std::string& s)
{
    std::vector<std::string> out;
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('\n', at);
        if (end == std::string::npos) end = s.size();
        std::string line = s.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(std::move(line));
        at = end + 1;
    }
    return out;
}

// The output's sections, each ended by a line "~" (the last by the end)
std::vector<std::vector<std::string>> sections_of(const std::string& s)
{
    std::vector<std::vector<std::string>> out(1);
    for (auto& line : lines_of(s)) {
        if (line == "~") {
            out.emplace_back();
        } else {
            out.back().push_back(std::move(line));
        }
    }
    return out;
}

std::string first_line(const std::vector<std::string>& lines)
{
    for (const auto& line : lines) {
        if (!line.empty()) return line.substr(0, 160);
    }
    return {};
}

std::string first_line(const std::string& s) { return first_line(lines_of(s)); }

bool has_line(const std::vector<std::string>& lines, std::string_view want)
{
    return std::any_of(lines.begin(), lines.end(), [want](const std::string& l) { return l == want; });
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// A decimal number of at most digits digits (with a leading '-' where
// negative is allowed)
template <typename T>
bool number(std::string_view s, T& out, bool negative = false, size_t digits = 18)
{
    bool neg = false;
    if (negative && !s.empty() && s[0] == '-') {
        neg = true;
        s.remove_prefix(1);
    }
    if (s.empty() || s.size() > digits) return false;
    long long v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    out = static_cast<T>(neg ? -v : v);
    return true;
}

// UTF-8 bytes cut to at most max at a character's start
std::string_view cut_utf8(std::string_view s, size_t max)
{
    if (s.size() <= max) return s;
    size_t end = max;
    while (end > 0 && (static_cast<uint8_t>(s[end]) & 0xc0) == 0x80) end--;
    return s.substr(0, end);
}

void put_be32(std::string& s, uint32_t v)
{
    for (int i = 3; i >= 0; i--) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

uint32_t get_be32(const std::string& s, size_t at)
{
    uint32_t v = 0;
    for (size_t i = 0; i < 4; i++) v = (v << 8) | static_cast<uint8_t>(s[at + i]);
    return v;
}

// A component in the dump: the full form, or the short one Settings may keep
bool is_listener(std::string_view c)
{
    c = trim(c);
    return c == kNotificationListenerFull || c == kNotificationListener;
}

bool hex_id(const std::string& t)
{
    return t.size() >= 16 && t.size() <= 64 &&
           std::all_of(t.begin(), t.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

uint32_t be(std::string_view s, size_t at, size_t n)
{
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) v = (v << 8) | static_cast<uint8_t>(s[at + i]);
    return v;
}

bool hex_ticket(const std::string& t)
{
    return t.size() >= 16 && t.size() <= 64 &&
           std::all_of(t.begin(), t.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string random_ticket()
{
    std::random_device rd;
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 4; i++) {
        uint32_t v = rd();
        for (int j = 0; j < 8; j++) {
            out.push_back(hex[v & 15]);
            v >>= 4;
        }
    }
    return out;
}

}  // namespace

std::string_view notification_helper_apk_base64()
{
    return {kNotificationHelperApkBase64, sizeof(kNotificationHelperApkBase64) - 1};
}

size_t notification_helper_apk_size() { return kNotificationHelperApkSize; }

std::string_view notification_helper_apk_sha256()
{
    return {kNotificationHelperApkSha256, sizeof(kNotificationHelperApkSha256) - 1};
}

std::string notification_key_label(std::string_view key)
{
    uint32_t h = 0x811c9dc5u;
    for (char c : key) {
        h ^= static_cast<uint8_t>(c);
        h *= 0x01000193u;
    }
    static const char* hex = "0123456789abcdef";
    std::string id;
    for (int i = 7; i >= 0; i--) id.push_back(hex[(h >> (4 * i)) & 15]);
    std::string_view package;
    const size_t a = key.find('|');
    if (a != std::string_view::npos) {
        const size_t b = key.find('|', a + 1);
        if (b != std::string_view::npos) package = key.substr(a + 1, b - a - 1);
    }
    if (package.empty()) package = "?";
    return std::string(cut_utf8(package, 160)) + " #" + id;
}

// ---- images ----

std::optional<ImageKind> image_kind_from(std::string_view name)
{
    if (name == "large") return ImageKind::large;
    if (name == "sender") return ImageKind::sender;
    if (name == "app") return ImageKind::app;
    if (name == "picture") return ImageKind::picture;
    return std::nullopt;
}

std::optional<ImageInfo> image_info(std::string_view b)
{
    ImageInfo info;
    auto sides = [&info](uint32_t w, uint32_t h) -> std::optional<ImageInfo> {
        if (w == 0 || h == 0 || w > 4096 || h > 4096) return std::nullopt;
        info.width = w;
        info.height = h;
        return info;
    };
    static constexpr char kPng[] = "\x89PNG\r\n\x1a\n";
    if (b.size() >= 33 && b.substr(0, 8) == std::string_view(kPng, 8)) {
        // the first chunk is IHDR: its length (13), its name, width, height
        if (be(b, 8, 4) != 13 || b.substr(12, 4) != "IHDR") return std::nullopt;
        info.format = ImageInfo::Format::png;
        return sides(be(b, 16, 4), be(b, 20, 4));
    }
    if (b.size() >= 4 && static_cast<uint8_t>(b[0]) == 0xff && static_cast<uint8_t>(b[1]) == 0xd8) {
        // the segments up to the first frame header (SOF0..SOF15 but DHT,
        // JPG and DAC): its precision, height and width
        info.format = ImageInfo::Format::jpeg;
        size_t at = 2;
        while (at + 4 <= b.size()) {
            if (static_cast<uint8_t>(b[at]) != 0xff) return std::nullopt;
            const uint8_t marker = static_cast<uint8_t>(b[at + 1]);
            if (marker == 0xff) {
                at++;  // a fill byte
                continue;
            }
            if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
                at += 2;  // no length
                continue;
            }
            if (marker == 0xd9 || marker == 0xda) return std::nullopt;  // the end, or the scan: no frame header
            const uint32_t len = be(b, at + 2, 2);
            if (len < 2 || at + 2 + len > b.size()) return std::nullopt;
            if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc) {
                if (len < 7) return std::nullopt;
                return sides(be(b, at + 7, 2), be(b, at + 5, 2));
            }
            at += 2 + len;
        }
    }
    return std::nullopt;
}

void ImageCache::touch(const std::string& id)
{
    const auto it = std::find(order_.begin(), order_.end(), id);
    if (it != order_.end()) order_.erase(it);
    order_.push_back(id);
}

void ImageCache::put(const std::string& id, std::string bytes)
{
    bytes_[id] = std::move(bytes);
    touch(id);
    while (order_.size() > max_) {
        bytes_.erase(order_.front());
        order_.pop_front();
    }
}

const std::string* ImageCache::get(const std::string& id)
{
    const auto it = bytes_.find(id);
    if (it == bytes_.end()) return nullptr;
    touch(id);
    return &it->second;
}

// ---- frames ----

std::string encode_frame(const std::vector<std::string>& fields)
{
    std::string body;
    for (const auto& f : fields) {
        const std::string_view v = cut_utf8(f, kMaxField);
        body.push_back(static_cast<char>((v.size() >> 8) & 0xff));
        body.push_back(static_cast<char>(v.size() & 0xff));
        body.append(v);
    }
    if (body.empty() || body.size() > kMaxFrame) return {};
    std::string out;
    put_be32(out, static_cast<uint32_t>(body.size()));
    return out + body;
}

void FrameReader::feed(std::string_view bytes)
{
    if (at_ > 0 && at_ == buf_.size()) {
        buf_.clear();
        at_ = 0;
    } else if (at_ > 1 << 20) {
        buf_.erase(0, at_);
        at_ = 0;
    }
    buf_.append(bytes);
}

bool FrameReader::next(std::vector<std::string>& fields)
{
    if (bad() || buf_.size() - at_ < 4) return false;
    const uint32_t n = get_be32(buf_, at_);
    if (n == 0 || n > kMaxFrame) {
        error_ = "a frame of " + std::to_string(n) + " bytes";
        return false;
    }
    if (buf_.size() - at_ < 4 + size_t{n}) return false;
    std::vector<std::string> out;
    size_t at = at_ + 4;
    const size_t end = at + n;
    while (at < end) {
        if (end - at < 2) {
            error_ = "a field's length past its frame";
            return false;
        }
        const size_t len = (size_t{static_cast<uint8_t>(buf_[at])} << 8) | static_cast<uint8_t>(buf_[at + 1]);
        at += 2;
        if (len > end - at) {
            error_ = "a field past its frame";
            return false;
        }
        out.emplace_back(buf_, at, len);
        at += len;
    }
    at_ = end;
    fields = std::move(out);
    return true;
}

std::optional<HelperMessage> parse_helper_message(const std::vector<std::string>& f, std::string* why)
{
    auto fail = [why](const std::string& w) -> std::optional<HelperMessage> {
        if (why) *why = w;
        return std::nullopt;
    };
    if (f.empty()) return fail("an empty frame");
    using Kind = HelperMessage::Kind;
    HelperMessage m;
    const std::string& t = f[0];
    auto need = [&](size_t n) { return f.size() >= n; };
    if (t == "hello") {
        if (!need(3) || !number(f[2], m.version, false, 9)) return fail("hello without its protocol and version");
        m.kind = Kind::Hello;
        m.protocol = f[1];
        return m;
    }
    if (t == "posted") {
        if (!need(8)) return fail("posted with " + std::to_string(f.size()) + " fields");
        m.kind = Kind::Posted;
        m.key = f[1];
        m.package = f[2];
        m.app = f[3];
        m.title = f[4];
        m.text = f[5];
        if (!number(f[6], m.post_time_ms, true) || !number(f[7], m.flags, false, 9)) {
            return fail("posted with a post time or flags that are no numbers");
        }
        if (need(10) && hex_id(f[8])) {
            if (const auto kind = image_kind_from(f[9])) {
                m.image_id = f[8];
                m.image_kind = *kind;
            }
        }
        // a conversation's (helper version 6 on): all seven fields, or none
        if (need(17) && (f[13] == "0" || f[13] == "1")) {
            m.sender = f[10];
            if (hex_id(f[11])) m.avatar_id = f[11];
            m.conversation = f[12];
            m.group = f[13] == "1";
            if (hex_id(f[14])) m.group_icon_id = f[14];
            m.conversation_id = f[15];
            size_t at = 0;
            while (at <= f[16].size() && m.participants.size() < kMaxParticipants) {
                size_t end = f[16].find('\n', at);
                if (end == std::string::npos) end = f[16].size();
                if (end > at) m.participants.push_back(f[16].substr(at, end - at));
                at = end + 1;
            }
        }
    } else if (t == "removed") {
        if (!need(3) || !number(f[2], m.reason, true, 9)) return fail("removed without its reason");
        m.kind = Kind::Removed;
        m.key = f[1];
    } else if (t == "synced") {
        if (!need(2) || !number(f[1], m.count, false, 9)) return fail("synced without its count");
        m.kind = Kind::Synced;
        return m;
    } else if (t == "ready") {
        if (!need(2)) return fail("ready without its key");
        m.kind = Kind::Ready;
        m.key = f[1];
    } else if (t == "image") {
        if (!need(3) || !hex_id(f[1])) return fail("image without its id");
        if (f[2].empty() || f[2].size() > kMaxImage || !image_info(f[2])) {
            return fail("image " + f[1].substr(0, 32) + " of " + std::to_string(f[2].size()) +
                        " bytes is no PNG or JPEG");
        }
        m.kind = Kind::Image;
        m.image_id = f[1];
        m.data = f[2];
        return m;
    } else if (t == "opened") {
        if (!need(3)) return fail("opened without its result");
        m.kind = Kind::Opened;
        m.key = f[1];
        m.result = f[2];
    } else {
        return fail("an unknown message '" + t.substr(0, 32) + "'");
    }
    if (m.key.empty()) return fail(t + " without a key");
    return m;
}

// ---- the helper in the guest ----

std::string helper_state_command()
{
    return std::string("pm list packages --show-versioncode ") + kNotificationHelper + " 2>&1; echo '~'; " +
           "dumpsys notification p " + kNotificationHelper +
           " 2>&1 | sed -n '/^    Allowed notification listeners:/,/^    All notification listeners/p'; " +
           "echo '~'; for f in $(pm path " + kNotificationHelper +
           " 2>/dev/null | sed -n 's/^package://p'); do sha256sum \"$f\" 2>&1; done";
}

bool HelperState::ours() const
{
    return version && unread.empty() && files.size() == 1 && files[0] == notification_helper_apk_sha256();
}

namespace {

// pm's lines, the listeners' lines and the files' lines of the state command
bool parse_state_lines(const std::vector<std::string>& pm, const std::vector<std::string>& dump,
                       const std::vector<std::string>& hashes, HelperState* out, std::string* why)
{
    auto fail = [why](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    HelperState st;
    // "package:<name> versionCode:<n>"; the filter also matches longer names
    const std::string prefix = std::string("package:") + kNotificationHelper + " versionCode:";
    for (const auto& line : pm) {
        if (line.rfind(prefix, 0) != 0) continue;
        unsigned v = 0;
        if (!number(std::string_view(line).substr(prefix.size()), v, false, 9)) {
            return fail("the guest's helper has version '" + line.substr(prefix.size(), 16) + "'");
        }
        st.version = v;
    }
    // the listeners' lines (ManagedServices' dump): the allowed ones of each
    // user, ':' apart, then the user-set ones of each user
    enum { before, allowed, user_set, other } at = before;
    bool header = false;
    for (const auto& raw : dump) {
        const std::string_view line = trim(raw);
        if (line == "Allowed notification listeners:") {
            at = allowed;
            header = true;
            continue;
        }
        if (line == "Has user set:") {
            at = user_set;
            continue;
        }
        if (line.rfind("Approved uids", 0) == 0 || line.rfind("All notification listeners", 0) == 0) {
            at = other;
            continue;
        }
        if (at == allowed) {
            const size_t p = line.rfind(" (user: ");
            if (p == std::string_view::npos) continue;
            const std::string_view meta = line.substr(p);
            if (meta.rfind(" (user: 0 isPrimary: true", 0) != 0) continue;
            std::string_view list = line.substr(0, p);
            while (!list.empty()) {
                const size_t c = list.find(':');
                if (is_listener(list.substr(0, c))) st.allowed = true;
                list.remove_prefix(c == std::string_view::npos ? list.size() : c + 1);
            }
        } else if (at == user_set) {
            if (line.rfind("userId=0 value=", 0) != 0) continue;
            std::string_view set = line.substr(std::strlen("userId=0 value="));
            if (!set.empty() && set.front() == '{') set.remove_prefix(1);
            if (!set.empty() && set.back() == '}') set.remove_suffix(1);
            while (!set.empty()) {
                const size_t c = set.find(',');
                if (is_listener(set.substr(0, c))) st.user_set = true;
                set.remove_prefix(c == std::string_view::npos ? set.size() : c + 1);
            }
        }
    }
    if (!header) return fail("the guest's notification service gave no listeners' lines");
    // sha256sum's "<64 hex digits>  <file>", one per file of the package
    for (const auto& line : hashes) {
        if (line.empty()) continue;
        const bool hash = line.size() > 66 && line[64] == ' ' &&
                          std::all_of(line.begin(), line.begin() + 64,
                                      [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
        if (hash) {
            st.files.push_back(line.substr(0, 64));
        } else if (st.unread.empty()) {
            st.unread = line.substr(0, 160);
        }
    }
    *out = st;
    return true;
}

}  // namespace

bool parse_helper_state(const std::string& output, HelperState* out, std::string* why)
{
    const auto s = sections_of(output);
    if (s.size() != 3) {
        if (why) *why = "the guest's state gave '" + first_line(output) + "'";
        return false;
    }
    return parse_state_lines(s[0], s[1], s[2], out, why);
}

std::string helper_install_command()
{
    return "echo '" + std::string(notification_helper_apk_base64()) + "' | base64 -d | pm install -r -S " +
           std::to_string(notification_helper_apk_size()) + " 2>&1";
}

std::string helper_uninstall_command() { return std::string("pm uninstall ") + kNotificationHelper + " 2>&1"; }

std::string helper_allow_command()
{
    return std::string("cmd notification allow_listener ") + kNotificationListener + " 0 2>&1; echo '~'; " +
           helper_state_command();
}

std::string helper_disallow_command()
{
    return std::string("cmd notification disallow_listener ") + kNotificationListener + " 0 2>&1; echo '~'; " +
           helper_state_command();
}

std::string helper_open_command(const std::string& ticket)
{
    return std::string("input keyevent KEYCODE_WAKEUP; am start -n ") + kNotificationOpenActivity +
           " --es ticket " + ticket + " 2>&1";
}

bool helper_open_started(const std::string& output)
{
    return output.find("Starting: Intent") != std::string::npos && output.find("Error") == std::string::npos;
}

HelperOutcome ensure_notification_helper(const GuestShell& shell, bool on, bool* keep_off)
{
    using Outcome = HelperOutcome::Outcome;
    HelperOutcome r;
    std::string out, why;
    auto read = [&](HelperState& st, const char* when) {
        if (!shell(helper_state_command(), &out, &why)) {
            r.detail = std::string("reading the guest's state") + when + ": " + why;
            return false;
        }
        if (!parse_helper_state(out, &st, &why)) {
            r.detail = why;
            return false;
        }
        return true;
    };
    // cmd notification's change of the listener's access, and the state after it
    auto access = [&](const std::string& command, const std::string& what, HelperState& st) {
        if (!shell(command, &out, &why)) {
            r.detail = what + ": " + why;
            return false;
        }
        const auto said = sections_of(out);
        if (said.size() != 4 || !first_line(said[0]).empty()) {
            r.detail = what + " gave '" + first_line(out) + "'";
            return false;
        }
        if (!parse_state_lines(said[1], said[2], said[3], &st, &why)) {
            r.detail = "after " + what + ": " + why;
            return false;
        }
        return true;
    };
    auto uninstall = [&](const std::string& what) {
        if (!shell(helper_uninstall_command(), &out, &why)) {
            r.detail = what + ": " + why;
            return false;
        }
        if (!has_line(lines_of(out), "Success")) {
            r.detail = what + " gave '" + first_line(out) + "'";
            return false;
        }
        return true;
    };
    HelperState st;
    if (!read(st, "")) return r;
    if (!on) {
        if (!st.version) {
            r.outcome = Outcome::Absent;
            return r;
        }
        // the uninstall alone, which drops Android's record of the access;
        // one that fails leaves the access as it was (no user-set turn-off)
        const unsigned had = *st.version;
        if (!uninstall("uninstalling it")) return r;
        if (!read(st, " after the uninstall")) return r;
        if (st.version) {
            r.detail = "the uninstall left it installed";
            return r;
        }
        r.outcome = Outcome::Removed;
        r.detail = std::to_string(had);
        return r;
    }
    if (st.version && !st.unread.empty()) {
        r.detail = "the guest's helper's files gave '" + st.unread + "'";
        return r;
    }
    // set and off: the user's turn-off in Android's Settings, kept over a
    // replacement that uninstalls (which drops Android's record), also by
    // the caller's later tries
    bool turned_off_here = false;
    bool& turned_off = keep_off ? *keep_off : turned_off_here;
    if (st.version && !st.allowed && st.user_set) turned_off = true;
    // none in the guest's data before this install: its access set and off
    // after it is the record Android 13 and 14 keep of an uninstalled
    // helper (the user set; from Android 15 on the uninstall drops it), no
    // user's turn-off, which needs the helper installed
    const bool none_before = !st.version;
    bool installed = false;
    std::string replaced;
    if (!st.ours()) {
        // none, or another APK than the embedded one: never allowed
        if (st.version) {
            replaced = std::to_string(*st.version);
            if (*st.version == kNotificationHelperVersion) replaced += ", another APK";
        }
        auto install = [&] {
            if (!shell(helper_install_command(), &out, &why)) {
                r.detail = "installing it: " + why;
                return false;
            }
            return true;
        };
        if (!install()) return r;
        if (!has_line(lines_of(out), "Success")) {
            if (out.find("INSTALL_FAILED_UPDATE_INCOMPATIBLE") != std::string::npos ||
                out.find("INSTALL_FAILED_VERSION_DOWNGRADE") != std::string::npos) {
                // another signer's helper or a higher versionCode: it keeps no data
                if (!uninstall("uninstalling the guest's other helper")) return r;
                if (!install()) return r;
            }
            if (!has_line(lines_of(out), "Success")) {
                if (out.find("INSTALL_FAILED_OLDER_SDK") != std::string::npos) {
                    r.outcome = Outcome::Skipped;
                    r.detail = "the guest is older than Android 9 (API 28)";
                } else {
                    r.detail = "installing it gave '" + first_line(out) + "'";
                }
                return r;
            }
        }
        installed = true;
        if (!read(st, " after the install")) return r;
        if (!st.ours()) {
            r.detail = st.unread.empty() ? std::string("after the install the guest's helper is not the embedded APK")
                                         : "after the install the helper's files gave '" + st.unread + "'";
            return r;
        }
    }
    if (turned_off && !st.allowed && !st.user_set) {
        // the uninstall dropped the record: the user's turn-off recorded again
        if (!access(helper_disallow_command(), "keeping the user's turn-off", st)) return r;
        if (st.allowed || !st.user_set) {
            r.detail = "keeping the user's turn-off left it allowed or not set";
            return r;
        }
    }
    const bool left_by_uninstall = none_before && installed && !turned_off && !st.allowed && st.user_set;
    if (st.user_set) turned_off = false;
    r.version = st.version;
    if (st.allowed) {
        r.outcome = installed ? Outcome::Installed : Outcome::Kept;
        r.detail = replaced;
        return r;
    }
    if (st.user_set && !left_by_uninstall) {
        // set and off: the user's turn-off in Android's Settings
        r.outcome = Outcome::Revoked;
        r.detail = replaced;
        return r;
    }
    if (!access(helper_allow_command(), "allowing it", st)) return r;
    if (!st.allowed) {
        r.detail = "allowing it left it not allowed";
        return r;
    }
    r.outcome = installed ? Outcome::Installed : Outcome::Allowed;
    r.detail = replaced;
    return r;
}

// ---- the worker ----

std::optional<NotificationMode> notification_mode_from(uint32_t value)
{
    switch (value) {
    case 0: return NotificationMode::untouched;
    case 1: return NotificationMode::off;
    case 2: return NotificationMode::on;
    default: return std::nullopt;
    }
}

GuestNotifications::GuestNotifications(Options options, NotificationMode mode) : o_(std::move(options)), mode_(mode)
{
    if (!o_.ticket) o_.ticket = random_ticket;
}

GuestNotifications::~GuestNotifications() { stop(); }

void GuestNotifications::set(NotificationMode mode)
{
    {
        std::lock_guard lock(mu_);
        if (mode == mode_) return;
        mode_ = mode;
        generation_++;
        stream_cancel_.store(true);
    }
    cv_.notify_all();
}

bool GuestNotifications::open(const std::string& key)
{
    std::lock_guard lock(mu_);
    if (!streaming_ || key.empty() || stopping_) return false;
    opens_.push_back(key);
    return true;
}

void GuestNotifications::ready()
{
    std::lock_guard lock(mu_);
    if (ready_ || stopping_) return;
    ready_ = true;
    auto body = [this] { run(); };
    thread_ = o_.start_thread ? o_.start_thread(body) : std::thread(body);
}

void GuestNotifications::cancel()
{
    {
        std::lock_guard lock(mu_);
        stopping_ = true;
        streaming_ = false;
        opens_.clear();
        cancel_.store(true);
        stream_cancel_.store(true);
    }
    cv_.notify_all();
}

void GuestNotifications::stop()
{
    cancel();
    if (thread_.joinable()) thread_.join();
}

bool GuestNotifications::idle_within(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mu_);
    return cv_.wait_for(lock, timeout, [this] { return ready_ && !busy_ && applied_ == generation_; });
}

HelperLink GuestNotifications::link()
{
    std::lock_guard lock(mu_);
    return link_;
}

GuestNotifications::Counts GuestNotifications::counts()
{
    std::lock_guard lock(mu_);
    return counts_;
}

void GuestNotifications::log(const std::string& line)
{
    if (o_.log) o_.log("android: notifications: " + line);
}

void GuestNotifications::deliver(const HostNotification& n)
{
    {
        std::lock_guard lock(mu_);
        counts_.delivered++;
    }
    if (o_.deliver) o_.deliver(n);
}

void GuestNotifications::report(HelperLink link, const std::string& detail)
{
    {
        std::lock_guard lock(mu_);
        if (link_told_ && link == link_ && detail == link_detail_) return;
        link_told_ = true;
        link_ = link;
        link_detail_ = detail;
    }
    static const char* names[] = {"off", "connected", "connecting", "turned off in Android's Settings",
                                  "unavailable"};
    log(std::string("state ") + names[static_cast<int>(link)] + (detail.empty() ? "" : " (" + detail + ")"));
    HostNotification n;
    n.kind = HostNotification::Kind::State;
    n.state = static_cast<int32_t>(link);
    n.detail = detail;
    deliver(n);
}

bool GuestNotifications::wait_for(std::chrono::milliseconds d, uint64_t generation)
{
    std::unique_lock lock(mu_);
    cv_.wait_for(lock, d, [&] { return stopping_ || generation_ != generation; });
    return !stopping_ && generation_ == generation;
}

bool GuestNotifications::apply(NotificationMode mode, uint64_t generation)
{
    using Outcome = HelperOutcome::Outcome;
    if (mode == NotificationMode::untouched) {
        log("untouched (no choice made)");
        return false;
    }
    const bool on = mode == NotificationMode::on;
    auto shell = [this](const std::string& command, std::string* out, std::string* why) {
        {
            std::lock_guard lock(mu_);
            counts_.commands++;
        }
        return o_.shell(command, o_.timeout, cancel_, out, why);
    };
    bool keep_off = false;  // a user's turn-off a replacement must record again
    for (int i = 0; i < o_.tries; i++) {
        if (i && !wait_for(o_.retry, generation)) return false;
        {
            std::lock_guard lock(mu_);
            if (stopping_ || generation_ != generation) return false;
        }
        const HelperOutcome r = ensure_notification_helper(shell, on, &keep_off);
        const std::string v = r.version ? std::to_string(*r.version) : std::string("?");
        switch (r.outcome) {
        case Outcome::Installed:
            log("helper installed and allowed (the guest's data had " +
                (r.detail.empty() ? std::string("none") : "version " + r.detail) + ")");
            report(HelperLink::connecting, {});
            return true;
        case Outcome::Allowed:
            log("helper version " + v + " allowed (installed, not allowed)");
            report(HelperLink::connecting, {});
            return true;
        case Outcome::Kept:
            log("helper version " + v + ": installed and allowed in the guest's data, kept");
            report(HelperLink::connecting, {});
            return true;
        case Outcome::Revoked:
            log("helper version " + v + ": its access is off in Android's Settings, kept so" +
                (r.detail.empty() ? std::string() : " (it replaced the guest's version " + r.detail + ")"));
            report(HelperLink::revoked, {});
            return true;
        case Outcome::Removed:
            log("helper version " + r.detail + " uninstalled (Android's record of its access with it)");
            report(HelperLink::off, {});
            return false;
        case Outcome::Absent:
            log("helper not installed, nothing to remove");
            report(HelperLink::off, {});
            return false;
        case Outcome::Skipped:
            log("helper not installed: " + r.detail);
            report(HelperLink::unavailable, r.detail);
            return false;
        case Outcome::Failed:
            if (cancel_.load()) return false;
            log("try " + std::to_string(i + 1) + ": " + r.detail);
            if (i + 1 == o_.tries) {
                log("not applied after " + std::to_string(o_.tries) + " tries");
                report(HelperLink::unavailable, r.detail);
            }
            break;
        }
    }
    return false;
}

bool GuestNotifications::channel(uint64_t generation)
{
    {
        std::lock_guard lock(mu_);
        if (stopping_ || generation_ != generation) return false;
        stream_cancel_.store(false);
        counts_.streams++;
    }
    FrameReader reader;
    bool hello = false;
    bool up = false;
    bool told_bad = false;
    std::map<std::string, Pending> pending;
    ImageCache images;
    std::set<std::string> unresolved;  // ids told once
    auto finish_open = [&](const std::string& key, const std::string& result) {
        pending.erase(key);
        log("open " + notification_key_label(key) + ": " + result);
        HostNotification n;
        n.kind = HostNotification::Kind::Opened;
        n.key = key;
        n.detail = result;
        deliver(n);
    };
    auto handle = [&](const std::vector<std::string>& fields) {
        std::string why;
        const auto m = parse_helper_message(fields, &why);
        if (!m) {
            if (!told_bad) log("a message of the helper skipped: " + why);
            told_bad = true;
            return;
        }
        using Kind = HelperMessage::Kind;
        if (m->kind == Kind::Hello) {
            if (m->protocol != kNotificationProtocol) {
                mismatch_ = "the guest's helper (version " + std::to_string(m->version) + ") speaks protocol " +
                            m->protocol.substr(0, 16) + ", not " + kNotificationProtocol;
                log(mismatch_);
                stream_cancel_.store(true);
                return;
            }
            hello = true;
            std::lock_guard lock(mu_);
            streaming_ = true;
            return;
        }
        if (!hello) return;
        HostNotification n;
        switch (m->kind) {
        case Kind::Posted:
            n.kind = HostNotification::Kind::Posted;
            n.key = m->key;
            n.package = m->package;
            n.app = m->app;
            n.title = m->title;
            n.text = m->text;
            n.post_time_ms = m->post_time_ms;
            n.flags = m->flags;
            if (!m->image_id.empty()) {
                const std::string* bytes = images.get(m->image_id);
                std::lock_guard lock(mu_);
                if (bytes) {
                    n.image = *bytes;
                    n.image_id = m->image_id;
                    n.image_kind = m->image_kind;
                    counts_.imaged++;
                } else {
                    counts_.unresolved++;
                }
            }
            if (!m->image_id.empty() && n.image.empty() && unresolved.insert(m->image_id).second) {
                log("image " + m->image_id + " of a post not received: the post without it");
            }
            n.sender = m->sender;
            n.conversation = m->conversation;
            n.conversation_id = m->conversation_id;
            for (const auto& name : m->participants) n.participants += (n.participants.empty() ? "" : "\n") + name;
            n.group = m->group;
            // the avatar and the group's icon from the cache as the image
            for (auto [id, bytes, out_id] : {std::tuple{&m->avatar_id, &n.avatar, &n.avatar_id},
                                             std::tuple{&m->group_icon_id, &n.group_icon, &n.group_icon_id}}) {
                if (id->empty()) continue;
                const std::string* got = images.get(*id);
                if (got) {
                    *bytes = *got;
                    *out_id = *id;
                } else {
                    {
                        std::lock_guard lock(mu_);
                        counts_.unresolved++;
                    }
                    if (unresolved.insert(*id).second) {
                        log("image " + *id + " of a post not received: the post without it");
                    }
                }
            }
            if (!n.avatar.empty()) {
                std::lock_guard lock(mu_);
                counts_.avatars++;
            }
            deliver(n);
            break;
        case Kind::Image:
            if (const auto info = image_info(m->data)) {
                log("image " + m->image_id + ": " + (info->format == ImageInfo::Format::png ? "PNG " : "JPEG ") +
                    std::to_string(info->width) + "x" + std::to_string(info->height) + ", " +
                    std::to_string(m->data.size()) + " bytes");
            }
            images.put(m->image_id, m->data);
            {
                std::lock_guard lock(mu_);
                counts_.images++;
            }
            break;
        case Kind::Removed:
            n.kind = HostNotification::Kind::Removed;
            n.key = m->key;
            n.reason = m->reason;
            deliver(n);
            break;
        case Kind::Synced:
            n.kind = HostNotification::Kind::Synced;
            n.count = m->count;
            if (!up) {
                up = true;
                log("channel up (" + std::to_string(m->count) + " shown)");
            }
            deliver(n);
            report(HelperLink::connected, {});
            break;
        case Kind::Ready: {
            const auto it = pending.find(m->key);
            if (it == pending.end()) break;
            std::string out, w;
            {
                std::lock_guard lock(mu_);
                counts_.commands++;
            }
            if (!o_.shell(helper_open_command(it->second.ticket), std::chrono::milliseconds(15000), cancel_, &out,
                          &w)) {
                finish_open(m->key, "not started: " + w);
            } else if (!helper_open_started(out)) {
                finish_open(m->key, "not started: " + first_line(out));
            }
            break;
        }
        case Kind::Opened:
            if (pending.count(m->key)) finish_open(m->key, m->result);
            break;
        case Kind::Hello:
            break;
        }
    };
    ServiceStream s;
    s.open_timeout = std::chrono::milliseconds(10000);
    s.idle_slice = o_.slice;
    s.on_output = [&](std::string_view piece) {
        reader.feed(piece);
        std::vector<std::string> f;
        while (reader.next(f)) handle(f);
        if (reader.bad()) {
            log("the helper's stream is bad: " + reader.error());
            stream_cancel_.store(true);
        }
    };
    s.input = [&]() -> std::string {
        std::string out;
        const auto now = Clock::now();
        for (auto it = pending.begin(); it != pending.end();) {
            if (now - it->second.since >= o_.open_timeout) {
                const std::string key = it->first;
                ++it;
                finish_open(key, "no answer");
            } else {
                ++it;
            }
        }
        std::deque<std::string> keys;
        {
            std::lock_guard lock(mu_);
            keys.swap(opens_);
            counts_.opens += static_cast<unsigned>(keys.size());
        }
        for (const auto& key : keys) {
            std::string ticket = o_.ticket();
            if (!hex_ticket(ticket)) ticket = random_ticket();
            const std::string f = encode_frame({"open", key, ticket});
            if (f.empty()) {
                finish_open(key, "refused");
                continue;
            }
            pending[key] = Pending{ticket, now};
            out += f;
        }
        return out;
    };
    std::string why;
    const bool ended = o_.stream(std::string("localabstract:") + kNotificationSocket, s, stream_cancel_, &why);
    {
        std::lock_guard lock(mu_);
        streaming_ = false;
        opens_.clear();
    }
    for (auto it = pending.begin(); it != pending.end();) {
        const std::string key = it->first;
        ++it;
        finish_open(key, "the channel closed");
    }
    if (cancel_.load() || !mismatch_.empty()) return up;
    {
        std::lock_guard lock(mu_);
        if (generation_ != generation) return up;
    }
    if (up || hello) log("channel ended (" + (ended ? std::string("the helper closed it") : why) + ")");
    return up;
}

void GuestNotifications::run()
{
    uint64_t done = 0;
    bool want_channel = false;
    auto backoff = o_.reconnect;
    for (;;) {
        uint64_t generation;
        NotificationMode mode;
        {
            std::unique_lock lock(mu_);
            cv_.wait(lock, [&] { return stopping_ || generation_ != done || want_channel; });
            if (stopping_) break;
            generation = generation_;
            mode = mode_;
            busy_ = generation != done;
        }
        if (generation != done) {
            want_channel = apply(mode, generation);
            backoff = o_.reconnect;
            {
                std::lock_guard lock(mu_);
                if (stopping_) break;
                busy_ = false;
                applied_ = generation;
            }
            cv_.notify_all();
            done = generation;
            continue;
        }
        // the channel, again after it ended; the guest's state read again
        // each time, so that a turn-off in Android's Settings is told
        mismatch_.clear();
        const bool was_up = channel(generation);
        if (!wait_for(std::chrono::milliseconds(0), generation)) continue;
        if (!mismatch_.empty()) {
            // a newer helper the guest keeps: not this runtime's to read
            report(HelperLink::unavailable, mismatch_);
            want_channel = false;
            continue;
        }
        if (was_up) backoff = o_.reconnect;
        HelperState st;
        std::string out, why;
        {
            std::lock_guard lock(mu_);
            counts_.commands++;
        }
        if (o_.shell(helper_state_command(), o_.timeout, cancel_, &out, &why) && parse_helper_state(out, &st, &why)) {
            if (!st.version) {
                report(HelperLink::unavailable, "the helper was uninstalled in the guest");
                want_channel = false;
                continue;
            }
            if (!st.ours()) {
                // replaced in the guest (an update of the package): this runtime's again
                log("the guest's helper is no longer the runtime's APK: the mode applied again");
                want_channel = apply(NotificationMode::on, generation);
                backoff = o_.reconnect;
                continue;
            }
            if (!st.allowed && st.user_set) {
                report(HelperLink::revoked, {});
                backoff = o_.reconnect_max;
            } else {
                report(HelperLink::connecting, {});
            }
        } else if (cancel_.load()) {
            break;
        }
        if (!wait_for(backoff, generation)) continue;
        backoff = std::min(backoff * 2, o_.reconnect_max);
    }
    std::lock_guard lock(mu_);
    busy_ = false;
    cv_.notify_all();
}

}  // namespace van::runtime::android
