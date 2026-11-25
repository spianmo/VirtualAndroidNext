// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-guest-adb: the Android extension's adb client of the guest's
// adbd (android/guest_adb.h). Messages as adb's protocol frames them
// (header fields, checksum, magic; split and joined streams, a bad magic
// and an oversized payload refused); a shell session's replies (CNXN,
// OPEN "shell:<command>", OKAY for each WRTE, CLSE; an adbd that wants
// authentication or refuses the stream fails it); guest_shell() over a
// virtio-vsock device driven as Linux's driver drives it
// (devices/tests/support) with a scripted adbd on the guest's port 5555:
// the command's output; a refused connection, a guest that never answers
// (the timeout) and a cancel each end it within their bound, and without
// a live driver it fails at once. The guest settings: the table a run
// keeps (the captive portal mode where the host gives a network, first;
// vibrate_input_devices where it vibrates), their commands and which
// values differ; each (ensure_guest_setting) against a model of the
// guest's settings across boots of one instance: vibrate_input_devices
// set to 1 on fresh data, kept at 1 and at a user's 0, set again after a
// data reset; captive_portal_mode set to 0 on fresh data, kept at 0 and
// at a user's 1, set again after a data reset; a failure sets nothing and
// the next boot tries again; and both over the vsock. The Wi-Fi's saved
// network: its state and choices in dumpsys wifi's lines (disabled for no
// internet in the configured networks, and not for another reason,
// another network, a second one of its name or outside that block;
// Auto-connect, hidden, metered, MAC randomization, the other fields the
// join saves; API 37.0 r6's own lines), joined again once against a
// model of connect-network (which saves the network anew from its
// arguments) with its choices carried and nothing else of it changed,
// also when the recheck finds it disabled; left as it is where the
// guest's Wi-Fi is not enabled, its Auto-connect is off, it is unmetered,
// another field the join saves has another value or a line is not in the
// dump; and not after a cancel or a failed read.
#include <atomic>
#include <chrono>
#include <cstring>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "guest_adb.h"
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

std::string le32(uint32_t v)
{
    std::string s;
    for (int i = 0; i < 4; i++) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
    return s;
}

// adb's framing written out by hand (protocol.txt), the oracle of encode()
std::string frame(uint32_t cmd, uint32_t a0, uint32_t a1, const std::string& data)
{
    uint32_t sum = 0;
    for (char c : data) sum += static_cast<uint8_t>(c);
    return le32(cmd) + le32(a0) + le32(a1) + le32(static_cast<uint32_t>(data.size())) + le32(sum) +
           le32(cmd ^ 0xffffffffu) + data;
}

std::vector<adb::Message> parse_all(adb::Reader& r)
{
    std::vector<adb::Message> out;
    adb::Message m;
    while (r.next(m)) out.push_back(m);
    return out;
}

struct Rig {
    van_test::FakeGuest guest{16 << 20};
    van::devices::IrqController irqs;
    dv::VirtioVsock vsock;
    dv::VirtioMmioTransport transport{guest.memory, van::devices::IrqLine(&irqs, 96), &vsock};
    GuestVsock g{transport, guest};
};

// The guest's adbd for one connection, in the guest's thread (the test's)
struct FakeAdbd {
    enum class Mode { Answer, RefuseConnect, Silent, RefuseStream, Auth };
    Mode mode = Mode::Answer;
    std::string output = "1\n";
    std::string command;  // the OPEN's
    uint32_t host_port = 0;
    bool host_closed_stream = false;  // the host's CLSE of the shell stream
    bool host_shutdown = false;       // the host's vsock SHUTDOWN or RST
    adb::Reader reader;

    void send(GuestVsock& g, const adb::Message& m)
    {
        g.send_rw(vs::kAdbGuestPort, host_port, adb::encode(m));
    }

    // One pass over what the host sent; true once the session is over
    bool step(GuestVsock& g)
    {
        VsockPacket p;
        if (!host_port && g.take(vs::kOpRequest, p)) {
            if (p.h.dst_port != vs::kAdbGuestPort) return true;
            host_port = p.h.src_port;
            if (mode == Mode::RefuseConnect) {
                g.send(g.to_host(vs::kAdbGuestPort, host_port, vs::kOpRst));
                return true;
            }
            g.send(g.to_host(vs::kAdbGuestPort, host_port, vs::kOpResponse));
        }
        if (!host_port) return false;
        while (g.take(vs::kOpShutdown, p) || g.take(vs::kOpRst, p)) host_shutdown = true;
        const std::string bytes = g.take_data(host_port, vs::kAdbGuestPort);
        reader.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        for (const adb::Message& m : parse_all(reader)) {
            if (mode == Mode::Silent) continue;
            if (m.command == adb::kCnxn) {
                if (mode == Mode::Auth) {
                    send(g, {adb::kAuth, 1, 0, std::string(20, 'x')});
                } else {
                    send(g, {adb::kCnxn, adb::kVersion, 4096, std::string("device::ro.product.name=sdk;\0", 30)});
                }
            } else if (m.command == adb::kOpen) {
                command = m.data;
                if (mode == Mode::RefuseStream) {
                    send(g, {adb::kClse, 0, m.arg0, {}});
                    continue;
                }
                send(g, {adb::kOkay, 7, m.arg0, {}});
                // the output in two writes, the shell's way
                send(g, {adb::kWrte, 7, m.arg0, output.substr(0, 1)});
            } else if (m.command == adb::kOkay && m.arg1 == 7) {
                if (written_ == 0 && output.size() > 1) {
                    written_ = 1;
                    send(g, {adb::kWrte, 7, m.arg0, output.substr(1)});
                } else if (!closed_) {
                    closed_ = true;
                    send(g, {adb::kClse, 7, m.arg0, {}});
                }
            } else if (m.command == adb::kClse && m.arg1 == 7) {
                host_closed_stream = true;
            }
        }
        return host_shutdown;
    }

private:
    int written_ = 0;
    bool closed_ = false;
};

struct Result {
    std::atomic<bool> done{false};
    bool ok = false;
    std::string output, why;
    double seconds = 0;
};

