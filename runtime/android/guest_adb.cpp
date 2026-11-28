// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's adbd over the board's vsock (guest_adb.h).
#include "guest_adb.h"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <string_view>

#include "van/devices/virtio/vsock.h"

namespace van::runtime::android {

namespace adb {

namespace {

void put32(std::string& s, uint32_t v)
{
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

uint32_t get32(const std::string& s, size_t at)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= uint32_t{static_cast<uint8_t>(s[at + static_cast<size_t>(i)])} << (8 * i);
    return v;
}

}  // namespace

std::string encode(const Message& m)
{
    uint32_t sum = 0;
    for (char c : m.data) sum += static_cast<uint8_t>(c);
    std::string out;
    out.reserve(kHeaderSize + m.data.size());
    put32(out, m.command);
    put32(out, m.arg0);
    put32(out, m.arg1);
    put32(out, static_cast<uint32_t>(m.data.size()));
    put32(out, sum);
    put32(out, m.command ^ 0xffffffffu);
    out += m.data;
    return out;
}

void Reader::feed(const uint8_t* data, size_t len)
{
    if (at_ > 0 && at_ == buf_.size()) {
        buf_.clear();
        at_ = 0;
    }
    buf_.append(reinterpret_cast<const char*>(data), len);
}

bool Reader::next(Message& out)
{
    if (bad_ || buf_.size() - at_ < kHeaderSize) return false;
    const uint32_t command = get32(buf_, at_);
    const uint32_t length = get32(buf_, at_ + 12);
    if (get32(buf_, at_ + 20) != (command ^ 0xffffffffu) || length > kMaxPayload) {
        bad_ = true;
        return false;
    }
    if (buf_.size() - at_ < kHeaderSize + length) return false;
    out.command = command;
    out.arg0 = get32(buf_, at_ + 4);
    out.arg1 = get32(buf_, at_ + 8);
    out.data.assign(buf_, at_ + kHeaderSize, length);
    at_ += kHeaderSize + length;
    return true;
}

std::vector<Message> ShellSession::start()
{
    return {Message{kCnxn, kVersion, kMaxPayload, std::string("host::\0", 7)}};
}

std::vector<Message> ShellSession::on_message(const Message& m)
{
    std::vector<Message> out;
    if (done_ || failed()) return out;
    switch (m.command) {
    case kAuth:
        error_ = "the guest's adbd wants authentication (ro.adb.secure=1)";
        break;
    case kCnxn:
        if (!connected_) {
            connected_ = true;
            // a device's maximum payload; adb's first version's for none
            max_payload_ = m.arg1 ? m.arg1 : 4096;
            std::string open = "shell:" + command_;
            open.push_back('\0');
            if (open.size() > max_payload_) {
                error_ = "the command (" + std::to_string(open.size()) + " bytes) is longer than the guest's adbd takes (" +
                         std::to_string(max_payload_) + ")";
                break;
            }
            out.push_back(Message{kOpen, kLocalId, 0, std::move(open)});
        }
        break;
    case kOkay:
        if (m.arg1 == kLocalId) remote_ = m.arg0;
        break;
    case kWrte:
        if (m.arg1 == kLocalId) {
            output_ += m.data;
            out.push_back(Message{kOkay, kLocalId, m.arg0, {}});
        }
        break;
    case kClse:
        if (m.arg1 == kLocalId || m.arg1 == 0) {
            if (!remote_) {
                error_ = "the guest's adbd refused the shell stream";
                break;
            }
            out.push_back(Message{kClse, kLocalId, remote_, {}});
            done_ = true;
        }
        break;
    default:
        break;
    }
    return out;
}

}  // namespace adb

namespace {

namespace dv = van::devices::virtio;

// The host end of the connection: what the guest sent, its state
class Client final : public dv::VsockStreamHandler {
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

constexpr auto kSlice = std::chrono::milliseconds(50);

}  // namespace

bool guest_shell_stream(dv::VirtioVsock& vsock, uint32_t port, const std::string& command, const ShellStream& opts,
                        const std::atomic<bool>& cancel, std::string* why)
{
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const auto open_deadline = t0 + opts.open_timeout;
    const auto run_deadline = opts.run_timeout.count() > 0 ? t0 + opts.run_timeout : Clock::time_point::max();
    auto fail = [why](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    auto client = std::make_shared<Client>();
    std::shared_ptr<dv::VsockStream> stream = vsock.connect(port, client);
    if (!stream) return fail("the guest's vsock driver is not live");
    adb::ShellSession session(command);
    // the deadline now: the open's until the stream opened, then the run's
    auto deadline = [&] { return session.opened() ? run_deadline : std::min(open_deadline, run_deadline); };
    auto timeout_ms = [&] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(deadline() - t0).count();
    };
    // waits for pred under the client's lock, in slices that see cancel
    // and call on_tick (without the lock) while it wants
    bool ticking = static_cast<bool>(opts.on_tick);
    const auto idle = std::max(kSlice, opts.idle_slice);
    auto wait = [&](std::unique_lock<std::mutex>& lock, auto pred) {
        while (!pred()) {
            if (cancel.load() || Clock::now() >= deadline()) return false;
            client->cv.wait_for(lock, ticking ? kSlice : idle);
            if (ticking) {
                lock.unlock();
                ticking = opts.on_tick();
                lock.lock();
            }
        }
        return true;
    };
    auto send = [&](const std::string& bytes) {
        size_t done = 0;
        while (done < bytes.size()) {
            {
                std::lock_guard lock(client->mu);
                client->writable = false;
            }
            done += stream->write(bytes.data() + done, bytes.size() - done);
            if (done == bytes.size()) break;
            std::unique_lock lock(client->mu);
            if (!wait(lock, [&] { return client->writable || client->closed; }) || client->closed) return false;
        }
        return true;
    };
    std::string reason;
    {
        std::unique_lock lock(client->mu);
        if (!wait(lock, [&] { return client->connected || client->closed; }) || !client->connected) {
            reason = cancel.load() ? "cancelled" : "the guest did not accept vsock port " + std::to_string(port);
        }
    }
    adb::Reader reader;
    if (reason.empty()) {
        for (const auto& m : session.start()) {
            if (!send(adb::encode(m))) reason = "the connection closed";
        }
    }
    while (reason.empty() && !session.done()) {
        std::string got;
        {
            std::unique_lock lock(client->mu);
            if (!wait(lock, [&] { return !client->in.empty() || client->closed; })) {
                reason = cancel.load() ? "cancelled" : "no answer within " + std::to_string(timeout_ms()) + " ms";
                break;
            }
            got.swap(client->in);
            if (got.empty() && client->closed) {
                reason = "the guest closed the connection";
                break;
            }
        }
        reader.feed(reinterpret_cast<const uint8_t*>(got.data()), got.size());
        adb::Message m;
        while (reason.empty() && reader.next(m)) {
            for (const auto& reply : session.on_message(m)) {
                if (!send(adb::encode(reply))) reason = "the connection closed";
            }
            if (opts.on_output && !session.output().empty()) opts.on_output(session.take_output());
            if (session.failed()) reason = session.error();
            if (session.done()) break;
        }
        if (reader.bad()) reason = "a malformed adb message";
    }
    const bool ok = reason.empty() && session.done();
    stream->close();
    if (!ok) return fail(reason.empty() ? "the shell did not finish" : reason);
    return true;
}

bool guest_shell(dv::VirtioVsock& vsock, uint32_t port, const std::string& command, std::chrono::milliseconds timeout,
                 const std::atomic<bool>& cancel, std::string* output, std::string* why)
{
    std::string out;
    ShellStream opts;
    opts.open_timeout = timeout;
    opts.run_timeout = timeout;
    opts.on_output = [&out](std::string_view piece) { out += piece; };
    const bool ok = guest_shell_stream(vsock, port, command, opts, cancel, why);
    if (output) *output = std::move(out);
    return ok;
}

namespace {

// The settings tool's one line, without its line ending
std::string one_line(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}

// A value of the table's settings: a decimal integer (the tool's error
// lines are not)
bool integer_value(const std::string& s)
{
    const size_t digits = s.size() - (!s.empty() && s[0] == '-');
    return digits >= 1 && digits <= 10 &&
           std::all_of(s.end() - static_cast<std::ptrdiff_t>(digits), s.end(),
                       [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

std::vector<GuestSettingSpec> guest_settings_for(const HostNetworks& networks, bool host_vibrates)
{
    std::vector<GuestSettingSpec> out;
    if (networks.any()) out.push_back(kCaptivePortalMode);
    if (host_vibrates) out.push_back(kVibrateInputDevices);
    return out;
}

std::string setting_get_command(const GuestSettingSpec& spec)
{
    return std::string("settings get ") + spec.ns + " " + spec.key;
}

std::string setting_put_command(const GuestSettingSpec& spec)
{
    return std::string("settings put ") + spec.ns + " " + spec.key + " " + spec.value + " && " +
           setting_get_command(spec);
}

bool setting_differs(const GuestSettingSpec& spec, const std::string& current)
{
    if (spec.write == GuestSettingSpec::Write::Unset) return current == "null";
    return current != spec.value;
}

GuestSetting ensure_guest_setting(const GuestShell& shell, const GuestSettingSpec& spec)
{
    GuestSetting r;
    std::string out, why;
    if (!shell(setting_get_command(spec), &out, &why)) {
        r.detail = "reading it: " + why;
        return r;
    }
    out = one_line(out);
    if (out != "null" && !integer_value(out)) {
        r.detail = "reading it gave '" + out.substr(0, 64) + "'";
        return r;
    }
    if (!setting_differs(spec, out)) {
        r.outcome = GuestSetting::Outcome::Kept;
        r.detail = out;
        return r;
    }
    const std::string before = out;
    if (!shell(setting_put_command(spec), &out, &why)) {
        r.detail = "setting it: " + why;
        return r;
    }
    out = one_line(out);
    if (out != spec.value) {
        r.detail = "setting it gave '" + out.substr(0, 64) + "'";
        return r;
    }
    r.outcome = GuestSetting::Outcome::Set;
    r.detail = before;
    return r;
}

namespace {

// The dump's lines, without their line ends
template <typename F>
void each_line(const std::string& text, F&& f)
{
    size_t at = 0;
    while (at < text.size()) {
        size_t eol = text.find('\n', at);
        if (eol == std::string::npos) eol = text.size();
        std::string_view line(text.data() + at, eol - at);
        at = eol + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (!f(line)) return;
    }
}

// The word after key in line ("true", "3"), empty when key is not there
std::string_view word_after(std::string_view line, std::string_view key)
{
    const size_t k = line.find(key);
    if (k == std::string_view::npos) return {};
    std::string_view w = line.substr(k + key.size());
    return w.substr(0, w.find(' '));
}

std::optional<bool> boolean(std::string_view w)
{
    if (w == "true") return true;
    if (w == "false") return false;
    return std::nullopt;
}

// A small number (0..9), else -1
int digit(std::string_view w)
{
    return w.size() == 1 && w[0] >= '0' && w[0] <= '9' ? w[0] - '0' : -1;
}

// The fields connect-network saves anew besides the choices it carries
// (SavedWifiNetwork::other_field), as the network's lines show them
struct OtherFields {
    // the dump's key, the command's value, the network's value where seen
    struct Field {
        const char* key;
        const char* value;
        std::optional<std::string> seen;
    };
    Field fields[8] = {
        {"BSSID: ", "null", {}},
        {"HOME-PROVIDER-NETWORK: ", "false", {}},
        {"CarrierId: ", "-1", {}},
        {"SubscriptionId: ", "-1", {}},
        {"SubscriptionGroup: ", "null", {}},
        {"bssidAllowlist ", "unset", {}},
        {"mIsSendDhcpHostnameEnabled: ", "true", {}},
        {"setWifi7Enabled=", "true", {}},
    };
    // the flags after "shared" (or "not-shared"); one that differs
    std::optional<std::string> flags;
    std::string differs;

    // the first five are the header's
    void header(std::string_view first)
    {
        for (int i = 0; i < 5; i++) {
            const std::string key = std::string(" ") + fields[i].key;
            if (first.find(key) != std::string_view::npos) fields[i].seen = std::string(word_after(first, key));
        }
    }
    // body: a line of the network's without its leading spaces
    void line(std::string_view body)
    {
        for (int i = 5; i < 8; i++)
            if (body.starts_with(fields[i].key)) fields[i].seen = std::string(word_after(body, fields[i].key));
        // set, the list is "bssidAllowList: [<bssid>, ...]"
        if (body.starts_with("bssidAllowList: ")) fields[5].seen = std::string(body.substr(16, 40));
        // the network's preference for another one (none: no such line)
        const size_t choice = body.find("connect choice: ");
        if (choice != std::string_view::npos && differs.empty())
            differs = std::string(body.substr(choice, body.find(' ', choice + 16) - choice));
        // the flags: "[validatedInternetAccess] shared|not-shared [trusted]
        // [restricted] ...", at the end of a line
        if (flags) return;
        size_t at = std::string_view::npos;
        for (std::string_view word : {std::string_view("shared"), std::string_view("not-shared")}) {
            for (size_t k = body.find(word); k != std::string_view::npos; k = body.find(word, k + 1)) {
                const bool starts = k == 0 || body[k - 1] == ' ';
                const bool ends = k + word.size() == body.size() || body[k + word.size()] == ' ';
                if (starts && ends) {
                    at = k + word.size();
                    break;
                }
            }
            if (at != std::string_view::npos) break;
        }
        if (at == std::string_view::npos) return;
        flags = std::string(body.substr(at));
    }
    // other_field
    std::optional<std::string> result() const
    {
        if (!differs.empty()) return differs;
        for (const Field& f : fields) {
            if (!f.seen) return std::nullopt;
            if (*f.seen != f.value) return std::string(f.key) + *f.seen;
        }
        if (!flags) return std::nullopt;
        bool trusted = false;
        std::string_view rest = *flags;
        while (!rest.empty()) {
            while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
            const std::string_view w = rest.substr(0, rest.find(' '));
            rest.remove_prefix(w.size());
            if (w == "trusted") trusted = true;
            for (const char* other : {"restricted", "oemPaid", "oemPrivate", "carrierMerged", "meteredHint",
                                      "repeaterEnabled"})
                if (w == other) return std::string(w);
        }
        if (!trusted) return std::string("not trusted");
        return std::string();
    }
};

}  // namespace

SavedWifiNetwork saved_wifi_network(const std::string& dumpsys, const std::string& ssid)
{
    static constexpr std::string_view kBegin = "WifiConfigManager - Configured networks Begin";
    static constexpr std::string_view kEnd = "WifiConfigManager - Configured networks End";
    static constexpr std::string_view kReason = "mNetworkSelectionDisableReason ";
    static constexpr std::string_view kNoInternet = "NETWORK_SELECTION_DISABLED_NO_INTERNET_";
    const std::string header = " SSID: \"" + ssid + "\" ";
    SavedWifiNetwork n;
    OtherFields others;
    bool in_block = false, in_network = false;
    each_line(dumpsys, [&](std::string_view line) {
        if (!in_block) {
            in_block = line.starts_with(kBegin);
            return true;
        }
        if (line.starts_with(kEnd)) return false;
        // a network's first line (WifiConfiguration's toString()): "ID: <n>
        // SSID: "<ssid>" ... HIDDEN: <bool> ...", after "* " for the current
        // network and "- DSBLE " for a disabled one
        std::string_view first = line;
        if (first.starts_with("* ")) {
            first.remove_prefix(2);
        } else if (first.starts_with("- DSBLE ")) {
            first.remove_prefix(8);
        }
        if (first.starts_with("ID: ") && first.find(" SSID: ") != std::string_view::npos) {
            // the next network: its block ended (the first of its name
            // counts)
            if (n.saved) return false;
            in_network = first.find(header) != std::string_view::npos;
            if (in_network) {
                n.saved = true;
                n.hidden = boolean(word_after(first, " HIDDEN: "));
                others.header(first);
            }
            return true;
        }
        if (!in_network) return true;
        std::string_view body = line;
        while (!body.empty() && body.front() == ' ') body.remove_prefix(1);
        others.line(body);
        if (body.starts_with(kReason)) {
            std::string_view reason = body.substr(kReason.size());
            while (!reason.empty() && reason.back() == ' ') reason.remove_suffix(1);
            if (reason.starts_with(kNoInternet) && reason.find(' ') == std::string_view::npos)
                n.disabled_for = std::string(reason);
        } else if (body.starts_with("meteredOverride ")) {
            n.metered_override = digit(word_after(body, "meteredOverride "));
        } else if (body.starts_with("macRandomizationSetting: ")) {
            const int m = digit(word_after(body, "macRandomizationSetting: "));
            if (m >= 0) n.mac_randomization = m;
        } else if (body.starts_with("cuid=")) {
            n.autojoin = boolean(word_after(line, " allowAutojoin="));
        }
        return true;
    });
    if (n.saved) n.other_field = others.result();
    return n;
}

std::string wifi_disabled_for_no_internet(const std::string& dumpsys, const std::string& ssid)
{
    return saved_wifi_network(dumpsys, ssid).disabled_for;
}

std::string wifi_state(const std::string& dumpsys)
{
    static constexpr std::string_view kState = "Wi-Fi is ";
    std::string state;
    each_line(dumpsys, [&](std::string_view line) {
        if (!line.starts_with(kState)) return true;
        line.remove_prefix(kState.size());
        while (!line.empty() && line.back() == ' ') line.remove_suffix(1);
        state = std::string(line.substr(0, 32));
        return false;
    });
    return state;
}

std::string wifi_connect_command(const SavedWifiNetwork& network, std::string* why)
{
    static constexpr const char* kMac[] = {"none", "persistent", "non_persistent", "auto"};
    if (!network.autojoin || !network.hidden || !network.mac_randomization || !network.other_field) {
        *why = "its allowAutojoin, HIDDEN, macRandomizationSetting or another field connect-network saves is not in "
               "the dump";
        return {};
    }
    if (!*network.autojoin) {
        *why = "its Auto-connect is off";
        return {};
    }
    if (network.metered_override == 2) {
        *why = "it is to be treated as unmetered, which connect-network cannot keep";
        return {};
    }
    if (network.metered_override != 0 && network.metered_override != 1) {
        *why = "its meteredOverride is not 0, 1 or 2";
        return {};
    }
    if (*network.mac_randomization > 3) {
        *why = "its macRandomizationSetting is not 0 to 3";
        return {};
    }
    if (!network.other_field->empty()) {
        *why = "connect-network would reset its " + *network.other_field;
        return {};
    }
    std::string c = std::string("cmd wifi connect-network ") + kWifiSsid + " open";
    if (network.metered_override == 1) c += " -m";
    if (*network.hidden) c += " -h";
    c += std::string(" -r ") + kMac[*network.mac_randomization];
    return c;
}

WifiRejoin rejoin_wifi_if_disabled(const GuestShell& shell, bool recheck, const std::function<bool()>& wait,
                                   int tries, const std::function<bool()>& retry)
{
    WifiRejoin r;
    std::string out, why;
    SavedWifiNetwork network;
    for (int pass = 0; pass < (recheck ? 2 : 1); pass++) {
        if (pass && !wait()) {
            r.detail = "cancelled";
            return r;
        }
        // the read, up to tries tries
        bool read = false;
        for (int i = 0; i < tries && !read; i++) {
            if (i && !retry()) {
                r.detail = "cancelled";
                return r;
            }
            read = shell(kWifiSavedNetworks, &out, &why);
        }
        if (!read) {
            r.detail = "reading the saved networks, " + std::to_string(tries) + (tries == 1 ? " try: " : " tries: ") +
                       why;
            return r;
        }
        network = saved_wifi_network(out);
        if (!network.disabled_for.empty()) break;
    }
    if (!network.saved) {
        r.outcome = WifiRejoin::Outcome::NotSaved;
        r.detail = std::to_string(out.size()) + " bytes of dump";
        if (out.find("WifiConfigManager - Configured networks Begin") == std::string::npos)
            r.detail += ", without WifiConfigManager's configured networks";
        return r;
    }
    const std::string& reason = network.disabled_for;
    if (reason.empty()) {
        r.outcome = WifiRejoin::Outcome::Enabled;
        return r;
    }
    // the user turned the guest's Wi-Fi off: its saved network is theirs
    // to join when they turn it on
    const std::string state = wifi_state(out);
    if (state != "enabled") {
        r.outcome = WifiRejoin::Outcome::Left;
        r.detail = reason + "; the guest's Wi-Fi is " + (state.empty() ? "in no state the dump shows" : state);
        return r;
    }
    const std::string command = wifi_connect_command(network, &why);
    if (command.empty()) {
        r.outcome = WifiRejoin::Outcome::Left;
        r.detail = reason + "; " + why;
        return r;
    }
    // sent once: a join whose answer was lost may have run
    if (!shell(command, &out, &why)) {
        r.detail = "joining it (" + reason + "): " + why;
        return r;
    }
    // its listener's "Connection initiated" when it answers within the
    // command's wait, else nothing
    out = one_line(out);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (!out.empty() && out != "Connection initiated") {
        r.detail = "joining it (" + reason + ") gave '" + out.substr(0, 120) + "'";
        return r;
    }
    r.outcome = WifiRejoin::Outcome::Rejoined;
    r.detail = reason;
    r.command = command;
    return r;
}

// ---- the keyboard haptics overlay ----

namespace {

#include "overlays/latinime_haptics_apk.inc"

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

// cmd overlay list's mark of the overlay: "[x]" enabled, "[ ]" disabled,
// "---" not applicable; "" when LatinIME has no such overlay
std::string overlay_mark(const std::vector<std::string>& lines)
{
    const std::string name = std::string(" ") + kHapticsOverlay;
    for (const auto& line : lines) {
        if (line.size() == 3 + name.size() && line.compare(3, std::string::npos, name) == 0) return line.substr(0, 3);
    }
    return {};
}

// The first line of a command's output, for a log line
std::string first_line(const std::string& s)
{
    const auto lines = lines_of(s);
    for (const auto& line : lines) {
        if (!line.empty()) return line.substr(0, 160);
    }
    return {};
}

}  // namespace

std::string_view haptics_overlay_apk_base64()
{
    return {kHapticsOverlayApkBase64, sizeof(kHapticsOverlayApkBase64) - 1};
}

size_t haptics_overlay_apk_size()
{
    return kHapticsOverlayApkSize;
}

std::string haptics_overlay_read_command()
{
    return std::string("pm path ") + kLatinIme + " 2>&1; echo '~'; pm list packages --show-versioncode " +
           kHapticsOverlay + " 2>&1; echo '~'; cmd overlay list " + kLatinIme + " 2>&1";
}

std::string haptics_overlay_install_command()
{
    return "echo '" + std::string(haptics_overlay_apk_base64()) + "' | base64 -d | pm install -r -S " +
           std::to_string(haptics_overlay_apk_size()) + " 2>&1";
}

std::string haptics_overlay_enable_command()
{
    // OverlayManagerService learns of an installed package after pm
    // returned: up to 5 s for it to list the overlay. LatinIME reads the
    // value once per process: am stop-app ends its process, never a
    // force-stop, whose PACKAGE_RESTARTED InputMethodManagerService takes
    // for the loss of the selected input method (it clears the selection
    // and chooses a default input method and subtype anew); after a stop
    // it binds LatinIME's next process, the selection as it was
    const std::string list = std::string("cmd overlay list ") + kLatinIme;
    return std::string("i=0; while [ $i -lt 20 ] && ! ") + list + " | grep -q ' " + kHapticsOverlay +
           "$'; do sleep 0.25; i=$((i + 1)); done; cmd overlay enable --user 0 " + kHapticsOverlay +
           " 2>&1 && am stop-app " + kLatinIme + " 2>&1; echo '~'; " + list + " 2>&1";
}

GuestOverlay ensure_haptics_overlay(const GuestShell& shell, bool installing)
{
    using Outcome = GuestOverlay::Outcome;
    GuestOverlay r;
    std::string out, why;
    if (!shell(haptics_overlay_read_command(), &out, &why)) {
        r.detail = "reading the guest's state: " + why;
        return r;
    }
    const auto state = sections_of(out);
    if (state.size() != 3) {
        r.detail = "reading the guest's state gave '" + first_line(out) + "'";
        return r;
    }
    // pm path: LatinIME's "package:<apk>" lines, nothing for a package the
    // guest does not have; anything else (pm not answering) is a failure
    const bool latin = std::any_of(state[0].begin(), state[0].end(),
                                   [](const std::string& line) { return line.rfind("package:", 0) == 0; });
    if (!latin) {
        const bool none = std::all_of(state[0].begin(), state[0].end(), [](const std::string& l) { return l.empty(); });
        if (!none) {
            r.detail = "reading the guest's state gave '" + first_line(out) + "'";
            return r;
        }
        r.outcome = Outcome::Skipped;
        r.detail = std::string("the guest has no ") + kLatinIme;
        return r;
    }
    // "package:<name> versionCode:<n>"
    std::string installed;
    const std::string prefix = std::string("package:") + kHapticsOverlay + " versionCode:";
    for (const auto& line : state[1]) {
        if (line.rfind(prefix, 0) == 0) installed = line.substr(prefix.size());
    }
    unsigned long version = 0;
    if (!installed.empty()) {
        if (installed.size() > 9 || installed.find_first_not_of("0123456789") != std::string::npos) {
            r.detail = "the guest's overlay has version '" + installed.substr(0, 16) + "'";
            return r;
        }
        for (char c : installed) version = version * 10 + static_cast<unsigned long>(c - '0');
    }
    const bool current = !installed.empty() && version >= kHapticsOverlayVersion;
    const std::string mark = overlay_mark(state[2]);
    if (current && mark == "[x]") {
        r.outcome = Outcome::Kept;
        return r;
    }
    // disabled: a user's cmd overlay disable, kept, unless this job's own
    // install left it so
    if (!installed.empty() && mark == "[ ]" && !installing) {
        r.outcome = Outcome::Disabled;
        r.detail = installed;
        return r;
    }
    if (!current) {
        r.install_sent = true;
        if (!shell(haptics_overlay_install_command(), &out, &why)) {
            r.detail = "installing it: " + why;
            return r;
        }
        const auto said = lines_of(out);
        if (std::find(said.begin(), said.end(), "Success") == said.end()) {
            // the signers differ: pm refuses the overlay of an image whose
            // LatinIME is not signed with AOSP's test key
            if (out.find("signed with different certificates") != std::string::npos) {
                r.outcome = Outcome::Skipped;
                r.detail = std::string(kLatinIme) + " is not signed with AOSP's test key: " + first_line(out);
            } else {
                r.detail = "installing it gave '" + first_line(out) + "'";
            }
            return r;
        }
    }
    if (!shell(haptics_overlay_enable_command(), &out, &why)) {
        r.detail = "enabling it: " + why;
        return r;
    }
    const auto enabled = sections_of(out);
    if (enabled.size() != 2 || overlay_mark(enabled[1]) != "[x]") {
        r.detail = "enabling it gave '" + first_line(out) + "'";
        return r;
    }
    r.outcome = current ? Outcome::Enabled : Outcome::Installed;
    r.detail = installed;
    return r;
}

// ---- WebGPU in the guest's web views ----

namespace {

// The file's name for the shell, and the head that reads it: one byte more
// than kWebViewCommandLineMax, so a longer file shows as such
std::string webview_file_var()
{
    return std::string("f=") + kWebViewCommandLine + "; ";
}

std::string webview_head()
{
    return "head -c " + std::to_string(kWebViewCommandLineMax + 1) + " $f";
}

// The line as the write leaves it in the file
std::string webview_runtimes_content()
{
    return std::string(kWebViewNoWebGpu) + "\n";
}

// The output's first `count` sections, each ended by a line "~", and the
// rest after them as it is (bytes of a file); false where it has fewer
bool split_sections(const std::string& s, size_t count, std::vector<std::string>& sections, std::string& rest)
{
    sections.clear();
    size_t at = 0;
    size_t start = 0;
    while (sections.size() < count) {
        if (at >= s.size()) return false;
        size_t end = s.find('\n', at);
        if (end == std::string::npos) return false;
        if (end - at == 1 && s[at] == '~') {
            sections.push_back(s.substr(start, at - start));
            start = end + 1;
        }
        at = end + 1;
    }
    rest = s.substr(start);
    return true;
}

// The file section's description: "none", "other", or "file" and the
// bytes read
GuestWebViewState::File webview_file(const std::string& section, std::string* other, bool* known)
{
    using File = GuestWebViewState::File;
    *known = true;
    const size_t nl = section.find('\n');
    const std::string head = nl == std::string::npos ? section : section.substr(0, nl);
    if (head == "none" && (nl == std::string::npos || nl + 1 == section.size())) return File::None;
    if (head == "other") {
        *other = "not a regular file";
        return File::Other;
    }
    if (head != "file" || nl == std::string::npos) {
        *known = false;
        return File::None;
    }
    const std::string content = section.substr(nl + 1);
    if (content == webview_runtimes_content()) return File::Runtimes;
    if (content.size() > kWebViewCommandLineMax) {
        *other = "more than " + std::to_string(kWebViewCommandLineMax) + " bytes";
    } else {
        std::string line = content.substr(0, content.find('\n'));
        if (line.size() > 80) line = line.substr(0, 80) + "...";
        *other = std::to_string(content.size()) + " bytes: '" + line + "'";
    }
    return File::Other;
}

}  // namespace

std::string webview_read_command()
{
    return std::string("getprop ro.debuggable; getprop ro.build.type; echo '~'; dumpsys webviewupdate 2>&1 | "
                       "grep -E '^ *Current WebView package'; echo '~'; ") +
           webview_file_var() + "if [ -f $f ]; then echo file; " + webview_head() +
           "; elif [ -e $f ] || [ -L $f ]; then echo other; else echo none; fi";
}

std::string webview_write_command()
{
    // set -C: no write over a file that appeared since the read (the
    // user's); the mode lets the apps' processes read it
    return webview_file_var() + "set -C; printf '%s\\n' '" + kWebViewNoWebGpu + "' > $f && chmod 644 $f; set +C; " +
           "echo '~'; stat -c %a $f 2>&1; echo '~'; " + webview_head() + " 2>&1";
}

std::string webview_remove_command()
{
    return webview_file_var() + "if printf '%s\\n' '" + kWebViewNoWebGpu + "' | cmp -s - $f; then rm -f $f; fi; " +
           "echo '~'; if [ -e $f ] || [ -L $f ]; then echo present; else echo none; fi";
}

bool GuestWebViewState::reads_file() const
{
    return debuggable == "1" && (build_type == "userdebug" || build_type == "eng");
}

std::optional<unsigned> webview_major(const std::string& version)
{
    unsigned v = 0;
    size_t digits = 0;
    for (char c : version) {
        if (c < '0' || c > '9') break;
        if (++digits > 6) return std::nullopt;
        v = v * 10 + static_cast<unsigned>(c - '0');
    }
    if (!digits) return std::nullopt;
    return v;
}

std::optional<GuestWebViewState> parse_webview_state(const std::string& output, std::string* why)
{
    auto fail = [&](const std::string& w) -> std::optional<GuestWebViewState> {
        if (why) *why = w;
        return std::nullopt;
    };
    std::vector<std::string> sections;
    std::string rest;
    if (!split_sections(output, 2, sections, rest)) return fail("reading the guest's state gave '" + first_line(output) + "'");
    GuestWebViewState st;
    const auto props = lines_of(sections[0]);
    if (props.size() != 2) return fail("reading the guest's properties gave '" + first_line(sections[0]) + "'");
    st.debuggable = props[0];
    st.build_type = props[1];
    bool known = false;
    st.file = webview_file(rest, &st.other, &known);
    if (!known) return fail("reading " + std::string(kWebViewCommandLine) + " gave '" + first_line(rest) + "'");
    // "  Current WebView package (name, version): (<name>, <version>)", or
    // "  Current WebView package is null"
    static constexpr std::string_view kNamed = "Current WebView package (name, version): (";
    static constexpr std::string_view kNull = "Current WebView package is null";
    bool provider_line = false;
    for (const auto& raw : lines_of(sections[1])) {
        const std::string_view line = std::string_view(raw).substr(std::min(raw.find_first_not_of(' '), raw.size()));
        if (line == kNull) {
            provider_line = true;
        } else if (line.substr(0, kNamed.size()) == kNamed && line.size() > kNamed.size() && line.back() == ')') {
            const std::string_view inner = line.substr(kNamed.size(), line.size() - kNamed.size() - 1);
            const size_t comma = inner.find(", ");
            if (comma == std::string_view::npos || comma == 0) continue;
            st.provider = std::string(inner.substr(0, comma));
            st.version = std::string(inner.substr(comma + 2));
            provider_line = true;
        }
    }
    if (!provider_line) {
        // the removal goes on without it: the provider decides nothing there
        st.provider_read = false;
        st.provider.clear();
        st.version.clear();
        if (why) *why = "dumpsys webviewupdate gave no current package ('" + first_line(sections[1]) + "')";
    }
    return st;
}

GuestWebView ensure_webview_webgpu(const GuestShell& shell, WebViewWebGpu want)
{
    using Outcome = GuestWebView::Outcome;
    using File = GuestWebViewState::File;
    GuestWebView r;
    std::string out, why;
    if (!shell(webview_read_command(), &out, &why)) {
        r.detail = "reading the guest's state: " + why;
        return r;
    }
    std::string provider_why;
    const auto st = parse_webview_state(out, &provider_why);
    if (!st) {
        r.detail = provider_why;
        return r;
    }
    if (st->file == File::Other) {
        r.outcome = Outcome::KeptOther;
        r.detail = st->other;
        return r;
    }
    if (want == WebViewWebGpu::On) {
        if (st->file == File::None) {
            r.outcome = Outcome::Absent;
            return r;
        }
        if (!shell(webview_remove_command(), &out, &why)) {
            r.detail = "removing it: " + why;
            return r;
        }
        std::vector<std::string> sections;
        std::string rest;
        if (!split_sections(out, 1, sections, rest) || lines_of(rest) != std::vector<std::string>{"none"}) {
            r.detail = "removing it gave '" + first_line(out) + "'";
            return r;
        }
        r.outcome = Outcome::Removed;
        return r;
    }
    if (st->file == File::Runtimes) {
        r.outcome = Outcome::Kept;
        return r;
    }
    // the file is missing: written only where it has an effect
    if (!st->reads_file()) {
        r.outcome = Outcome::Skipped;
        r.detail = "ro.debuggable is '" + st->debuggable + "', ro.build.type '" + st->build_type +
                   "': WebView reads no command-line file";
        return r;
    }
    if (!st->provider_read) {
        r.detail = provider_why;
        return r;
    }
    if (st->provider.empty()) {
        r.outcome = Outcome::Skipped;
        r.detail = "the guest has no WebView provider";
        return r;
    }
    const std::string named = st->provider + " " + st->version;
    const auto major = webview_major(st->version);
    if (!major) {
        r.outcome = Outcome::Skipped;
        r.detail = named + ": a version without a number";
        return r;
    }
    if (*major < kWebViewFirstAffectedMajor) {
        r.outcome = Outcome::Skipped;
        r.detail = named + " is older than " + std::to_string(kWebViewFirstAffectedMajor) +
                   " (its WebGPU asks for no ES 3.1 context)";
        return r;
    }
    if (*major >= kWebViewFixedMajor) {
        r.outcome = Outcome::Skipped;
        r.detail = named + " has WebView's own fix (" + std::to_string(kWebViewFixedMajor) + " and later)";
        return r;
    }
    if (!shell(webview_write_command(), &out, &why)) {
        r.detail = "writing it: " + why;
        return r;
    }
    std::vector<std::string> sections;
    std::string rest;
    if (!split_sections(out, 2, sections, rest) || lines_of(sections[1]) != std::vector<std::string>{"644"} ||
        rest != webview_runtimes_content()) {
        r.detail = "writing it gave '" + first_line(out) + "'";
        return r;
    }
    r.outcome = Outcome::Written;
    r.detail = named;
    return r;
}

GuestWebView keep_webview_webgpu(const GuestShell& shell, WebViewWebGpu want, int tries,
                                 const std::function<bool()>& retry,
                                 const std::function<void(int, const GuestWebView&)>& on_failure)
{
    GuestWebView r;
    r.detail = "not tried";
    for (int i = 0; i < tries; i++) {
        if (i && !retry()) break;
        r = ensure_webview_webgpu(shell, want);
        if (r.outcome != GuestWebView::Outcome::Failed) return r;
        if (on_failure) on_failure(i + 1, r);
    }
    return r;
}

// ---- a stream to any of adbd's services ----

namespace adb {

std::vector<Message> ServiceSession::start()
{
    return {Message{kCnxn, kVersion, kMaxPayload, std::string("host::\0", 7)}};
}

std::vector<Message> ServiceSession::flush()
{
    std::vector<Message> out;
    if (!opened() || done_ || failed() || in_flight_ || pending_.empty()) return out;
    const size_t n = std::min<size_t>(pending_.size(), max_payload_);
    out.push_back(Message{kWrte, kLocalId, remote_, pending_.substr(0, n)});
    pending_.erase(0, n);
    in_flight_ = n;
    return out;
}

std::vector<Message> ServiceSession::write(std::string_view bytes)
{
    if (done_ || failed()) return {};
    pending_.append(bytes);
    return flush();
}

std::vector<Message> ServiceSession::on_message(const Message& m)
{
    std::vector<Message> out;
    if (done_ || failed()) return out;
    switch (m.command) {
    case kAuth:
        error_ = "the guest's adbd wants authentication (ro.adb.secure=1)";
        break;
    case kCnxn:
        if (!connected_) {
            connected_ = true;
            max_payload_ = m.arg1 ? m.arg1 : 4096;
            std::string open = service_;
            open.push_back('\0');
            if (open.size() > max_payload_) {
                error_ = "the service's name (" + std::to_string(open.size()) +
                         " bytes) is longer than the guest's adbd takes (" + std::to_string(max_payload_) + ")";
                break;
            }
            out.push_back(Message{kOpen, kLocalId, 0, std::move(open)});
        }
        break;
    case kOkay:
        if (m.arg1 != kLocalId) break;
        if (!remote_) {
            remote_ = m.arg0;
        } else {
            in_flight_ = 0;
        }
        out = flush();
        break;
    case kWrte:
        if (m.arg1 == kLocalId) {
            output_ += m.data;
            out.push_back(Message{kOkay, kLocalId, m.arg0, {}});
        }
        break;
    case kClse:
        if (m.arg1 == kLocalId || m.arg1 == 0) {
            if (!remote_) {
                error_ = "the guest's adbd refused the stream";
                break;
            }
            out.push_back(Message{kClse, kLocalId, remote_, {}});
            done_ = true;
        }
        break;
    default:
        break;
    }
    return out;
}

}  // namespace adb

bool guest_service_stream(dv::VirtioVsock& vsock, uint32_t port, const std::string& service,
                          const ServiceStream& opts, const std::atomic<bool>& cancel, std::string* why)
{
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const auto open_deadline = t0 + opts.open_timeout;
    const auto run_deadline = opts.run_timeout.count() > 0 ? t0 + opts.run_timeout : Clock::time_point::max();
    auto fail = [why](const std::string& w) {
        if (why) *why = w;
        return false;
    };
    auto client = std::make_shared<Client>();
    std::shared_ptr<dv::VsockStream> stream = vsock.connect(port, client);
    if (!stream) return fail("the guest's vsock driver is not live");
    adb::ServiceSession session(service);
    auto deadline = [&] { return session.opened() ? run_deadline : std::min(open_deadline, run_deadline); };
    auto timeout_ms = [&] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(deadline() - t0).count();
    };
    bool ticking = static_cast<bool>(opts.on_tick);
    const auto idle = std::max(kSlice, opts.idle_slice);
    auto send = [&](const std::string& bytes) {
        size_t done = 0;
        while (done < bytes.size()) {
            {
                std::lock_guard lock(client->mu);
                client->writable = false;
            }
            done += stream->write(bytes.data() + done, bytes.size() - done);
            if (done == bytes.size()) break;
            std::unique_lock lock(client->mu);
            while (!client->writable && !client->closed) {
                if (cancel.load() || Clock::now() >= deadline()) return false;
                client->cv.wait_for(lock, kSlice);
            }
            if (client->closed) return false;
        }
        return true;
    };
    std::string reason;
    {
        std::unique_lock lock(client->mu);
        while (!client->connected && !client->closed) {
            if (cancel.load() || Clock::now() >= deadline()) break;
            client->cv.wait_for(lock, kSlice);
        }
        if (!client->connected) {
            reason = cancel.load() ? "cancelled" : "the guest did not accept vsock port " + std::to_string(port);
        }
    }
    auto send_all = [&](const std::vector<adb::Message>& ms) {
        for (const auto& m : ms) {
            if (!send(adb::encode(m))) {
                reason = "the connection closed";
                return;
            }
        }
    };
    if (reason.empty()) send_all(session.start());
    adb::Reader reader;
    bool told_open = false;
    while (reason.empty() && !session.done()) {
        std::string got;
        bool closed = false;
        {
            std::unique_lock lock(client->mu);
            if (client->in.empty() && !client->closed) client->cv.wait_for(lock, ticking ? kSlice : idle);
            got.swap(client->in);
            closed = client->closed;
        }
        if (cancel.load()) {
            reason = "cancelled";
            break;
        }
        if (!got.empty()) {
            reader.feed(reinterpret_cast<const uint8_t*>(got.data()), got.size());
            adb::Message m;
            while (reason.empty() && reader.next(m)) {
                send_all(session.on_message(m));
                if (session.opened() && !told_open) {
                    told_open = true;
                    if (opts.on_open) opts.on_open();
                }
                if (opts.on_output && !session.output().empty()) opts.on_output(session.take_output());
                if (session.failed()) reason = session.error();
                if (session.done()) break;
            }
            if (reader.bad()) reason = "a malformed adb message";
        } else if (closed) {
            reason = "the guest closed the connection";
        }
        if (!reason.empty() || session.done()) break;
        if (ticking) ticking = opts.on_tick();
        if (session.opened() && opts.input) {
            const std::string bytes = opts.input();
            if (!bytes.empty()) send_all(session.write(bytes));
        }
        if (reason.empty() && Clock::now() >= deadline()) {
            reason = "no answer within " + std::to_string(timeout_ms()) + " ms";
        }
    }
    const bool ok = reason.empty() && session.done();
    stream->close();
    if (!ok) return fail(reason.empty() ? "the stream did not finish" : reason);
    return true;
}

}  // namespace van::runtime::android