// guest_shell() on a thread while the test plays the guest (once its
// driver probed) until it returns (bounded by limit)
void run_shell(Rig& rig, FakeAdbd& adbd, std::chrono::milliseconds timeout, std::atomic<bool>& cancel, Result& res,
               std::chrono::milliseconds cancel_after = std::chrono::milliseconds::max(), bool guest = true,
               const std::string& command = "settings get system vibrate_input_devices")
{
    const auto t0 = Clock::now();
    std::thread t([&] {
        res.ok = guest_shell(rig.vsock, vs::kAdbGuestPort, command, timeout, cancel, &res.output, &res.why);
        res.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
        res.done.store(true);
    });
    const auto limit = t0 + timeout + std::chrono::seconds(5);
    while (!res.done.load() && Clock::now() < limit) {
        if (guest) adbd.step(rig.g);
        if (cancel_after != std::chrono::milliseconds::max() && Clock::now() - t0 >= cancel_after) cancel.store(true);
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    t.join();
    // what the host sent after it returned
    if (guest) adbd.step(rig.g);
}

// One guest setting as the guest's settings tool answers its two
// commands (written out here, the oracle of setting_get_command() and
// setting_put_command()): "null" until set; a put sets its value.
// get_fails: the shell does not run; put_says: the put's output instead
// of the value
struct GuestSettings {
    std::string ns, key;
    std::string value = "null";
    bool get_fails = false;
    std::optional<std::string> get_says;  // the get's output instead
    std::string put_says;  // non-empty: the put fails with this output
    std::vector<std::string> commands;

    GuestSettings(std::string n, std::string k) : ns(std::move(n)), key(std::move(k)) {}
    std::string get() const { return "settings get " + ns + " " + key; }
    std::string put(const std::string& v) const { return "settings put " + ns + " " + key + " " + v + " && " + get(); }

    bool shell(const std::string& command, std::string* out, std::string* why)
    {
        commands.push_back(command);
        if (command == get()) {
            if (get_fails) {
                *why = "no answer within 60000 ms";
                return false;
            }
            *out = get_says ? *get_says : value + "\n";
            return true;
        }
        for (const char* v : {"0", "1"}) {
            if (command != put(v)) continue;
            if (!put_says.empty()) {
                *out = put_says;
                return true;
            }
            value = v;
            *out = value + "\n";
            return true;
        }
        *why = "an unexpected command";
        return false;
    }
    GuestSetting boot(const GuestSettingSpec& spec)
    {
        commands.clear();
        return ensure_guest_setting(
            [this](const std::string& c, std::string* o, std::string* w) { return shell(c, o, w); }, spec);
    }
};

struct VibrateSetting : GuestSettings {
    VibrateSetting() : GuestSettings("system", "vibrate_input_devices") {}
    GuestSetting boot() { return GuestSettings::boot(kVibrateInputDevices); }
};

struct CaptivePortalSetting : GuestSettings {
    CaptivePortalSetting() : GuestSettings("global", "captive_portal_mode") {}
    GuestSetting boot() { return GuestSettings::boot(kCaptivePortalMode); }
};

// AndroidWifi as WifiConfigManager keeps it: the fields the runtime reads
// and the last modifier
struct WifiConfig {
    std::string status = "NETWORK_SELECTION_PERMANENTLY_DISABLED";
    std::string reason = "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT";
    bool autojoin = true;
    bool hidden = false;
    int metered = 0;  // meteredOverride
    int mac = 3;      // macRandomizationSetting
    std::string modifier = "com.android.sdksetup";
    // the other fields connect-network saves anew, at the command's values
    std::string bssid = "null";
    std::string carrier_id = "-1";
    std::string flags = "shared trusted";
    std::string connect_choice;  // none
    std::string allowlist = "bssidAllowlist unset";
    bool dhcp_hostname = true;
    bool wifi7 = true;
};

// The lines of dumpsys wifi that kWifiSavedNetworks keeps (API 37.0 r6's,
// shortened): the Wi-Fi's state, the configured networks with AndroidWifi
std::string saved_networks(const WifiConfig& c, const std::string& state = "enabled")
{
    const bool disabled = c.status != "NETWORK_SELECTION_ENABLED";
    std::string s = state.empty() ? "" : "Wi-Fi is " + state + "\n";
    s += "WifiConfigManager - Configured networks Begin ----\n";
    s += std::string(disabled ? "- DSBLE " : "* ") + "ID: 0 SSID: \"AndroidWifi\" PROVIDER-NAME: null BSSID: " +
         c.bssid + " FQDN: null HOME-PROVIDER-NETWORK: false PRIO: 0 HIDDEN: " + (c.hidden ? "true" : "false") +
         " PMF: false CarrierId: " + c.carrier_id +
         " SubscriptionId: -1 SubscriptionGroup: null Currently Connected: true User Selected: false\n";
    s += " NetworkSelectionStatus " + c.status + "\n";
    if (!c.reason.empty()) s += " mNetworkSelectionDisableReason " + c.reason + "\n" + c.reason + " counter:1\n";
    if (!c.connect_choice.empty()) s += " connect choice: " + c.connect_choice + " connect choice rssi: -50";
    s += " hasEverConnected: true\n hasNeverDetectedCaptivePortal: true\n hasEverValidatedInternetAccess: false\n";
    s += " mCandidateSecurityParams: null mLastUsedSecurityParams: null " + c.flags + "\n";
    if (c.metered) s += " meteredOverride " + std::to_string(c.metered) + "\n";
    s += " macRandomizationSetting: " + std::to_string(c.mac) + "\n mRandomizedMacAddress: 02:00:00:00:00:00\n";
    s += std::string(" mIsSendDhcpHostnameEnabled: ") + (c.dhcp_hostname ? "true" : "false") +
         "\n deletionPriority: 0\n KeyMgmt: NONE Protocols: WPA RSN\n";
    s += "IP config:\nIP assignment: DHCP\nProxy settings: NONE\n";
    s += " cuid=10128 cname=com.android.sdksetup luid=10128 lname=" + c.modifier +
         " lcuid=10128 allowAutojoin=" + (c.autojoin ? "true" : "false") +
         " mAllowedAutoJoinInAdvancedProtection=true noInternetAccessExpected=false mostRecentlyConnected=true \n";
    s += "numRebootsSinceLastUse: 0\n" + c.allowlist + "\nvendorData unset\nIsDppConfigurator: true\n";
    s += std::string(" setWifi7Enabled=") + (c.wifi7 ? "true" : "false") + "\n mIsAllowedToUpdateByOtherUsers=true\n";
    s += " mCreatorUserId=0\n\nWifiConfigManager - Configured networks End ----\n";
    return s;
}

std::string saved_networks(const std::string& status, const std::string& reason)
{
    WifiConfig c;
    c.status = status;
    c.reason = reason;
    return saved_networks(c);
}

const std::string kDisabledPermanently =
    saved_networks("NETWORK_SELECTION_PERMANENTLY_DISABLED", "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT");
const std::string kEnabled = saved_networks("NETWORK_SELECTION_ENABLED", "");

// The guest's Wi-Fi as the two commands see it (written out here, the
// oracle of the runtime's): the read gives the dump of its state and
// AndroidWifi; `cmd wifi connect-network AndroidWifi open [-m] [-d] [-h]
// [-r none|persistent|non_persistent|auto]` saves AndroidWifi anew from
// its arguments (the command's defaults: Auto-connect on, not hidden,
// metered detected automatically, MAC randomization auto, every other
// field at a new WifiConfiguration's value), enabled, the shell its last
// modifier
struct GuestWifi {
    WifiConfig config;
    std::string state = "enabled";
    bool read_fails = false;
    std::string connect_says;
    int connects = 0;
    std::vector<std::string> commands;

    bool connect(const std::string& command)
    {
        const std::string prefix = "cmd wifi connect-network AndroidWifi open";
        if (command.compare(0, prefix.size(), prefix) != 0) return false;
        WifiConfig fresh;
        fresh.status = "NETWORK_SELECTION_ENABLED";
        fresh.reason.clear();
        fresh.modifier = "android.uid.shell:2000";
        std::istringstream words(command.substr(prefix.size()));
        std::string w;
        while (words >> w) {
            if (w == "-m") {
                fresh.metered = 1;
            } else if (w == "-d") {
                fresh.autojoin = false;
            } else if (w == "-h") {
                fresh.hidden = true;
            } else if (w == "-r" && words >> w) {
                const char* schemes[] = {"none", "persistent", "non_persistent", "auto"};
                fresh.mac = -1;
                for (int i = 0; i < 4; i++)
                    if (w == schemes[i]) fresh.mac = i;
                if (fresh.mac < 0) return false;
            } else {
                return false;
            }
        }
        config = fresh;
        connects++;
        return true;
    }
    bool shell(const std::string& command, std::string* out, std::string* why)
    {
        commands.push_back(command);
        if (command == kWifiSavedNetworks) {
            if (read_fails) {
                *why = "no answer within 60000 ms";
                return false;
            }
            *out = saved_networks(config, state);
            return true;
        }
        if (connect(command)) {
            *out = connect_says;
            return true;
        }
        *why = "an unexpected command";
        return false;
    }
    WifiRejoin boot(bool recheck, const std::function<bool()>& wait = [] { return true; })
    {
        commands.clear();
        return rejoin_wifi_if_disabled(
            [this](const std::string& c, std::string* o, std::string* w) { return shell(c, o, w); }, recheck, wait);
    }
    void disable()
    {
        config.status = WifiConfig().status;
        config.reason = WifiConfig().reason;
    }
};

}  // namespace

TEST(messages_framed_as_adb_frames_them)
{
    const adb::Message m{adb::kOpen, 1, 0, std::string("shell:id\0", 9)};
    CHECK(adb::encode(m) == frame(adb::kOpen, 1, 0, m.data));
    CHECK(adb::encode({adb::kOkay, 7, 1, {}}) == frame(adb::kOkay, 7, 1, ""));
    // a stream of three messages, fed a byte at a time and all at once
    const std::string stream = frame(adb::kCnxn, adb::kVersion, 4096, "device::\0") +
                               frame(adb::kWrte, 7, 1, std::string(5000, 'z')) + frame(adb::kClse, 7, 1, "");
    for (size_t step : {size_t{1}, size_t{7}, stream.size()}) {
        adb::Reader r;
        std::vector<adb::Message> got;
        for (size_t i = 0; i < stream.size(); i += step) {
            r.feed(reinterpret_cast<const uint8_t*>(stream.data() + i), std::min(step, stream.size() - i));
            for (auto& x : parse_all(r)) got.push_back(x);
        }
        REQUIRE(got.size() == 3u);
        CHECK(got[0].command == adb::kCnxn && got[0].arg0 == adb::kVersion && got[0].arg1 == 4096u);
        CHECK(got[1].command == adb::kWrte && got[1].data == std::string(5000, 'z'));
        CHECK(got[2].command == adb::kClse && got[2].arg0 == 7u && got[2].arg1 == 1u && got[2].data.empty());
        CHECK(!r.bad());
    }
    // a bad magic, a payload over the maximum: the stream is bad
    std::string bad = frame(adb::kOkay, 1, 2, "");
    bad[20] ^= 1;
    adb::Reader r1;
    r1.feed(reinterpret_cast<const uint8_t*>(bad.data()), bad.size());
    CHECK(parse_all(r1).empty() && r1.bad());
    std::string big = le32(adb::kWrte) + le32(1) + le32(1) + le32(adb::kMaxPayload + 1) + le32(0) +
                      le32(adb::kWrte ^ 0xffffffffu);
    adb::Reader r2;
    r2.feed(reinterpret_cast<const uint8_t*>(big.data()), big.size());
    CHECK(parse_all(r2).empty() && r2.bad());
}

TEST(shell_session_replies)
{
    adb::ShellSession s("settings get system vibrate_input_devices");
    const auto first = s.start();
    REQUIRE(first.size() == 1u);
    CHECK(first[0].command == adb::kCnxn && first[0].arg0 == adb::kVersion && first[0].data == std::string("host::\0", 7));
    auto r = s.on_message({adb::kCnxn, adb::kVersion, 4096, "device::"});
    REQUIRE(r.size() == 1u);
    CHECK(r[0].command == adb::kOpen && r[0].arg0 == 1u &&
          r[0].data == std::string("shell:settings get system vibrate_input_devices\0", 48));
    CHECK(s.on_message({adb::kCnxn, adb::kVersion, 4096, "device::"}).empty());  // once
    CHECK(s.on_message({adb::kOkay, 9, 1, {}}).empty());
    r = s.on_message({adb::kWrte, 9, 1, "1"});
    REQUIRE(r.size() == 1u);
    CHECK(r[0].command == adb::kOkay && r[0].arg0 == 1u && r[0].arg1 == 9u);
    CHECK(s.on_message({adb::kWrte, 9, 2, "other stream"}).empty());
    r = s.on_message({adb::kWrte, 9, 1, "\n"});
    REQUIRE(r.size() == 1u);
    r = s.on_message({adb::kClse, 9, 1, {}});
    REQUIRE(r.size() == 1u);
    CHECK(r[0].command == adb::kClse && r[0].arg0 == 1u && r[0].arg1 == 9u);
    CHECK(s.done() && !s.failed() && s.output() == "1\n");
    // authentication wanted, a stream refused
    adb::ShellSession a("id");
    a.start();
    a.on_message({adb::kAuth, 1, 0, "token"});
    CHECK(a.failed() && a.error().find("authentication") != std::string::npos);
    adb::ShellSession b("id");
    b.start();
    b.on_message({adb::kCnxn, adb::kVersion, 4096, "device::"});
    b.on_message({adb::kClse, 0, 1, {}});
    CHECK(b.failed() && !b.done());
}

TEST(shell_over_the_guest_vsock)
{
    Rig rig;
    std::atomic<bool> cancel{false};
    {
        // no driver yet: at once
        Result res;
        FakeAdbd adbd;
        run_shell(rig, adbd, std::chrono::milliseconds(2000), cancel, res, std::chrono::milliseconds::max(), false);
        CHECK(!res.ok && res.why.find("not live") != std::string::npos && res.seconds < 0.5);
    }
    REQUIRE(rig.g.probe());
    {
        Result res;
        FakeAdbd adbd;
        run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res);
        CHECK(res.ok);
        CHECK(res.output == "1\n");
        CHECK(adbd.command == std::string("shell:settings get system vibrate_input_devices\0", 48));
        CHECK(adbd.host_closed_stream);
        CHECK(adbd.host_shutdown);  // the connection closed after it
        if (!res.ok) std::fprintf(stderr, "guest_shell: %s\n", res.why.c_str());
    }
    for (FakeAdbd::Mode mode : {FakeAdbd::Mode::RefuseConnect, FakeAdbd::Mode::RefuseStream, FakeAdbd::Mode::Auth}) {
        Result res;
        FakeAdbd adbd;
        adbd.mode = mode;
        run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res);
        CHECK(!res.ok && res.seconds < 5);
        std::fprintf(stderr, "refused (mode %d): %s\n", static_cast<int>(mode), res.why.c_str());
    }
    {
        // a guest that never answers: the timeout
        Result res;
        FakeAdbd adbd;
        adbd.mode = FakeAdbd::Mode::Silent;
        run_shell(rig, adbd, std::chrono::milliseconds(600), cancel, res);
        CHECK(!res.ok && res.why.find("no answer within 600 ms") != std::string::npos);
        CHECK(res.seconds >= 0.55 && res.seconds < 2);
    }
    {
        // a cancel while it waits: within a slice
        Result res;
        FakeAdbd adbd;
        adbd.mode = FakeAdbd::Mode::Silent;
        run_shell(rig, adbd, std::chrono::milliseconds(30000), cancel, res, std::chrono::milliseconds(300));
        CHECK(!res.ok && res.why == "cancelled");
        CHECK(res.seconds < 1.5);
    }
}

TEST(settings_table)
{
    using W = GuestSettingSpec::Write;
    auto keys = [](const std::vector<GuestSettingSpec>& t) {
        std::vector<std::string> out;
        for (const auto& s : t) out.push_back(std::string(s.ns) + " " + s.key + " " + s.value);
        return out;
    };
    // the captive portal mode with the host's network, first; the
    // vibration's with the host's vibrate
    CHECK(keys(guest_settings_for(true, true)) ==
          std::vector<std::string>({"global captive_portal_mode 0", "system vibrate_input_devices 1"}));
    CHECK(keys(guest_settings_for(true, false)) == std::vector<std::string>({"global captive_portal_mode 0"}));
    CHECK(keys(guest_settings_for(false, true)) == std::vector<std::string>({"system vibrate_input_devices 1"}));
    CHECK(guest_settings_for(false, false).empty());
    CHECK(kCaptivePortalMode.write == W::Unset && kVibrateInputDevices.write == W::Unset);
    // the commands
    CHECK(setting_get_command(kCaptivePortalMode) == "settings get global captive_portal_mode");
    CHECK(setting_put_command(kCaptivePortalMode) ==
          "settings put global captive_portal_mode 0 && settings get global captive_portal_mode");
    CHECK(setting_get_command(kVibrateInputDevices) == "settings get system vibrate_input_devices");
    CHECK(setting_put_command(kVibrateInputDevices) ==
          "settings put system vibrate_input_devices 1 && settings get system vibrate_input_devices");
}

TEST(setting_differs_by_its_rule)
{
    // Differs: anything but the value (never set, Android's prompt 1, its
    // avoid 2)
    constexpr GuestSettingSpec kDiffers{"global", "captive_portal_mode", "0", GuestSettingSpec::Write::Differs};
    for (const char* v : {"null", "1", "2", "00"}) CHECK(setting_differs(kDiffers, v));
    CHECK(!setting_differs(kDiffers, "0"));
    // Unset: only a name never set; a value the guest has (a user's 0, a
    // user's mode 1) is kept
    for (const GuestSettingSpec& spec : {kVibrateInputDevices, kCaptivePortalMode}) {
        CHECK(setting_differs(spec, "null"));
        for (const char* v : {"1", "0", "2"}) CHECK(!setting_differs(spec, v));
    }
}

TEST(vibrate_setting_once_per_data)
{
    using Outcome = GuestSetting::Outcome;
    VibrateSetting guest;
    // fresh data: read, set, read back
    GuestSetting r = guest.boot();
    CHECK(r.outcome == Outcome::Set && r.detail == "null");
    CHECK(guest.value == "1");
    CHECK(guest.commands == std::vector<std::string>({guest.get(), guest.put("1")}));
    // the next boot of the same data: read only, kept
    r = guest.boot();
    CHECK(r.outcome == Outcome::Kept && r.detail == "1");
    CHECK(guest.commands == std::vector<std::string>({guest.get()}));
    // the user turned it off: kept at 0, boot after boot
    guest.value = "0";
    for (int i = 0; i < 2; i++) {
        r = guest.boot();
        CHECK(r.outcome == Outcome::Kept && r.detail == "0");
        CHECK(guest.value == "0" && guest.commands.size() == 1u);
    }
    // a data reset (the settings start over): set again
    guest.value = "null";
    r = guest.boot();
    CHECK(r.outcome == Outcome::Set && guest.value == "1");
    // the get does not run: nothing set, the next boot tries again
    VibrateSetting failing;
    failing.get_fails = true;
    r = failing.boot();
    CHECK(r.outcome == Outcome::Failed && r.detail.find("reading it: no answer") == 0);
    CHECK(failing.value == "null" && failing.commands.size() == 1u);
    failing.get_fails = false;
    r = failing.boot();
    CHECK(r.outcome == Outcome::Set && failing.value == "1");
    // the put fails (settings' error on the shell's output): failed
    VibrateSetting refused;
    refused.put_says = "Error: permission denied\n";
    r = refused.boot();
    CHECK(r.outcome == Outcome::Failed && r.detail.find("setting it gave 'Error") == 0);
    CHECK(refused.value == "null");
    // output that is not one value: nothing set
    for (const char* says : {"", "\n", "1\n0\n", "cmd: Can't find service: settings\nnull\n"}) {
        VibrateSetting odd;
        odd.get_says = says;
        r = odd.boot();
        CHECK(r.outcome == Outcome::Failed && odd.commands.size() == 1u && odd.value == "null");
    }
}

TEST(captive_portal_mode_once_per_data)
{
    using Outcome = GuestSetting::Outcome;
    CaptivePortalSetting guest;
    // fresh data (Android's default, the prompt mode, unset): set to 0
    GuestSetting r = guest.boot();
    CHECK(r.outcome == Outcome::Set && r.detail == "null" && guest.value == "0");
    CHECK(guest.commands == std::vector<std::string>({guest.get(), guest.put("0")}));
    // the next boot: read only, nothing written
    r = guest.boot();
    CHECK(r.outcome == Outcome::Kept && r.detail == "0");
    CHECK(guest.commands == std::vector<std::string>({guest.get()}));
    // set to another mode since (a user's 1): kept, boot after boot
    guest.value = "1";
    for (int i = 0; i < 2; i++) {
        r = guest.boot();
        CHECK(r.outcome == Outcome::Kept && r.detail == "1" && guest.value == "1");
        CHECK(guest.commands == std::vector<std::string>({guest.get()}));
    }
    // a data reset: set again
    guest.value = "null";
    r = guest.boot();
    CHECK(r.outcome == Outcome::Set && guest.value == "0");
    // a read-back that is not 0: failed; one that is not one value: no write
    CaptivePortalSetting refused;
    refused.put_says = "Security exception: no WRITE_SECURE_SETTINGS\n";
    r = refused.boot();
    CHECK(r.outcome == Outcome::Failed && r.detail.find("setting it gave 'Security") == 0);
    CaptivePortalSetting odd;
    odd.get_says = "0\n1\n";
    r = odd.boot();
    CHECK(r.outcome == Outcome::Failed && odd.commands.size() == 1u);
}

TEST(settings_over_the_guest_vsock)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    for (const GuestSettingSpec& spec : guest_settings_for(true, true)) {
        std::string value = "null";
        std::vector<std::string> opened;
        // each command on its own connection, as guest_shell() makes them,
        // answered by the guest's settings
        auto shell = [&](const std::string& command, std::string* out, std::string* why) {
            Result res;
            FakeAdbd adbd;
            if (command == setting_put_command(spec)) value = spec.value;
            adbd.output = value + "\n";
            run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(),
                      true, command);
            opened.push_back(adbd.command);
            *out = res.output;
            *why = res.why;
            return res.ok;
        };
        GuestSetting r = ensure_guest_setting(shell, spec);
        CHECK(r.outcome == GuestSetting::Outcome::Set);
        REQUIRE(opened.size() == 2u);
        CHECK(opened[0] == "shell:" + setting_get_command(spec) + std::string(1, '\0'));
        CHECK(opened[1] == "shell:" + setting_put_command(spec) + std::string(1, '\0'));
        opened.clear();
        r = ensure_guest_setting(shell, spec);
        CHECK(r.outcome == GuestSetting::Outcome::Kept && r.detail == spec.value && opened.size() == 1u);
        if (r.outcome == GuestSetting::Outcome::Failed) std::fprintf(stderr, "%s: %s\n", spec.key, r.detail.c_str());
    }
}

TEST(wifi_disabled_for_no_internet_in_the_saved_networks)
{
    CHECK(wifi_disabled_for_no_internet(kDisabledPermanently) == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT");
    CHECK(wifi_disabled_for_no_internet(saved_networks("NETWORK_SELECTION_TEMPORARY_DISABLED",
                                                       "NETWORK_SELECTION_DISABLED_NO_INTERNET_TEMPORARY")) ==
          "NETWORK_SELECTION_DISABLED_NO_INTERNET_TEMPORARY");
    // in the whole dump, with CRLF line ends, among other sections
    std::string crlf;
    for (char c : "Dump of WifiConfigManager\n" + kDisabledPermanently + "WifiConfigManager - ConfigurationMap Begin\n") {
        if (c == '\n') crlf += '\r';
        crlf += c;
    }
    CHECK(wifi_disabled_for_no_internet(crlf) == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT");
    // enabled (the current network), disabled for another reason
    CHECK(wifi_disabled_for_no_internet(kEnabled).empty());
    CHECK(wifi_disabled_for_no_internet(saved_networks("NETWORK_SELECTION_PERMANENTLY_DISABLED",
                                                       "NETWORK_SELECTION_DISABLED_BY_WIFI_MANAGER"))
              .empty());
    // another network disabled; AndroidWifi after it enabled; a name that
    // only starts like it
    std::string two = kDisabledPermanently;
    two.replace(two.find("\"AndroidWifi\""), 13, "\"Cafe\"");
    CHECK(wifi_disabled_for_no_internet(two).empty());
    std::string both = two;
    both.insert(both.find("WifiConfigManager - Configured networks End"),
                "ID: 1 SSID: \"AndroidWifi\" PROVIDER-NAME: null\n NetworkSelectionStatus NETWORK_SELECTION_ENABLED\n");
    CHECK(wifi_disabled_for_no_internet(both).empty());
    std::string longer = kDisabledPermanently;
    longer.replace(longer.find("\"AndroidWifi\""), 13, "\"AndroidWifi2\"");
    CHECK(wifi_disabled_for_no_internet(longer).empty());
    CHECK(wifi_disabled_for_no_internet(longer, "AndroidWifi2") == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT");
    // the same lines outside the configured networks' block (the
    // configuration map's copy), or no block at all
    std::string outside = "WifiConfigManager - Configured networks Begin ----\n"
                          "WifiConfigManager - Configured networks End ----\nmPerId={0=" +
                          kDisabledPermanently.substr(kDisabledPermanently.find("- DSBLE"));
    CHECK(wifi_disabled_for_no_internet(outside).empty());
    CHECK(wifi_disabled_for_no_internet("").empty());
    CHECK(wifi_disabled_for_no_internet("Wi-Fi is disabled\n").empty());
}

TEST(saved_wifi_network_fields)
{
    // the lines as API 37.0 r6 dumps them: the state, the choices
    WifiConfig c;
    c.autojoin = false;
    c.hidden = true;
    c.metered = 1;
    c.mac = 0;
    std::string dump = saved_networks(c, "enabled");
    SavedWifiNetwork n = saved_wifi_network(dump);
    CHECK(n.saved && n.disabled_for == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT");
    CHECK(n.autojoin == false && n.hidden == true && n.metered_override == 1 && n.mac_randomization == 0);
    CHECK(wifi_state(dump) == "enabled");
    n = saved_wifi_network(kEnabled);
    CHECK(n.saved && n.disabled_for.empty());
    CHECK(n.autojoin == true && n.hidden == false && n.metered_override == 0 && n.mac_randomization == 3);
    // the state: the line's word, none without the line
    CHECK(wifi_state(saved_networks(c, "disabled")) == "disabled");
    CHECK(wifi_state(saved_networks(c, "")).empty());
    CHECK(wifi_state("Wi-Fi is enabled\r\n") == "enabled");
    // another network's choices are not AndroidWifi's; nor are a second
    // AndroidWifi's
    std::string other = saved_networks(c);
    other.replace(other.find("\"AndroidWifi\""), 13, "\"Cafe\"");
    n = saved_wifi_network(other);
    CHECK(!n.saved && !n.autojoin && !n.hidden && n.metered_override == 0 && !n.mac_randomization);
    std::string twice = kEnabled;
    const std::string block = saved_networks(c);
    const size_t from = block.find("- DSBLE ");
    twice.insert(twice.find("WifiConfigManager - Configured networks End"),
                 block.substr(from, block.find("WifiConfigManager - Configured networks End") - from));
    n = saved_wifi_network(twice);
    CHECK(n.disabled_for.empty() && n.autojoin == true && n.mac_randomization == 3);
    // lines it does not know: not shown
    std::string odd = kDisabledPermanently;
    odd.replace(odd.find("allowAutojoin=true"), 18, "allowAutojoin=maybe");
    odd.replace(odd.find("macRandomizationSetting: 3"), 26, "macRandomizationSetting: 12");
    n = saved_wifi_network(odd);
    CHECK(!n.autojoin && !n.mac_randomization && n.hidden == false);
}

TEST(wifi_join_keeps_the_networks_choices)
{
    using Outcome = WifiRejoin::Outcome;
    // the defaults: -r auto only
    GuestWifi wifi;
    WifiRejoin r = wifi.boot(false);
    CHECK(r.outcome == Outcome::Rejoined && r.command == "cmd wifi connect-network AndroidWifi open -r auto");
    // metered, hidden, the device's MAC: carried, kept
    GuestWifi chosen;
    chosen.config.metered = 1;
    chosen.config.hidden = true;
    chosen.config.mac = 0;
    r = chosen.boot(false);
    CHECK(r.outcome == Outcome::Rejoined && r.command == "cmd wifi connect-network AndroidWifi open -m -h -r none");
    CHECK(chosen.connects == 1 && chosen.config.status == "NETWORK_SELECTION_ENABLED");
    CHECK(chosen.config.metered == 1 && chosen.config.hidden && chosen.config.mac == 0 && chosen.config.autojoin);
    const char* schemes[] = {"none", "persistent", "non_persistent", "auto"};
    for (int m = 0; m < 4; m++) {
        GuestWifi mac;
        mac.config.mac = m;
        r = mac.boot(false);
        CHECK(r.outcome == Outcome::Rejoined && mac.config.mac == m);
        CHECK(r.command == std::string("cmd wifi connect-network AndroidWifi open -r ") + schemes[m]);
    }
    // the user's Auto-connect off: left disabled, unchanged (the join would
    // override it)
    GuestWifi manual;
    manual.config.autojoin = false;
    manual.config.metered = 1;
    r = manual.boot(false);
    CHECK(r.outcome == Outcome::Left && r.command.empty());
    CHECK(r.detail == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT; its Auto-connect is off");
    CHECK(manual.connects == 0 && manual.commands == std::vector<std::string>({kWifiSavedNetworks}));
    CHECK(!manual.config.autojoin && manual.config.metered == 1 && manual.config.modifier == "com.android.sdksetup");
    // unmetered: no option keeps it, left
    GuestWifi unmetered;
    unmetered.config.metered = 2;
    r = unmetered.boot(false);
    CHECK(r.outcome == Outcome::Left && r.detail.find("treated as unmetered") != std::string::npos);
    CHECK(unmetered.connects == 0 && unmetered.config.metered == 2);
    // a choice the dump does not show: left
    SavedWifiNetwork n = saved_wifi_network(kDisabledPermanently);
    std::string why;
    CHECK(!wifi_connect_command(n, &why).empty());
    for (int field = 0; field < 3; field++) {
        SavedWifiNetwork missing = n;
        if (field == 0) missing.autojoin.reset();
        if (field == 1) missing.hidden.reset();
        if (field == 2) missing.mac_randomization.reset();
        why.clear();
        CHECK(wifi_connect_command(missing, &why).empty() && why.find("not in the dump") != std::string::npos);
    }
    n.metered_override = -1;
    CHECK(wifi_connect_command(n, &why).empty() && why.find("meteredOverride") != std::string::npos);
}

// The lines kWifiSavedNetworks kept of an API 37.0 r6 guest's dumpsys
// wifi (its Wi-Fi joined and validated; trailing spaces dropped, the
// randomized MAC address a placeholder)
const char* const kApi37SavedNetworks = R"(Wi-Fi is enabled
WifiConfigManager - Configured networks Begin ----
* ID: 0 SSID: "AndroidWifi" PROVIDER-NAME: null BSSID: null FQDN: null HOME-PROVIDER-NETWORK: false PRIO: 0 HIDDEN: false PMF: false CarrierId: -1 SubscriptionId: -1 SubscriptionGroup: null Currently Connected: true User Selected: false
 NetworkSelectionStatus NETWORK_SELECTION_ENABLED
 hasEverConnected: true
 hasNeverDetectedCaptivePortal: true
 hasEverValidatedInternetAccess: true
 mCandidateSecurityParams: Security Parameters:
 Type: 0
 Enabled: true
 KeyMgmt: NONE
 Protocols: WPA RSN
 AuthAlgorithms:
 PairwiseCiphers:
 GroupCiphers:
 GroupMgmtCiphers:
 SuiteBCiphers:
 RequirePmf: false
 IsAddedByAutoUpgrade: false
 IsSaeH2eOnlyMode: false
 IsSaePkOnlyMode: false
 mLastUsedSecurityParams: Security Parameters:
 Type: 0
 Enabled: true
 KeyMgmt: NONE
 Protocols: WPA RSN
 AuthAlgorithms:
 PairwiseCiphers:
 GroupCiphers:
 GroupMgmtCiphers:
 SuiteBCiphers:
 RequirePmf: false
 IsAddedByAutoUpgrade: false
 IsSaeH2eOnlyMode: false
 IsSaePkOnlyMode: false
 numAssociation 1
 validatedInternetAccess shared trusted
 macRandomizationSetting: 3
 mRandomizedMacAddress: 02:00:00:00:00:00
 randomizedMacExpirationTimeMs: 2026-11-26T10:11:01.536
 randomizedMacLastModifiedTimeMs: <none>
 persistentMacRandomizationSeed: 0
 mIsSendDhcpHostnameEnabled: true
 deletionPriority: 0
 KeyMgmt: NONE Protocols: WPA RSN
 AuthAlgorithms:
 PairwiseCiphers:
 GroupCiphers:
 GroupMgmtCiphers:
 SuiteBCiphers:
 PSK/SAE:
SecurityParams List:
Security Parameters:
 Type: 0
 Enabled: true
 KeyMgmt: NONE
 Protocols: WPA RSN
 AuthAlgorithms:
 PairwiseCiphers:
 GroupCiphers:
 GroupMgmtCiphers:
 SuiteBCiphers:
 RequirePmf: false
 IsAddedByAutoUpgrade: false
 IsSaeH2eOnlyMode: false
 IsSaePkOnlyMode: false
Security Parameters:
 Type: 6
 Enabled: true
 KeyMgmt: OWE
 Protocols: RSN
 AuthAlgorithms:
 PairwiseCiphers: CCMP GCMP_256 GCMP_128
 GroupCiphers: CCMP GCMP_256 GCMP_128
 GroupMgmtCiphers:
 SuiteBCiphers:
 RequirePmf: true
 IsAddedByAutoUpgrade: true
 IsSaeH2eOnlyMode: false
 IsSaePkOnlyMode: false

Enterprise config:
 ocsp: 0
 trust_on_first_use: false
 user_approve_no_ca_cert: false
 selected_rcoi: 0
 minimum_tls_version: 0
 enable_conservative_peer_mode: false
 tofu_dialog_state: 0
 tofu_connection_state: 0
IP config:
IP assignment: DHCP
Proxy settings: NONE
 cuid=10128 cname=com.android.sdksetup luid=2000 lname=android.uid.shell:2000 lcuid=2000 allowAutojoin=true mAllowedAutoJoinInAdvancedProtection=true noInternetAccessExpected=false mostRecentlyConnected=true
lastConnected: 2026-11-25T10:11:01.794

numRebootsSinceLastUse: 0
recentFailure: Association Rejection code: 0, last update time: 0
bssidAllowlist unset
vendorData unset
IsDppConfigurator: true
HasEncryptedPreSharedKey: false
 setWifi7Enabled=true
 mIsAllowedToUpdateByOtherUsers=true
 mCreatorUserId=0

WifiConfigManager - Configured networks End ----
)";

TEST(saved_wifi_network_in_api_37s_dump)
{
    SavedWifiNetwork n = saved_wifi_network(kApi37SavedNetworks);
    CHECK(wifi_state(kApi37SavedNetworks) == "enabled");
    CHECK(n.saved && n.disabled_for.empty());
    CHECK(n.autojoin == true && n.hidden == false && n.metered_override == 0 && n.mac_randomization == 3);
    CHECK(n.other_field == std::string());
    std::string why;
    CHECK(wifi_connect_command(n, &why) == "cmd wifi connect-network AndroidWifi open -r auto");
    // disabled for no internet, as Android shows it
    std::string disabled = kApi37SavedNetworks;
    const std::string status = " NetworkSelectionStatus NETWORK_SELECTION_ENABLED\n";
    disabled.replace(disabled.find(status), status.size(),
                     " NetworkSelectionStatus NETWORK_SELECTION_PERMANENTLY_DISABLED\n"
                     " mNetworkSelectionDisableReason NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT\n"
                     "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT counter:1\n");
    n = saved_wifi_network(disabled);
    CHECK(n.disabled_for == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT" && n.other_field == std::string());
    // a field the command saves anew, changed: named
    std::string dhcp = kApi37SavedNetworks;
    dhcp.replace(dhcp.find("mIsSendDhcpHostnameEnabled: true"), 32, "mIsSendDhcpHostnameEnabled: false");
    CHECK(saved_wifi_network(dhcp).other_field == std::string("mIsSendDhcpHostnameEnabled: false"));
}

TEST(wifi_join_changes_nothing_else)
{
    using Outcome = WifiRejoin::Outcome;
    // the command's values: joined; the join changes only the status and
    // the last modifier (the model saves every other field anew)
    GuestWifi plain;
    plain.config.flags = "validatedInternetAccess shared trusted";
    WifiConfig before = plain.config;
    CHECK(plain.boot(false).outcome == Outcome::Rejoined);
    CHECK(plain.config.bssid == before.bssid && plain.config.carrier_id == before.carrier_id &&
          plain.config.connect_choice.empty() && plain.config.allowlist == before.allowlist &&
          plain.config.dhcp_hostname && plain.config.wifi7 && plain.config.autojoin && plain.config.mac == 3);
    // each field with another value: left disabled, unchanged, the field
    // named
    struct Case {
        void (*set)(WifiConfig&);
        const char* named;
    };
    const Case cases[] = {
        {[](WifiConfig& c) { c.bssid = "02:15:b2:00:00:01"; }, "BSSID: 02:15:b2:00:00:01"},
        {[](WifiConfig& c) { c.carrier_id = "1"; }, "CarrierId: 1"},
        {[](WifiConfig& c) { c.flags = "shared trusted restricted"; }, "restricted"},
        {[](WifiConfig& c) { c.flags = "validatedInternetAccess shared trusted meteredHint"; }, "meteredHint"},
        {[](WifiConfig& c) { c.flags = "shared"; }, "not trusted"},
        {[](WifiConfig& c) { c.connect_choice = "\"Cafe\"NONE"; }, "connect choice: \"Cafe\"NONE"},
        {[](WifiConfig& c) { c.allowlist = "bssidAllowList: [02:15:b2:00:00:01, ]"; },
         "bssidAllowlist [02:15:b2:00:00:01, ]"},
        {[](WifiConfig& c) { c.dhcp_hostname = false; }, "mIsSendDhcpHostnameEnabled: false"},
        {[](WifiConfig& c) { c.wifi7 = false; }, "setWifi7Enabled=false"},
    };
    for (const Case& k : cases) {
        GuestWifi wifi;
        k.set(wifi.config);
        const std::string dump = saved_networks(wifi.config);
        const WifiRejoin r = wifi.boot(false);
        CHECK(r.outcome == Outcome::Left && wifi.connects == 0);
        CHECK(r.detail ==
              std::string("NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT; connect-network would reset its ") +
                  k.named);
        CHECK(saved_networks(wifi.config) == dump && wifi.commands.size() == 1u);
    }
    // a line of theirs missing: left
    for (const char* line : {" setWifi7Enabled=true\n", "bssidAllowlist unset\n", " mIsSendDhcpHostnameEnabled: true\n",
                             " CarrierId: -1"}) {
        std::string dump = kDisabledPermanently;
        const size_t at = dump.find(line);
        CHECK(at != std::string::npos);
        dump.erase(at, std::strlen(line));
        std::string why;
        CHECK(!saved_wifi_network(dump).other_field);
        CHECK(wifi_connect_command(saved_wifi_network(dump), &why).empty() &&
              why.find("not in the dump") != std::string::npos);
    }
}

TEST(wifi_left_while_the_wifi_is_off)
{
    using Outcome = WifiRejoin::Outcome;
    // the user turned the guest's Wi-Fi off: read only, left disabled
    GuestWifi wifi;
    wifi.state = "disabled";
    WifiRejoin r = wifi.boot(false);
    CHECK(r.outcome == Outcome::Left);
    CHECK(r.detail == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT; the guest's Wi-Fi is disabled");
    CHECK(wifi.connects == 0 && wifi.commands == std::vector<std::string>({kWifiSavedNetworks}));
    CHECK(wifi.config.status == "NETWORK_SELECTION_PERMANENTLY_DISABLED" &&
          wifi.config.modifier == "com.android.sdksetup");
    // a later boot (also its next ones) with the Wi-Fi on: joined again
    for (const char* state : {"disabling", "enabling"}) {
        wifi.state = state;
        CHECK(wifi.boot(false).outcome == Outcome::Left && wifi.connects == 0);
    }
    wifi.state = "enabled";
    CHECK(wifi.boot(false).outcome == Outcome::Rejoined && wifi.connects == 1);
    // no state in the dump: left
    GuestWifi unknown;
    unknown.state.clear();
    r = unknown.boot(false);
    CHECK(r.outcome == Outcome::Left && r.detail.find("in no state the dump shows") != std::string::npos);
    CHECK(unknown.connects == 0);
    // the recheck's read decides
    GuestWifi late;
    late.config.status = "NETWORK_SELECTION_ENABLED";
    late.config.reason.clear();
    r = late.boot(true, [&] {
        late.disable();
        late.state = "disabled";
        return true;
    });
    CHECK(r.outcome == Outcome::Left && late.connects == 0 && late.commands.size() == 2u);
}

TEST(wifi_joined_again_once)
{
    using Outcome = WifiRejoin::Outcome;
    const std::string connect = "cmd wifi connect-network AndroidWifi open -r auto";
    // disabled for no internet: read, joined again
    GuestWifi wifi;
    WifiRejoin r = wifi.boot(false);
    CHECK(r.outcome == Outcome::Rejoined && r.detail == "NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT");
    CHECK(r.command == connect && wifi.commands == std::vector<std::string>({kWifiSavedNetworks, connect}));
    CHECK(wifi.config.modifier == "android.uid.shell:2000");
    // the next boot: enabled, read only
    r = wifi.boot(false);
    CHECK(r.outcome == Outcome::Enabled && wifi.commands.size() == 1u && wifi.connects == 1);
    // disabled for no internet only for a while: joined again too
    GuestWifi temporary;
    temporary.config.status = "NETWORK_SELECTION_TEMPORARY_DISABLED";
    temporary.config.reason = "NETWORK_SELECTION_DISABLED_NO_INTERNET_TEMPORARY";
    r = temporary.boot(false);
    CHECK(r.outcome == Outcome::Rejoined && r.detail == "NETWORK_SELECTION_DISABLED_NO_INTERNET_TEMPORARY");
    // disabled for another reason: not this one's
    GuestWifi other;
    other.config.reason = "NETWORK_SELECTION_DISABLED_BY_WIFI_MANAGER";
    CHECK(other.boot(false).outcome == Outcome::Enabled && other.connects == 0);
    // the boot that wrote the mode: enabled at first, disabled by the
    // recheck (its validation saw the old mode): joined once
    GuestWifi late;
    late.config.status = "NETWORK_SELECTION_ENABLED";
    late.config.reason.clear();
    int waits = 0;
    r = late.boot(true, [&] {
        waits++;
        late.disable();
        return true;
    });
    CHECK(r.outcome == Outcome::Rejoined && waits == 1 && late.connects == 1);
    CHECK(late.commands == std::vector<std::string>({kWifiSavedNetworks, kWifiSavedNetworks, connect}));
    // ... enabled both times: no join; disabled at once: no recheck
    waits = 0;
    r = late.boot(true, [&] { return ++waits > 0; });
    CHECK(r.outcome == Outcome::Enabled && waits == 1 && late.commands.size() == 2u && late.connects == 1);
    GuestWifi first;
    waits = 0;
    r = first.boot(true, [&] { return ++waits > 0; });
    CHECK(r.outcome == Outcome::Rejoined && waits == 0 && first.commands.size() == 2u);
    // the run stops during the wait: nothing more
    GuestWifi stopped;
    stopped.config.status = "NETWORK_SELECTION_ENABLED";
    stopped.config.reason.clear();
    r = stopped.boot(true, [] { return false; });
    CHECK(r.outcome == Outcome::Failed && r.detail == "cancelled" && stopped.commands.size() == 1u);
    // the read fails: no join
    GuestWifi unread;
    unread.read_fails = true;
    r = unread.boot(false);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("reading the saved networks: no answer") == 0);
    CHECK(unread.connects == 0);
    // the join's output: its listener's success, or a failure
    GuestWifi initiated;
    initiated.connect_says = "Connection initiated \n";
    CHECK(initiated.boot(false).outcome == Outcome::Rejoined);
    GuestWifi refused;
    refused.connect_says = "Connection failed\n";
    r = refused.boot(false);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("gave 'Connection failed'") != std::string::npos);
}
