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
// a live driver it fails at once. guest_shell_stream(): a command that
// writes on (a logcat) gives each piece as it comes, ticks while it waits,
// is not ended by its open timeout once open, and ends at a cancel; once its
// on_tick wants no more ticks none comes, the output does, and a cancel ends
// it within its idle slice; one that never opens fails at its open timeout.
// A command longer than the guest's adbd's maximum payload is refused. The
// guest settings: the table a run keeps (the captive portal mode where the
// host gives a network, the Wi-Fi's uplink or the virtual SIM's mobile
// data (a SIM and eth0's network; one of the two alone is none), first;
// vibrate_input_devices where it vibrates),
// their commands and which values differ; each (ensure_guest_setting)
// against a model of the guest's settings across boots of one instance:
// vibrate_input_devices set to 1 on fresh data, kept at 1 and at a user's
// 0 (any decimal integer), set again after a data reset;
// captive_portal_mode set to 0 on fresh data, kept at 0 and at a user's 1,
// set again after a data reset; a failure or an answer that is neither
// "null" nor a decimal integer (the tool's error lines) sets nothing and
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
// dump; a failed read read again (3 tries, also the recheck's), a join
// sent once (not again after a failure or a lost answer); a network not
// among the saved ones, or a dump without their block, not joined and
// said so; and not after a cancel or 3 failed reads. The keyboard haptics
// overlay (ensure_haptics_overlay) against a model of the guest's packages
// and overlays across boots: fresh data gets the APK (decoded from the
// install command, byte for byte the embedded one), enabled and LatinIME's
// process stopped (am stop-app, never a force-stop, which makes Android
// choose the input method anew); the next boot keeps it, a user's disable is kept (also of an
// older version), an older enabled version and reset data are installed
// again; a later try of the job that sent the install (its answer lost,
// or its enable failed) enables it, a later boot keeps it disabled; a
// guest without LatinIME or
// whose LatinIME has another signer is skipped; a failed read, install or
// enable leaves it for the next try; and once over the vsock, the
// install's long OPEN whole. The guest's default overlays, the
// display cutout (guest_cutout.h): the boot property's list, the record,
// each run's plan (a check, overlays no longer named turned off, another
// userdata's record dropped), the command and its markers (also as a
// scripted adbd answers them), the overlays recorded after an answer (a
// change the overlay service refused tried again), when the guest boots
// once more. After the boot: the check's command (also run by the host's
// /bin/sh on API 33's and 34's dumps, whose status bar sources differ),
// its lines as a good and a bad boot give them (also over a scripted
// adbd), what is a miss, and
// the steps that follow (one repair at most, every path bounded, a repair
// command that did not run never taken for a repair); those steps over a
// run (run_verify: the commands it runs, its log lines; also over a
// scripted adbd, a connection per command), and after a restart of the
// guest's framework the wait for its window manager (await_framework).
// The two users of cmd overlay apart: the cutout's command run by the
// host's /bin/sh against a cmd overlay list with the keyboard haptics
// overlay beside the cutout's two, each enabled, disabled or absent,
// under each plan (a check, a turn-off, both): it changes and reports
// only the cutout's own overlays, and their record has only them; the
// haptics overlay's job against its model with the cutout's overlays in
// LatinIME's list in each state: the same outcome and commands as
// without them, none naming a cutout overlay or a disable. WebGPU in the
// guest's web views (ensure_webview_webgpu, keep_webview_webgpu) against
// a model of the guest's properties, WebView provider and command-line
// file: the state's lines (API 37.0 r6's dumpsys webviewupdate, another
// provider, none, dumpsys not answering, outputs that are not the read's);
// a missing file written at each start where it is missing (kept at the
// next boots, written again after a data reset or the user's removal),
// for WebView 143 to 145; a file there kept as it is with either value
// (another line, the line without its line ending or with more, an empty
// or long file, a directory, the same switch by hand with another first
// word); the switch off removes only the runtime's exact line (also where
// it would not be written, also without dumpsys), a user's file written
// between the read and the removal kept; nothing written where WebView
// reads no file (ro.debuggable not 1, a build type not userdebug or eng),
// for a WebView older than 143 (the API 33 to 35 images' 101, 113, 124)
// or of 146 or later, for none or a version without a number; a read, write or removal that does
// not answer or whose answer is lost, and a user's file between the read
// and the write (never written over), fail one try and the next does it;
// the job's tries bounded, ended by a stop or a success. The write and the
// removal also run by the host's /bin/sh on a scratch file.
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "guest_adb.h"
#include "guest_cutout.h"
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
    uint32_t max_payload = 4096;  // its CNXN's
    std::string output = "1\n";
    // the writes instead of output's two (the shell's way); keep_open: no
    // CLSE after the last (a command that runs on)
    std::vector<std::string> writes;
    bool keep_open = false;
    // when set: the output for the OPEN's command ("shell:<command>\0")
    std::function<std::string(const std::string&)> answer;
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
        while (g.take(vs::kOpShutdown, p) || g.take(vs::kOpRst, p))
            if (p.h.src_port == host_port) host_shutdown = true;  // not an earlier connection's
        const std::string bytes = g.take_data(host_port, vs::kAdbGuestPort);
        reader.feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        for (const adb::Message& m : parse_all(reader)) {
            if (mode == Mode::Silent) continue;
            if (m.command == adb::kCnxn) {
                if (mode == Mode::Auth) {
                    send(g, {adb::kAuth, 1, 0, std::string(20, 'x')});
                } else {
                    send(g, {adb::kCnxn, adb::kVersion, max_payload, std::string("device::ro.product.name=sdk;\0", 30)});
                }
            } else if (m.command == adb::kOpen) {
                command = m.data;
                if (answer) output = answer(command);
                if (mode == Mode::RefuseStream) {
                    send(g, {adb::kClse, 0, m.arg0, {}});
                    continue;
                }
                send(g, {adb::kOkay, 7, m.arg0, {}});
                if (writes.empty()) {
                    // the output in two writes, the shell's way
                    writes.push_back(output.substr(0, 1));
                    if (output.size() > 1) writes.push_back(output.substr(1));
                }
                send(g, {adb::kWrte, 7, m.arg0, writes[0]});
                written_ = 1;
            } else if (m.command == adb::kOkay && m.arg1 == 7) {
                if (written_ < writes.size()) {
                    send(g, {adb::kWrte, 7, m.arg0, writes[written_++]});
                } else if (!closed_ && !keep_open) {
                    closed_ = true;
                    send(g, {adb::kClse, 7, m.arg0, {}});
                } else {
                    all_taken = true;
                }
            } else if (m.command == adb::kClse && m.arg1 == 7) {
                host_closed_stream = true;
            }
        }
        return host_shutdown;
    }

    bool all_taken = false;  // the host took the last write (keep_open)

private:
    size_t written_ = 0;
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
    bool read_fails = false;   // every read
    int reads_failing = 0;     // the next reads that fail
    bool forgotten = false;    // AndroidWifi not among the saved networks
    bool no_block = false;     // a dump without WifiConfigManager's block
    std::string connect_says;
    bool connect_fails = false;  // the join ran, its answer lost
    int connects = 0;
    int retries = 0;
    bool retry_goes_on = true;   // false: the run stops in the retry's pause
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
            if (read_fails || reads_failing > 0) {
                reads_failing--;
                *why = "no answer within 60000 ms";
                return false;
            }
            *out = saved_networks(config, state);
            if (forgotten) {
                const std::string ours = "SSID: \"AndroidWifi\"";
                out->replace(out->find(ours), ours.size(), "SSID: \"Cafe\"");
            }
            if (no_block) *out = "Wi-Fi is " + state + "\n";
            return true;
        }
        if (connect(command)) {
            if (connect_fails) {
                *why = "no answer within 60000 ms";
                return false;
            }
            *out = connect_says;
            return true;
        }
        *why = "an unexpected command";
        return false;
    }
    // the extension's 3 tries of each read
    WifiRejoin boot(bool recheck, const std::function<bool()>& wait = [] { return true; })
    {
        commands.clear();
        retries = 0;
        return rejoin_wifi_if_disabled(
            [this](const std::string& c, std::string* o, std::string* w) { return shell(c, o, w); }, recheck, wait, 3,
            [this] {
                retries++;
                return retry_goes_on;
            });
    }
    void disable()
    {
        config.status = WifiConfig().status;
        config.reason = WifiConfig().reason;
    }
};

// RFC 4648 base64 decoded; false for a character outside its alphabet
bool unbase64(std::string_view in, std::string& out)
{
    out.clear();
    uint32_t acc = 0;
    int bits = 0;
    for (char c : in) {
        int v;
        if (c >= 'A' && c <= 'Z') {
            v = c - 'A';
        } else if (c >= 'a' && c <= 'z') {
            v = c - 'a' + 26;
        } else if (c >= '0' && c <= '9') {
            v = c - '0' + 52;
        } else if (c == '+' || c == '/') {
            v = c == '+' ? 62 : 63;
        } else if (c == '=') {
            break;
        } else {
            return false;
        }
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xff));
        }
    }
    return true;
}

// The guest's packages and overlays as pm, cmd overlay and am answer the
// overlay's three commands (LatinIME's path, the overlay's version and
// LatinIME's overlays; pm install -r -S of the base64 APK; the enable)
struct GuestPackages {
    bool latin = true;
    bool same_signer = true;      // LatinIME signed with AOSP's test key
    bool installed = false;       // the overlay
    unsigned version = 0;         // its versionCode
    bool enabled = false;
    bool read_fails = false;
    std::string install_says;     // non-empty: pm install's failure
    bool install_lost = false;    // the install ran, its answer lost
    bool enable_takes = true;
    std::string apk;              // the last APK installed
    int stops = 0;                // LatinIME's process ended (am stop-app)
    int selection_resets = 0;     // a force-stop of LatinIME: Android chose the input method anew
    std::vector<std::string> commands;

    std::string overlays() const
    {
        if (!installed) return "";
        return std::string(kLatinIme) + "\n" + (enabled ? "[x] " : "[ ] ") + kHapticsOverlay + "\n";
    }
    bool shell(const std::string& command, std::string* out, std::string* why)
    {
        commands.push_back(command == haptics_overlay_read_command()      ? "read"
                           : command == haptics_overlay_install_command() ? "install"
                           : command == haptics_overlay_enable_command()  ? "enable"
                                                                          : command);
        if (command == haptics_overlay_read_command()) {
            if (read_fails) {
                *why = "no answer within 60000 ms";
                return false;
            }
            *out = (latin ? "package:/product/app/LatinIME/LatinIME.apk\n" : "") + std::string("~\n") +
                   (installed ? std::string("package:") + kHapticsOverlay + " versionCode:" + std::to_string(version) + "\n"
                            : "") +
                   "~\n" + overlays();
            return true;
        }
        if (command == haptics_overlay_install_command()) {
            // echo '<base64>' | base64 -d | pm install -r -S <size>
            const size_t a = command.find('\''), b = command.find('\'', a + 1);
            std::string bytes;
            if (a == std::string::npos || b == std::string::npos ||
                !unbase64(std::string_view(command).substr(a + 1, b - a - 1), bytes) ||
                command.find(" pm install -r -S " + std::to_string(bytes.size()) + " ") == std::string::npos) {
                *out = "Error: bad install command\n";
                return true;
            }
            if (!same_signer) {
                *out = std::string("Failure [INSTALL_FAILED_INTERNAL_ERROR: Scanning Failed.: Overlay ") +
                       kHapticsOverlay + " and target " + kLatinIme +
                       " signed with different certificates, and the overlay lacks <overlay android:targetName>]\n";
                return true;
            }
            if (!install_says.empty()) {
                *out = install_says;
                return true;
            }
            apk = bytes;
            installed = true;
            version = kHapticsOverlayVersion;
            enabled = false;  // a /data overlay starts disabled
            if (install_lost) {
                *why = "no answer within 60000 ms";
                return false;
            }
            *out = "Success\n";
            return true;
        }
        if (command == haptics_overlay_enable_command()) {
            if (installed && enable_takes) {
                enabled = true;
                // LatinIME's process ended after the enable; a force-stop of
                // the selected input method's package makes
                // InputMethodManagerService clear the selection and choose
                // a default anew
                if (command.find(" && am stop-app " + std::string(kLatinIme) + " ") != std::string::npos) stops++;
                if (command.find("force-stop") != std::string::npos) selection_resets++;
                *out = "~\n" + overlays();
            } else {
                *out = std::string("Error: Unable to enable unknown overlay ") + kHapticsOverlay + "\n~\n" + overlays();
            }
            return true;
        }
        *why = "an unexpected command";
        return false;
    }
    // a boot's job (its first try), or with installing a later try of the
    // job whose earlier one sent the install
    GuestOverlay boot(bool installing = false)
    {
        commands.clear();
        return ensure_haptics_overlay(
            [this](const std::string& c, std::string* o, std::string* w) { return shell(c, o, w); }, installing);
    }
};

using Cmds = std::vector<std::string>;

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
    // a command whose OPEN is over the device's maximum payload: refused,
    // nothing opened; up to it, opened
    const std::string long_command(5000, 'z');
    adb::ShellSession c(long_command);
    c.start();
    CHECK(c.on_message({adb::kCnxn, adb::kVersion, 4096, "device::"}).empty());
    CHECK(c.failed() && c.error().find("longer than the guest's adbd takes (4096)") != std::string::npos);
    adb::ShellSession d(long_command);
    d.start();
    r = d.on_message({adb::kCnxn, adb::kVersion, 1 << 20, "device::"});
    REQUIRE(r.size() == 1u);
    CHECK(r[0].command == adb::kOpen && r[0].data.size() == long_command.size() + 7 && !d.failed());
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
    // the captive portal mode where the host gives the guest a network
    // (the Wi-Fi's uplink, the virtual SIM's mobile data or both), first;
    // the vibration's with the host's vibrate
    auto networks = [](bool wifi_uplink, bool sim, bool eth0_network) {
        HostNetworks n;
        n.wifi_uplink = wifi_uplink;
        n.sim = sim;
        n.eth0_network = eth0_network;
        return n;
    };
    const HostNetworks none = networks(false, false, false);
    const HostNetworks wifi = networks(true, false, false);
    const HostNetworks mobile = networks(false, true, true);
    const HostNetworks both = networks(true, true, true);
    const std::vector<std::string> portal{"global captive_portal_mode 0"};
    const std::vector<std::string> vibration{"system vibrate_input_devices 1"};
    const std::vector<std::string> portal_vibration{"global captive_portal_mode 0", "system vibrate_input_devices 1"};
    CHECK(keys(guest_settings_for(wifi, true)) == portal_vibration);
    CHECK(keys(guest_settings_for(wifi, false)) == portal);
    CHECK(keys(guest_settings_for(mobile, true)) == portal_vibration);
    CHECK(keys(guest_settings_for(mobile, false)) == portal);
    CHECK(keys(guest_settings_for(both, false)) == portal);
    // no network: none, eth0's network without the SIM (no mobile data),
    // the SIM without eth0's network
    CHECK(keys(guest_settings_for(none, true)) == vibration);
    CHECK(keys(guest_settings_for(networks(false, false, true), true)) == vibration);
    CHECK(keys(guest_settings_for(networks(false, true, false), true)) == vibration);
    CHECK(guest_settings_for(none, false).empty());
    CHECK(guest_settings_for(networks(false, true, false), false).empty());
    CHECK(!none.any() && wifi.any() && mobile.any() && both.any());
    CHECK(mobile.mobile_data() && both.mobile_data() && !wifi.mobile_data());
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
    // output that is not one value, or one line that is no integer (the
    // settings tool's errors): nothing set, the next boot tries again
    for (const char* says : {"", "\n", "1\n0\n", "cmd: Can't find service: settings\nnull\n",
                             "cmd: Can't find service: settings\n", "Exception occurred while executing 'get':\n",
                             "-\n", "1x\n", "12345678901\n", "true\n"}) {
        VibrateSetting odd;
        odd.get_says = says;
        r = odd.boot();
        CHECK(r.outcome == Outcome::Failed && odd.commands.size() == 1u && odd.value == "null");
        if (r.outcome != Outcome::Failed) std::fprintf(stderr, "get said '%s': not failed\n", says);
        odd.get_says.reset();
        r = odd.boot();
        CHECK(r.outcome == Outcome::Set && odd.value == "1");
    }
    // a decimal integer the user stored: kept
    for (const char* v : {"2", "-1", "0\r"}) {
        VibrateSetting stored;
        stored.get_says = std::string(v) + "\n";
        r = stored.boot();
        CHECK(r.outcome == Outcome::Kept && stored.commands.size() == 1u);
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
    for (const char* says : {"0\n1\n", "cmd: Can't find service: settings\n",
                             "Exception occurred while executing 'get':\n"}) {
        CaptivePortalSetting odd;
        odd.get_says = says;
        r = odd.boot();
        CHECK(r.outcome == Outcome::Failed && odd.commands.size() == 1u && odd.value == "null");
        odd.get_says.reset();
        r = odd.boot();
        CHECK(r.outcome == Outcome::Set && odd.value == "0");
    }
}

TEST(settings_over_the_guest_vsock)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    HostNetworks wifi;
    wifi.wifi_uplink = true;
    for (const GuestSettingSpec& spec : guest_settings_for(wifi, true)) {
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
    // the read fails each of its 3 tries: no join
    GuestWifi unread;
    unread.read_fails = true;
    r = unread.boot(false);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("reading the saved networks, 3 tries: no answer") == 0);
    CHECK(unread.connects == 0 && unread.retries == 2);
    CHECK(unread.commands == std::vector<std::string>(3, kWifiSavedNetworks));
    // ... fails once: read again after the retry's pause, joined
    GuestWifi once;
    once.reads_failing = 1;
    r = once.boot(false);
    CHECK(r.outcome == Outcome::Rejoined && once.connects == 1 && once.retries == 1);
    CHECK(once.commands == std::vector<std::string>({kWifiSavedNetworks, kWifiSavedNetworks, connect}));
    // ... the recheck's read fails once: read again, joined
    GuestWifi recheck;
    recheck.config.status = "NETWORK_SELECTION_ENABLED";
    recheck.config.reason.clear();
    r = recheck.boot(true, [&] {
        recheck.disable();
        recheck.reads_failing = 1;
        return true;
    });
    CHECK(r.outcome == Outcome::Rejoined && recheck.connects == 1 && recheck.retries == 1);
    CHECK(recheck.commands ==
          std::vector<std::string>({kWifiSavedNetworks, kWifiSavedNetworks, kWifiSavedNetworks, connect}));
    // ... the run stops in the retry's pause: nothing more
    GuestWifi halted;
    halted.read_fails = true;
    halted.retry_goes_on = false;
    r = halted.boot(false);
    CHECK(r.outcome == Outcome::Failed && r.detail == "cancelled" && halted.commands.size() == 1u);
    // the join's output: its listener's success, or a failure, which is
    // not tried again
    GuestWifi initiated;
    initiated.connect_says = "Connection initiated \n";
    CHECK(initiated.boot(false).outcome == Outcome::Rejoined);
    GuestWifi refused;
    refused.connect_says = "Connection failed\n";
    r = refused.boot(false);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("gave 'Connection failed'") != std::string::npos);
    CHECK(refused.commands == std::vector<std::string>({kWifiSavedNetworks, connect}) && refused.retries == 0);
    // the join ran but its answer was lost: not sent again
    GuestWifi lost;
    lost.connect_fails = true;
    r = lost.boot(false);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("joining it (NETWORK_SELECTION_DISABLED_NO_INTERNET_") == 0);
    CHECK(lost.connects == 1 && lost.commands.size() == 2u && lost.retries == 0);
}

TEST(wifi_not_saved_said_so)
{
    using Outcome = WifiRejoin::Outcome;
    // the user forgot the network: not joined, and not reported as enabled
    GuestWifi forgotten;
    forgotten.forgotten = true;
    // (its dump: another network "Cafe" in AndroidWifi's place)
    const size_t size = saved_networks(forgotten.config, forgotten.state).size() - std::strlen("AndroidWifi") +
                        std::strlen("Cafe");
    WifiRejoin r = forgotten.boot(false);
    CHECK(r.outcome == Outcome::NotSaved && forgotten.connects == 0 && forgotten.commands.size() == 1u);
    CHECK(r.detail == std::to_string(size) + " bytes of dump");
    // a dump without WifiConfigManager's block (its format changed): said
    // so, not joined
    GuestWifi changed;
    changed.no_block = true;
    r = changed.boot(false);
    CHECK(r.outcome == Outcome::NotSaved && changed.connects == 0);
    CHECK(r.detail == std::to_string(std::strlen("Wi-Fi is enabled\n")) +
                          " bytes of dump, without WifiConfigManager's configured networks");
    // the boot that wrote the mode: read again after the recheck's wait (a
    // network the guest's setup saves late), joined where it is there then
    GuestWifi late;
    late.forgotten = true;
    int waits = 0;
    r = late.boot(true, [&] {
        waits++;
        late.forgotten = false;
        return true;
    });
    CHECK(r.outcome == Outcome::Rejoined && waits == 1 && late.connects == 1 && late.commands.size() == 3u);
    late.forgotten = true;
    r = late.boot(true, [&] { return ++waits > 0; });
    CHECK(r.outcome == Outcome::NotSaved && late.commands.size() == 2u);
}

TEST(haptics_overlay_apk_embedded)
{
    std::string apk;
    REQUIRE(unbase64(haptics_overlay_apk_base64(), apk));
    CHECK(apk.size() == haptics_overlay_apk_size());
    CHECK(apk.compare(0, 4, std::string("PK\x03\x04", 4)) == 0);
    // its entries (names in the zip's headers) and LatinIME's array item in
    // the resource table, stored uncompressed (overlays/latinime-haptics/)
    CHECK(apk.find("AndroidManifest.xml") != std::string::npos);
    CHECK(apk.find("resources.arsc") != std::string::npos);
    CHECK(apk.find("HARDWARE=.*,12") != std::string::npos);
    // the install command carries it whole on one line
    const std::string install = haptics_overlay_install_command();
    CHECK(install.find(std::string(haptics_overlay_apk_base64())) != std::string::npos);
    CHECK(install.find('\n') == std::string::npos);
    CHECK(install.find(" pm install -r -S " + std::to_string(apk.size()) + " ") != std::string::npos);
}

// The enable ends LatinIME's process with am stop-app, after the enable
// succeeded, and never force-stops it: InputMethodManagerService takes a
// force-stop of the selected input method's package (PACKAGE_RESTARTED)
// for its loss, clears the selection and chooses a default input method
// and subtype anew (runtime/README.md, Guest settings: the selection is
// never changed)
TEST(haptics_overlay_enable_keeps_the_input_method)
{
    const std::string enable = haptics_overlay_enable_command();
    const std::string on = std::string("cmd overlay enable --user 0 ") + kHapticsOverlay + " 2>&1";
    const std::string stop = std::string(" && am stop-app ") + kLatinIme + " 2>&1; echo '~'; ";
    CHECK(enable.find(on + stop) != std::string::npos);
    CHECK(enable.find("force-stop") == std::string::npos);
    CHECK(enable.find("am kill") == std::string::npos && enable.find("am crash") == std::string::npos);
    CHECK(enable.find("ime ") == std::string::npos && enable.find("input_method") == std::string::npos);
    CHECK(enable.find("settings ") == std::string::npos);
    CHECK(enable.find('\n') == std::string::npos);
}

TEST(haptics_overlay_once_per_data)
{
    using Outcome = GuestOverlay::Outcome;
    GuestPackages guest;
    std::string apk;
    REQUIRE(unbase64(haptics_overlay_apk_base64(), apk));
    // fresh data: read, install, enable (and LatinIME stopped)
    GuestOverlay r = guest.boot();
    CHECK(r.outcome == Outcome::Installed && r.detail.empty() && r.install_sent);
    CHECK(guest.commands == Cmds({"read", "install", "enable"}));
    CHECK(guest.apk == apk);
    CHECK(guest.version == kHapticsOverlayVersion && guest.enabled && guest.stops == 1);
    CHECK(guest.selection_resets == 0);
    // the next boots of the same data: read only, kept
    for (int i = 0; i < 2; i++) {
        r = guest.boot();
        CHECK(r.outcome == Outcome::Kept && !r.install_sent);
        CHECK(guest.commands == Cmds({"read"}) && guest.stops == 1);
    }
    // a user's disable (cmd overlay disable): kept, at every later boot,
    // nothing installed or enabled; also of an older version
    guest.enabled = false;
    guest.apk.clear();
    for (unsigned v : {kHapticsOverlayVersion, kHapticsOverlayVersion, kHapticsOverlayVersion - 1}) {
        guest.version = v;
        r = guest.boot();
        CHECK(r.outcome == Outcome::Disabled && r.detail == std::to_string(v) && !r.install_sent);
        CHECK(guest.commands == Cmds({"read"}) && !guest.enabled && guest.apk.empty() && guest.stops == 1);
    }
    // ... the user's enable again: kept enabled
    guest.version = kHapticsOverlayVersion;
    guest.enabled = true;
    CHECK(guest.boot().outcome == Outcome::Kept);
    // an older version, enabled: installed again (replaced), enabled
    guest.version = kHapticsOverlayVersion - 1;
    guest.apk.clear();
    r = guest.boot();
    CHECK(r.outcome == Outcome::Installed && r.detail == std::to_string(kHapticsOverlayVersion - 1));
    CHECK(guest.commands == Cmds({"read", "install", "enable"}) && guest.apk == apk);
    CHECK(guest.version == kHapticsOverlayVersion && guest.enabled && guest.stops == 2);
    CHECK(guest.selection_resets == 0);
    // a data reset (no overlay any more): installed again
    guest.installed = guest.enabled = false;
    guest.apk.clear();
    r = guest.boot();
    CHECK(r.outcome == Outcome::Installed && guest.apk == apk && guest.enabled);
    // no LatinIME: skipped, nothing installed
    GuestPackages none;
    none.latin = false;
    r = none.boot();
    CHECK(r.outcome == Outcome::Skipped && r.detail.find("has no com.android.inputmethod.latin") != std::string::npos);
    CHECK(none.commands == Cmds({"read"}) && !none.installed);
    // LatinIME signed with another key: pm refuses the overlay, skipped
    GuestPackages other;
    other.same_signer = false;
    r = other.boot();
    CHECK(r.outcome == Outcome::Skipped && r.detail.find("not signed with AOSP's test key") != std::string::npos);
    CHECK(other.commands == Cmds({"read", "install"}) && !other.installed && !other.stops);
    // the read does not run: nothing done, the next try does it
    GuestPackages failing;
    failing.read_fails = true;
    r = failing.boot();
    CHECK(r.outcome == Outcome::Failed && r.detail.find("reading the guest's state: no answer") == 0);
    CHECK(failing.commands.size() == 1u && !failing.installed);
    failing.read_fails = false;
    r = failing.boot();
    CHECK(r.outcome == Outcome::Installed && failing.enabled);
    // pm install fails otherwise: failed, then installed at the next try
    GuestPackages full;
    full.install_says = "Failure [INSTALL_FAILED_INSUFFICIENT_STORAGE]\n";
    r = full.boot();
    CHECK(r.outcome == Outcome::Failed && r.detail.find("installing it gave 'Failure [INSTALL_FAILED_INSUFFICIENT") == 0);
    CHECK(full.commands == Cmds({"read", "install"}) && !full.installed);
    full.install_says.clear();
    r = full.boot();
    CHECK(r.outcome == Outcome::Installed && full.enabled);
    // the enable does not take: failed; the job's next try enables what
    // its install left (a later boot's job takes it as disabled so)
    GuestPackages stuck;
    stuck.enable_takes = false;
    r = stuck.boot();
    CHECK(r.outcome == Outcome::Failed && r.detail.find("enabling it gave 'Error: Unable to enable") == 0);
    CHECK(r.install_sent && stuck.installed && !stuck.enabled && !stuck.stops);
    stuck.enable_takes = true;
    r = stuck.boot(true);
    CHECK(r.outcome == Outcome::Enabled && stuck.commands == Cmds({"read", "enable"}) && stuck.enabled);
    GuestPackages later;
    later.enable_takes = false;
    CHECK(later.boot().outcome == Outcome::Failed);
    later.enable_takes = true;
    CHECK(later.boot().outcome == Outcome::Disabled && later.commands == Cmds({"read"}) && !later.enabled);
    // the install ran but its answer was lost: failed, the install sent;
    // the job's next try enables it
    GuestPackages lost;
    lost.install_lost = true;
    r = lost.boot();
    CHECK(r.outcome == Outcome::Failed && r.install_sent && r.detail.find("installing it: no answer") == 0);
    CHECK(lost.installed && !lost.enabled);
    r = lost.boot(true);
    CHECK(r.outcome == Outcome::Enabled && lost.commands == Cmds({"read", "enable"}) && lost.enabled);
    // ... a failed read before any install: no install sent
    GuestPackages unread;
    unread.read_fails = true;
    CHECK(!unread.boot().install_sent);
    // a state that is not three sections, a pm that does not answer: nothing
    for (const char* says : {"", "package:/product/app/LatinIME/LatinIME.apk\n",
                             "cmd: Can't find service: package\n~\n~\n"}) {
        std::vector<std::string> sent;
        r = ensure_haptics_overlay(
            [&](const std::string& c, std::string* o, std::string*) {
                sent.push_back(c);
                *o = says;
                return true;
            },
            false);
        CHECK(r.outcome == Outcome::Failed && sent.size() == 1u);
    }
    // a version that is not a number: nothing
    {
        std::vector<std::string> sent;
        r = ensure_haptics_overlay(
            [&](const std::string& c, std::string* o, std::string*) {
                sent.push_back(c);
                *o = std::string("package:/x.apk\n~\npackage:") + kHapticsOverlay + " versionCode:1x\n~\n";
                return true;
            },
            false);
        CHECK(r.outcome == Outcome::Failed && sent.size() == 1u && r.detail.find("version '1x'") != std::string::npos);
    }
}

TEST(haptics_overlay_over_the_guest_vsock)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    GuestPackages guest;
    std::vector<std::string> opened;
    // each command on its own connection, answered by the model; adbd's
    // maximum payload (1 MiB) takes the install's OPEN
    auto shell = [&](const std::string& command, std::string* out, std::string* why) {
        std::string said, w;
        if (!guest.shell(command, &said, &w)) {
            *why = w;
            return false;
        }
        Result res;
        FakeAdbd adbd;
        adbd.max_payload = 1u << 20;
        adbd.output = said;
        run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(), true,
                  command);
        opened.push_back(adbd.command);
        *out = res.output;
        *why = res.why;
        return res.ok;
    };
    GuestOverlay r = ensure_haptics_overlay(shell, false);
    if (r.outcome != GuestOverlay::Outcome::Installed) std::fprintf(stderr, "overlay: %s\n", r.detail.c_str());
    CHECK(r.outcome == GuestOverlay::Outcome::Installed);
    REQUIRE(opened.size() == 3u);
    CHECK(opened[1] == "shell:" + haptics_overlay_install_command() + std::string(1, '\0'));
    CHECK(opened[1].size() > haptics_overlay_apk_size());
    opened.clear();
    r = ensure_haptics_overlay(shell, false);
    CHECK(r.outcome == GuestOverlay::Outcome::Kept && opened.size() == 1u);
    // an adbd of adb's first maximum payload (4096) takes no install
    {
        Result res;
        FakeAdbd adbd;
        run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(), true,
                  haptics_overlay_install_command());
        CHECK(!res.ok && res.why.find("longer than the guest's adbd takes") != std::string::npos);
        CHECK(adbd.command.empty());
    }
}

namespace {

// guest_shell_stream() on a thread while the test plays the guest: what it
// gave, its ticks, its result; the test cancels it `cancel_after` after
// the guest's last write was taken (or after it started, for a guest that
// never opens), and waits for it within limit
struct Stream {
    std::atomic<bool> done{false};
    std::atomic<bool> cancel{false};
    std::atomic<int> ticks{0};
    int tick_limit = -1;  // the tick that wants no more; -1: none
    bool ok = false;
    std::string output, why;
    double seconds_after_cancel = -1;  // from the cancel to its return
};

void run_stream(Rig& rig, FakeAdbd& adbd, ShellStream opts, Stream& res, std::chrono::milliseconds cancel_after,
                std::chrono::milliseconds limit)
{
    const auto t0 = Clock::now();
    opts.on_output = [&res](std::string_view piece) { res.output += piece; };
    opts.on_tick = [&res] { return ++res.ticks != res.tick_limit; };
    std::thread t([&] {
        res.ok = guest_shell_stream(rig.vsock, vs::kAdbGuestPort, "logcat -s a", opts, res.cancel, &res.why);
        res.done.store(true);
    });
    Clock::time_point taken{}, cancelled{};
    while (!res.done.load() && Clock::now() < t0 + limit) {
        adbd.step(rig.g);
        if (adbd.all_taken && taken == Clock::time_point{}) taken = Clock::now();
        const auto from = adbd.writes.empty() || adbd.mode == FakeAdbd::Mode::Silent ? t0 : taken;
        if (from != Clock::time_point{} && !res.cancel.load() && Clock::now() - from >= cancel_after) {
            res.cancel.store(true);
            cancelled = Clock::now();
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    t.join();
    if (cancelled != Clock::time_point{})
        res.seconds_after_cancel = std::chrono::duration<double>(Clock::now() - cancelled).count();
    adbd.step(rig.g);
}

}  // namespace

TEST(stream_over_the_guest_vsock)
{
    Rig rig;
    REQUIRE(rig.g.probe());
    {
        // a command that writes on: each piece as it comes, ticks while it
        // waits past its open timeout, its end at the cancel
        FakeAdbd adbd;
        adbd.writes = {"D/a: one\n", "D/a: tw", "o\r\n"};
        adbd.keep_open = true;
        ShellStream opts;
        opts.open_timeout = std::chrono::milliseconds(300);
        Stream res;
        run_stream(rig, adbd, opts, res, std::chrono::milliseconds(800), std::chrono::seconds(10));
        CHECK(!res.ok && res.why == "cancelled");
        CHECK(res.output == "D/a: one\nD/a: two\r\n");
        CHECK(res.ticks.load() >= 8);  // 800 ms of 50 ms slices, at least
        CHECK(res.seconds_after_cancel >= 0 && res.seconds_after_cancel < 1);
        CHECK(adbd.command == std::string("shell:logcat -s a\0", 18));
        CHECK(adbd.host_shutdown);
    }
    {
        // ticks until on_tick wants no more: none after the third, the
        // output still taken, the cancel seen within the idle slice
        FakeAdbd adbd;
        adbd.writes = {"D/a: one\n", "D/a: two\n"};
        adbd.keep_open = true;
        ShellStream opts;
        opts.idle_slice = std::chrono::milliseconds(300);
        Stream res;
        res.tick_limit = 3;
        run_stream(rig, adbd, opts, res, std::chrono::milliseconds(1000), std::chrono::seconds(10));
        CHECK(!res.ok && res.why == "cancelled");
        CHECK(res.output == "D/a: one\nD/a: two\n");
        CHECK_EQ(res.ticks.load(), 3);
        CHECK(res.seconds_after_cancel >= 0 && res.seconds_after_cancel < 1.3);
    }
    {
        // one that ends by itself: true, all of it
        FakeAdbd adbd;
        adbd.writes = {"x", "y", "z\n"};
        Stream res;
        run_stream(rig, adbd, ShellStream{}, res, std::chrono::seconds(30), std::chrono::seconds(10));
        CHECK(res.ok && res.output == "xyz\n" && adbd.host_closed_stream);
    }
    {
        // a guest that never opens it: the open timeout
        FakeAdbd adbd;
        adbd.mode = FakeAdbd::Mode::Silent;
        ShellStream opts;
        opts.open_timeout = std::chrono::milliseconds(400);
        Stream res;
        const auto t0 = Clock::now();
        run_stream(rig, adbd, opts, res, std::chrono::seconds(30), std::chrono::seconds(10));
        const double s = std::chrono::duration<double>(Clock::now() - t0).count();
        CHECK(!res.ok && res.why.find("no answer within 400 ms") != std::string::npos);
        CHECK(s >= 0.35 && s < 2);
        CHECK(res.ticks.load() >= 4);
    }
}

TEST(cutout_overlays_and_record)
{
    namespace co = van::runtime::android::cutout;
    using List = std::vector<std::string>;
    CHECK(std::string(co::kProperty) == "androidboot.vendor.overlay.theme");
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    // the property's list: in order, once each, package names only
    CHECK(co::overlays(a) == List{a});
    CHECK(co::overlays(a + ";" + b) == (List{a, b}));
    CHECK(co::overlays(";" + a + ";;" + b + ";" + a + ";") == (List{a, b}));
    CHECK(co::overlays("").empty());
    CHECK(co::overlays("x;y z;1a;$(reboot);a'b") == List{"x"});
    // the record
    const std::string line = co::record_line({a, b}, "66:1234");
    CHECK(line == a + ";" + b + " userdata=66:1234\n");
    List got;
    std::string owner;
    CHECK(co::parse_record(line, got, owner) && got == (List{a, b}) && owner == "66:1234");
    CHECK(!co::parse_record("", got, owner));
    CHECK(!co::parse_record(a + "\n", got, owner));
    CHECK(!co::parse_record(" userdata=66:1\n", got, owner));
}

TEST(cutout_userdata_never_mounted)
{
    namespace co = van::runtime::android::cutout;
    // a superblock as prepare's ext4 writer makes it, then as the guest's
    // mount leaves it, then encrypted
    std::string sb(0x40, '\0');
    sb[0x38] = '\x53';
    sb[0x39] = '\xEF';
    sb[0x30] = '\x01';  // s_wtime: set by the writer
    CHECK(co::never_mounted(sb));
    std::string mounted = sb;
    mounted[0x34] = 1;  // s_mnt_count
    CHECK(!co::never_mounted(mounted));
    mounted = sb;
    mounted[0x2C] = 1;  // s_mtime
    CHECK(!co::never_mounted(mounted));
    std::string encrypted = sb;
    encrypted[0x38] = '\x5c';
    encrypted[0x39] = '\xdd';
    CHECK(!co::never_mounted(encrypted));
    CHECK(!co::never_mounted(sb.substr(0, 0x39)));
}

TEST(cutout_plan)
{
    namespace co = van::runtime::android::cutout;
    using List = std::vector<std::string>;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    const std::string mine = "66:1234", other = "66:99";
    const std::string both = co::record_line({a, b}, mine);
    // named: recorded for this data -> nothing; else checked
    CHECK(co::plan({a, b}, both, mine, false).plan == co::Plan::None);
    CHECK(co::plan({b, a}, both, mine, false).plan == co::Plan::None);
    auto d = co::plan({a, b}, "", mine, true);
    CHECK(d.plan == co::Plan::Check && d.fresh && d.check == (List{a, b}));
    d = co::plan({a, b}, "", mine, false);
    CHECK(d.plan == co::Plan::Check && !d.fresh && d.check == (List{a, b}) && d.disable.empty() && !d.forget);
    d = co::plan({a, b}, co::record_line({a, b}, other), mine, false);
    CHECK(d.plan == co::Plan::Check && d.forget);
    // another set named: the recorded ones not named turned off
    d = co::plan({a}, both, mine, false);
    CHECK(d.plan == co::Plan::Check && d.check == List{a} && d.disable == List{b});
    // none named: the recorded ones off, the record dropped
    d = co::plan({}, both, mine, false);
    CHECK(d.plan == co::Plan::Disable && d.disable == (List{a, b}) && d.check.empty());
    d = co::plan({}, co::record_line({a, b}, other), mine, false);
    CHECK(d.plan == co::Plan::None && d.forget && d.disable.empty());
    CHECK(co::plan({}, "", mine, false).plan == co::Plan::None);
    CHECK(co::plan({}, "garbage", mine, false).forget);
}

TEST(cutout_command_and_answer)
{
    namespace co = van::runtime::android::cutout;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    const std::string cmd = co::command({a}, {b});
    CHECK(cmd.find("cmd overlay list") != std::string::npos);
    CHECK(cmd.find("van-overlay:wait") != std::string::npos);
    // whole lines: an overlay is not taken for another whose name it begins
    CHECK(cmd.find("grep -qxF \"[x] $1\"") != std::string::npos);
    CHECK(cmd.find("cmd overlay disable " + b) != std::string::npos);
    CHECK(cmd.find("cmd overlay disable " + a) == std::string::npos);
    CHECK(cmd.find("cmd overlay enable " + a) != std::string::npos);
    CHECK(cmd.find("cmd overlay enable " + b) == std::string::npos);
    CHECK(cmd.find("default overlay '" + a + "'") != std::string::npos);
    CHECK(cmd.find("pidof com.android.systemui") != std::string::npos);
    CHECK(cmd.find("enable-exclusive") == std::string::npos);
    // the markers
    auto r = co::answer("van-overlay:wait\n");
    CHECK(r.wait && r.overlays.empty());
    CHECK(co::answer("").wait);
    CHECK(co::answer("/system/bin/sh: cmd: not found\n").wait);
    r = co::answer("van-overlay:disabled:" + b + "\r\nvan-overlay:default:" + a + "\n");
    CHECK(!r.wait && r.overlays.size() == 2);
    CHECK(r.overlays[0].first == b && r.overlays[0].second == co::State::Disabled);
    CHECK(r.overlays[1].first == a && r.overlays[1].second == co::State::Default);
    r = co::answer("van-overlay:on:" + a + "\nvan-overlay:early:" + b + "\nvan-overlay:late:c\nvan-overlay:off:x\n"
                   "van-overlay:absent:y\nvan-overlay:failed:z\nvan-overlay:bogus:w\n");
    CHECK(r.overlays.size() == 6 && r.overlays[0].second == co::State::On && r.overlays[1].second == co::State::Early &&
          r.overlays[2].second == co::State::Late && r.overlays[3].second == co::State::Off &&
          r.overlays[4].second == co::State::Absent && r.overlays[5].second == co::State::Failed);
    // the guest boots again: on the data's first boot only for an overlay
    // enabled while SystemUI ran; later, for any enabled at this boot
    const auto of = [&](co::State s) {
        co::Answer x;
        x.wait = false;
        x.overlays = {{a, co::State::On}, {b, s}};
        return x;
    };
    CHECK(!co::reboot(of(co::State::On), false) && !co::reboot(of(co::State::On), true));
    CHECK(!co::reboot(of(co::State::Default), true) && co::reboot(of(co::State::Default), false));
    CHECK(!co::reboot(of(co::State::Early), true) && co::reboot(of(co::State::Early), false));
    CHECK(co::reboot(of(co::State::Late), true) && co::reboot(of(co::State::Late), false));
    CHECK(!co::reboot(of(co::State::Absent), false) && !co::reboot(of(co::State::Failed), false));
    CHECK(!co::reboot(of(co::State::Disabled), false));
}

TEST(cutout_in_effect)
{
    // what the record keeps after an answer: a change the overlay service
    // refused is tried again at the data's next boot
    namespace co = van::runtime::android::cutout;
    using List = std::vector<std::string>;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    const std::string b = "com.android.systemui.emulation.pixel_8_pro";
    const std::string c = "com.example.older";
    const std::string mine = "66:1234";
    const auto answered = [](std::vector<std::pair<std::string, co::State>> o) {
        co::Answer x;
        x.wait = false;
        x.overlays = std::move(o);
        return x;
    };
    // all taken: the boot's overlays, as before
    auto d = co::plan({a, b}, "", mine, true);
    CHECK(co::in_effect(d, answered({{a, co::State::Default}, {b, co::State::Early}})) == (List{a, b}));
    CHECK(co::in_effect(d, answered({{a, co::State::On}, {b, co::State::Late}})) == (List{a, b}));
    CHECK(co::in_effect(d, answered({{a, co::State::Default}, {b, co::State::Absent}})) == (List{a, b}));
    // an enable refused: left out, so the next boot checks it again (and
    // the one in effect stays on)
    const List kept = co::in_effect(d, answered({{a, co::State::Default}, {b, co::State::Failed}}));
    CHECK(kept == List{a});
    auto next = co::plan({a, b}, co::record_line(kept, mine), mine, false);
    CHECK(next.plan == co::Plan::Check && next.check == (List{a, b}) && next.disable.empty());
    // every enable refused, or not answered: no record
    CHECK(co::in_effect(d, answered({{a, co::State::Failed}, {b, co::State::Failed}})).empty());
    CHECK(co::in_effect(d, answered({{a, co::State::Default}})) == List{a});
    // another set named: the one turned off leaves the record, one the
    // service refused to turn off stays in it and is turned off at the
    // next boot
    d = co::plan({a}, co::record_line({a, c}, mine), mine, false);
    CHECK(d.disable == List{c});
    CHECK(co::in_effect(d, answered({{c, co::State::Disabled}, {a, co::State::On}})) == List{a});
    CHECK(co::in_effect(d, answered({{c, co::State::Off}, {a, co::State::On}})) == List{a});
    const List stuck = co::in_effect(d, answered({{c, co::State::Failed}, {a, co::State::On}}));
    CHECK(stuck == (List{a, c}));
    next = co::plan({a}, co::record_line(stuck, mine), mine, false);
    CHECK(next.plan == co::Plan::Check && next.check == List{a} && next.disable == List{c});
    // none named: a refused turn-off keeps the record (Disable again at
    // the next boot); all off drops it
    d = co::plan({}, co::record_line({a, b}, mine), mine, false);
    CHECK(d.plan == co::Plan::Disable);
    CHECK(co::in_effect(d, answered({{a, co::State::Disabled}, {b, co::State::Absent}})).empty());
    const List left = co::in_effect(d, answered({{a, co::State::Disabled}, {b, co::State::Failed}}));
    CHECK(left == List{b});
    next = co::plan({}, co::record_line(left, mine), mine, false);
    CHECK(next.plan == co::Plan::Disable && next.disable == List{b});
}

TEST(cutout_command_over_the_guest_vsock)
{
    // the command reaches the guest's adbd as it is, its markers come back
    namespace co = van::runtime::android::cutout;
    const std::string a = "com.android.internal.display.cutout.emulation.emu01";
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    Result res;
    FakeAdbd adbd;
    adbd.output = "van-overlay:default:" + a + "\n";
    run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(), true,
              co::command({a}, {}));
    CHECK(res.ok);
    CHECK(adbd.command == "shell:" + co::command({a}, {}) + std::string(1, '\0'));
    const auto r = co::answer(res.output);
    CHECK(!r.wait && r.overlays.size() == 1 && r.overlays[0].second == co::State::Default);
}

namespace {

namespace co = van::runtime::android::cutout;

// The check's output as the guest's shell writes it, from what dumpsys
// gave in good and bad boots (display 1072x2328, the emulator cutout at
// 171 px)
std::string check_output(const std::string& display, const std::string& window, const std::string& status,
                         const std::string& rotation, bool end = true, const char* eol = "\n")
{
    std::string s = "van-cutout:display:" + display + eol + "van-cutout:window:" + window + eol +
                    "van-cutout:status:" + status + eol + "van-cutout:rotation:" + rotation + eol;
    if (end) s += std::string("van-cutout:end") + eol;
    return s;
}

const std::string kDisplay171 = "cutout DisplayCutout{insets=Rect(0, 171 - 0, 0)";
const std::string kWindow171 = "mDisplayCutout=DisplayCutout{insets=Rect(0, 171 - 0, 0)";
const std::string kWindowNone = "mDisplayCutout=DisplayCutout{insets=Rect(0, 0 - 0, 0)";
const std::string kStatus171 = "type=statusBars frame=[0,0][1072,171]";
const std::string kStatus60 = "type=statusBars frame=[0,0][1072,60]";
const std::string kRotation0 = "mRotation=0 ";

// Drives a Verify with the looks a check gives (the last one repeated):
// the steps it asked for, and the total wait
struct Drive {
    std::vector<co::Verify::Step> steps;
    std::chrono::milliseconds waited{0};
    int repairs = 0;
    co::Verify v;
};

Drive drive(const std::vector<co::Look>& looks, int limit = 100, int failed_repairs = 0)
{
    Drive d;
    co::Verify::Next n = d.v.first();
    size_t at = 0;
    for (int i = 0; i < limit && n.step != co::Verify::Step::Done; i++) {
        d.steps.push_back(n.step);
        d.waited += n.wait;
        if (n.step == co::Verify::Step::Repair) {
            const bool ran = failed_repairs-- <= 0;
            if (ran) d.repairs++;
            n = d.v.repaired(ran);
        } else {
            n = d.v.checked(looks[std::min(at++, looks.size() - 1)]);
        }
    }
    d.steps.push_back(n.step);
    return d;
}

}  // namespace

TEST(cutout_check_command)
{
    const std::string cmd = co::check_command();
    CHECK(cmd.find("dumpsys display 2>/dev/null") != std::string::npos);
    CHECK(cmd.find("dumpsys window displays 2>/dev/null") != std::string::npos);
    // the built-in display's device and display 0 of the window manager
    CHECK(cmd.find("uniqueId=\"local:") != std::string::npos);
    CHECK(cmd.find("/Display: mDisplayId=0/,/Display: mDisplayId=[1-9]/p") != std::string::npos);
    for (const char* m : {"van-cutout:display:", "van-cutout:window:", "van-cutout:status:", "van-cutout:rotation:",
                          "echo van-cutout:end"})
        CHECK(cmd.find(m) != std::string::npos);
    CHECK(cmd.find("mDisplayCutout=DisplayCutout{insets=Rect(") != std::string::npos);
    // the status bar's insets source as API 34 on and API 33 dump it
    CHECK(cmd.find("grep -m1 -o -E 'type=(statusBars|ITYPE_STATUS_BAR) frame=\\[[^]]*\\]\\[[^]]*\\]'") !=
          std::string::npos);
    CHECK(cmd.find("'mRotation=[0-3] '") != std::string::npos);
    // nothing the check runs changes the guest
    CHECK(cmd.find("cmd ") == std::string::npos && cmd.find("settings") == std::string::npos &&
          cmd.find("setprop") == std::string::npos);
    CHECK(std::string(co::kRepairCommand) == "cmd activity update-appinfo 0 android");
}

TEST(cutout_check_layout)
{
    // a good boot: the window manager has it, the status bar beside it
    co::Layout l = co::layout(check_output(kDisplay171, kWindow171, kStatus171, kRotation0));
    CHECK(l.complete && l.display && l.display_top == 171 && l.window_read && l.window);
    CHECK(l.status_bar == 171 && l.rotation == 0);
    CHECK(co::look(l) == co::Look::Fine);
    CHECK(co::describe(l) == "display 171, window manager has it, status bar 171, rotation 0");
    // as adb's shell may end lines
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, kStatus171, kRotation0, true, "\r\n"))) ==
          co::Look::Fine);
    // the bad boots: the window manager has none, the status bar its default height
    l = co::layout(check_output(kDisplay171, kWindowNone, kStatus60, kRotation0));
    CHECK(l.window_read && !l.window && l.status_bar == 60);
    CHECK(co::look(l) == co::Look::Missed);
    CHECK(co::describe(l) == "display 171, window manager none, status bar 60, rotation 0");
    // the window manager has it, SystemUI laid out without it
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, kStatus60, kRotation0))) == co::Look::Missed);
    // landscape: the cutout on a side, the status bar its default height
    CHECK(co::look(co::layout(check_output(kDisplay171, "mDisplayCutout=DisplayCutout{insets=Rect(171, 0 - 0, 0)",
                                           "type=statusBars frame=[0,0][2328,60]", "mRotation=1"))) == co::Look::Fine);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, "type=statusBars frame=[0,0][2328,60]",
                                           "mRotation=3"))) == co::Look::Missed);
    // the rotation not found: the status bar is not judged
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, kStatus60, ""))) == co::Look::Fine);
    // the display has no cutout (yet): nothing to miss
    CHECK(co::look(co::layout(check_output("", kWindowNone, kStatus60, kRotation0))) == co::Look::None);
    CHECK(co::look(co::layout(check_output("cutout DisplayCutout{insets=Rect(0, 0 - 0, 0)", kWindowNone, kStatus60,
                                           kRotation0))) == co::Look::None);
    // the output does not say: cut short, the window manager's line or the
    // status bar missing, a shell error
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, kStatus60, kRotation0, false))) ==
          co::Look::Unread);
    CHECK(co::look(co::layout(check_output(kDisplay171, "", kStatus60, kRotation0))) == co::Look::Unread);
    // SystemUI's status bar not laid out yet, as until well after the boot
    // completed (none, then 0 high): waited for, not a miss; a window
    // manager with no cutout is one whatever the status bar
    l = co::layout(check_output(kDisplay171, kWindow171, "", kRotation0));
    CHECK(l.status_bar == -1 && co::look(l) == co::Look::BarPending);
    CHECK(co::describe(l) == "display 171, window manager has it, status bar none, rotation 0");
    l = co::layout(check_output(kDisplay171, kWindow171, "type=statusBars frame=[0,0][0,0]", kRotation0));
    CHECK(l.status_bar == 0 && co::look(l) == co::Look::BarPending);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, "type=statusBars frame=[0,0][1072,0]",
                                           kRotation0))) == co::Look::BarPending);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, "", kRotation0))) == co::Look::Missed);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindowNone, "type=statusBars frame=[0,0][0,0]",
                                           kRotation0))) == co::Look::Missed);
    CHECK(co::look(co::layout(check_output(kDisplay171, kWindow171, "", "mRotation=1"))) == co::Look::Fine);
    CHECK(co::look(co::layout(check_output(kDisplay171, "mDisplayCutout=DisplayCutout{insets=Rect(0, 171",
                                           kStatus171, kRotation0))) == co::Look::Unread);
    CHECK(co::look(co::layout("")) == co::Look::Unread);
    // no dumpsys answered: no cutout to judge
    CHECK(co::look(co::layout(check_output("", "", "", ""))) == co::Look::None);
    l = co::layout(check_output(kDisplay171, kWindow171, "type=statusBars frame=[0,0][1072", "mRotation=7"));
    CHECK(l.status_bar == -1 && l.rotation == -1);
    CHECK(co::describe(co::layout("")) == "display none, window manager ?, status bar none, rotation ?");
}

TEST(cutout_verify_steps)
{
    using Step = co::Verify::Step;
    using Outcome = co::Verify::Outcome;
    using Look = co::Look;
    using ms = std::chrono::milliseconds;
    // in place: one check, nothing else
    Drive d = drive({Look::Fine});
    CHECK(d.v.outcome() == Outcome::InPlace && d.v.checks() == 1 && d.repairs == 0);
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Done}) && d.waited == ms(0));
    // a miss checked again before the repair: it may still land
    d = drive({Look::Missed, Look::Fine});
    CHECK(d.v.outcome() == Outcome::InPlace && d.repairs == 0 && d.waited == co::Verify::kConfirm);
    // missed twice: repaired once, checked until it holds
    d = drive({Look::Missed, Look::Missed, Look::Missed, Look::Fine});
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Check, Step::Repair, Step::Check, Step::Check, Step::Done}));
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1 && d.v.repairing());
    CHECK(d.waited == co::Verify::kConfirm + 2 * co::Verify::kRepairPoll);
    // still missing: logged as not repaired after kRepairChecks, no second
    // repair, no loop
    d = drive({Look::Missed});
    CHECK(d.v.outcome() == Outcome::NotRepaired && d.repairs == 1);
    CHECK(d.v.checks() == 2 + co::Verify::kRepairChecks);
    CHECK(d.steps.back() == Step::Done);
    // what a check says after the repair does not matter but Fine
    CHECK(drive({Look::Missed, Look::Missed, Look::None}).v.outcome() == Outcome::NotRepaired);
    CHECK(drive({Look::Missed, Look::Missed, Look::Unread}).v.outcome() == Outcome::NotRepaired);
    // no cutout on the display: looked for a while, then left alone
    d = drive({Look::None});
    CHECK(d.v.outcome() == Outcome::NoCutout && d.repairs == 0 && d.v.checks() == co::Verify::kNoneChecks);
    CHECK(d.waited == (co::Verify::kNoneChecks - 1) * co::Verify::kNoneWait);
    CHECK(drive({Look::None, Look::None, Look::Fine}).v.outcome() == Outcome::InPlace);
    CHECK(drive({Look::None, Look::Missed, Look::Missed, Look::Fine}).v.outcome() == Outcome::Repaired);
    // the status bar not laid out yet: waited for, never repaired on it
    d = drive({Look::BarPending, Look::BarPending, Look::BarPending, Look::Fine});
    CHECK(d.v.outcome() == Outcome::InPlace && d.repairs == 0 && d.v.checks() == 4);
    CHECK(d.waited == 3 * co::Verify::kBarPoll);
    d = drive({Look::BarPending});
    CHECK(d.v.outcome() == Outcome::NoStatusBar && d.repairs == 0 && d.v.checks() == co::Verify::kBarChecks);
    // then laid out short: a miss, repaired
    d = drive({Look::BarPending, Look::Missed, Look::Missed, Look::Fine});
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1);
    // a repair before SystemUI laid it out: waited for after it as well
    d = drive({Look::Missed, Look::Missed, Look::BarPending, Look::BarPending, Look::Fine});
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1);
    CHECK(d.waited == co::Verify::kConfirm + co::Verify::kRepairPoll + 2 * co::Verify::kBarPoll);
    d = drive({Look::Missed, Look::Missed, Look::BarPending});
    CHECK(d.v.outcome() == Outcome::NoStatusBar && d.repairs == 1);
    // unread: tried a few times, never repaired on it
    d = drive({Look::Unread});
    CHECK(d.v.outcome() == Outcome::Unread && d.repairs == 0 && d.v.checks() == co::Verify::kUnreadChecks);
    CHECK(drive({Look::Unread, Look::Fine}).v.outcome() == Outcome::InPlace);
    // once done, it stays done
    co::Verify v;
    CHECK(v.checked(Look::Fine).step == Step::Done);
    CHECK(v.checked(Look::Missed).step == Step::Done && v.repaired(true).step == Step::Done);
    CHECK(v.outcome() == Outcome::InPlace && v.checks() == 1);
    // a second repair is never asked for
    co::Verify w;
    w.checked(Look::Missed);
    CHECK(w.checked(Look::Missed).step == Step::Repair);
    CHECK(w.repaired(true).step == Step::Check);
    CHECK(w.repaired(true).step == Step::Done && w.outcome() == Outcome::NotRepaired);
    // a repair command that did not run: tried again once, then the outcome
    // says so (never "repaired")
    d = drive({Look::Missed, Look::Missed, Look::Fine}, 100, 1);
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Check, Step::Repair, Step::Repair, Step::Check, Step::Done}));
    CHECK(d.v.outcome() == Outcome::Repaired && d.repairs == 1 && d.v.repair_tries() == 1);
    CHECK(d.waited == co::Verify::kConfirm + 2 * co::Verify::kRepairPoll);
    d = drive({Look::Missed, Look::Missed, Look::Fine}, 100, co::Verify::kRepairTries);
    CHECK(d.v.outcome() == Outcome::RepairNotRun && d.repairs == 0 && !d.v.repairing());
    CHECK(d.steps == (std::vector<Step>{Step::Check, Step::Check, Step::Repair, Step::Repair, Step::Done}));
    CHECK(std::string(co::name(Outcome::RepairNotRun)) == "the window manager missed it, the repair did not run");
    CHECK(std::string(co::name(Outcome::Repaired)) == "the window manager missed it, repaired");
    CHECK(std::string(co::name(Outcome::NotRepaired)) == "the window manager missed it, not repaired");
}

TEST(cutout_verify_bounded)
{
    // every sequence of looks up to 6 checks long, then each look held:
    // it ends, within its bounds, with one repair at most and only after
    // two misses
    using Look = co::Look;
    const Look all[] = {Look::Fine, Look::None, Look::Missed, Look::BarPending, Look::Unread};
    const int most = co::Verify::kNoneChecks + co::Verify::kUnreadChecks + 2 + co::Verify::kRepairChecks +
                     co::Verify::kBarChecks;
    int runs = 0;
    for (int len = 1; len <= 6; len++) {
        int combos = 1;
        for (int i = 0; i < len; i++) combos *= 5;
        for (int c = 0; c < combos; c++) {
            for (Look tail : all) {
                std::vector<Look> looks;
                for (int i = 0, x = c; i < len; i++, x /= 5) looks.push_back(all[x % 5]);
                looks.push_back(tail);
                Drive d = drive(looks, 200, c % 3);
                runs++;
                CHECK(d.steps.back() == co::Verify::Step::Done);
                CHECK(d.v.outcome() != co::Verify::Outcome::Pending);
                CHECK(d.repairs <= 1);
                CHECK(d.v.checks() <= most);
                // the repair comes right after the second miss
                size_t checks = 0;
                for (size_t i = 0; i < d.steps.size(); i++) {
                    if (d.steps[i] == co::Verify::Step::Check) {
                        checks++;
                    }
                    if (d.steps[i] == co::Verify::Step::Repair) {
                        // after the second miss, or a repair command that did not run
                        CHECK(i > 0);
                        if (d.steps[i - 1] == co::Verify::Step::Check)
                            CHECK(looks[std::min(checks - 1, looks.size() - 1)] == Look::Missed);
                    }
                    if (i > 0 && d.steps[i] == co::Verify::Step::Repair && d.steps[i - 1] == co::Verify::Step::Repair)
                        CHECK(i > 1 && d.steps[i - 2] == co::Verify::Step::Check);
                }
                if (d.repairs == 0) CHECK(d.v.outcome() != co::Verify::Outcome::Repaired);
                CHECK(d.v.repair_tries() <= co::Verify::kRepairTries);
                if (d.v.outcome() == co::Verify::Outcome::InPlace) CHECK(d.repairs == 0);
            }
        }
    }
    CHECK(runs > 80000);
}

TEST(cutout_check_over_the_guest_vsock)
{
    // the check reaches the guest's adbd as it is, its lines come back
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    Result res;
    FakeAdbd adbd;
    adbd.output = check_output(kDisplay171, kWindowNone, kStatus60, kRotation0);
    run_shell(rig, adbd, std::chrono::milliseconds(10000), cancel, res, std::chrono::milliseconds::max(), true,
              co::check_command());
    CHECK(res.ok);
    CHECK(adbd.command == "shell:" + co::check_command() + std::string(1, '\0'));
    CHECK(co::look(co::layout(res.output)) == co::Look::Missed);
}

namespace {

// A run for run_verify() and await_framework(): each command's answers in
// turn (the last one repeated; none: the command does not run), waits that
// return at once (counted), the log's lines
struct FakeRun {
    std::vector<std::pair<std::string, std::vector<std::string>>> answers;  // command prefix, outputs
    std::vector<std::string> commands, lines;
    std::chrono::milliseconds waited{0};
    int stop_after_waits = -1;   // the run stops at this wait
    int stale_after_shells = -1;  // the framework starts again after this many commands
    bool stopping = false;

    co::Io io()
    {
        co::Io io;
        io.shell = [this](const std::string& c, std::string& out, std::string& why) {
            commands.push_back(c);
            for (auto& [prefix, outs] : answers) {
                if (c.rfind(prefix, 0) != 0) continue;
                if (outs.empty()) break;
                out = outs.front();
                if (outs.size() > 1) outs.erase(outs.begin());
                return true;
            }
            why = "no answer";
            return false;
        };
        io.wait = [this](std::chrono::milliseconds d) {
            if (stop_after_waits == 0) stopping = true;
            if (stop_after_waits >= 0) stop_after_waits--;
            waited += d;
            return !stopping;
        };
        io.log = [this](const std::string& line) { lines.push_back(line); };
        io.stopped = [this] { return stopping; };
        io.stale = [this] { return stale_after_shells >= 0 && static_cast<int>(commands.size()) >= stale_after_shells; };
        return io;
    }
    int count(const std::string& command) const
    {
        return static_cast<int>(std::count(commands.begin(), commands.end(), command));
    }
};

bool starts(const std::string& s, const std::string& prefix) { return s.rfind(prefix, 0) == 0; }
bool ends(const std::string& s, const std::string& suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

TEST(cutout_run_verify_lines)
{
    using Outcome = co::Verify::Outcome;
    const std::string bad = check_output(kDisplay171, kWindowNone, kStatus60, kRotation0);
    const std::string good = check_output(kDisplay171, kWindow171, kStatus171, kRotation0);
    const std::string check = co::check_command(), repair = co::kRepairCommand;
    {
        // a good boot: one check, one line, nothing changed
        FakeRun r;
        r.answers = {{check, {good}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::InPlace);
        CHECK(r.commands == std::vector<std::string>{check});
        REQUIRE(r.lines.size() == 1u);
        CHECK(starts(r.lines[0], "guest cutout: the window manager and the status bar have it (display 171, window "
                                 "manager has it, status bar 171, rotation 0; 1 checks, "));
        CHECK(ends(r.lines[0], " s after the boot completed)"));
    }
    {
        // a bad boot: exactly one repair, then one "repaired" line
        FakeRun r;
        r.answers = {{check, {bad, bad, good}}, {repair, {""}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Repaired);
        CHECK(r.commands == (std::vector<std::string>{check, check, repair, check}));
        REQUIRE(r.lines.size() == 2u);
        CHECK(r.lines[0] == "guest cutout: the window manager missed it (display 171, window manager none, status "
                            "bar 60, rotation 0): the framework's overlays applied again (cmd activity update-appinfo "
                            "0 android)");
        CHECK(starts(r.lines[1], "guest cutout: the window manager missed it, repaired (display 171, window manager "
                                 "has it, status bar 171, rotation 0; 3 checks, "));
        CHECK(r.waited == co::Verify::kConfirm + co::Verify::kRepairPoll);
    }
    {
        // the window manager has it, SystemUI's status bar is short (an
        // overlay change it missed): the same repair
        FakeRun r;
        const std::string short_bar = check_output(kDisplay171, kWindow171, kStatus60, kRotation0);
        r.answers = {{check, {short_bar, short_bar, good}}, {repair, {""}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Repaired);
        CHECK(r.count(repair) == 1);
    }
    {
        // the repair command does not run: tried once more, and the line
        // says so; nothing claims a repair
        FakeRun r;
        r.answers = {{check, {bad, bad, good}}, {repair, {}}};
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::RepairNotRun);
        CHECK(r.count(repair) == co::Verify::kRepairTries && r.count(check) == 2);
        REQUIRE(r.lines.size() == 4u);
        CHECK(starts(r.lines[0], "guest cutout: the window manager missed it (display 171, window manager none"));
        CHECK(r.lines[1] == "guest cutout: the repair did not run: no answer" && r.lines[2] == r.lines[1]);
        CHECK(starts(r.lines[3], "guest cutout: the window manager missed it, the repair did not run (display 171, "
                                 "window manager none"));
        for (const auto& l : r.lines) CHECK(l.find("repaired") == std::string::npos);
    }
    {
        // the run stops during a wait: no line, nothing more run
        FakeRun r;
        r.answers = {{check, {bad}}, {repair, {""}}};
        r.stop_after_waits = 0;
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Pending);
        CHECK(r.commands == std::vector<std::string>{check} && r.lines.empty());
    }
    {
        // the framework starts again during the check: it ends at once,
        // with no line and no repair (its own check follows)
        FakeRun r;
        r.answers = {{check, {bad}}, {repair, {""}}};
        r.stale_after_shells = 1;
        CHECK(co::run_verify(r.io(), "the boot completed") == Outcome::Pending);
        CHECK(r.count(repair) == 0 && r.lines.empty());
    }
    {
        // checks that do not run: tried a few times, never repaired on them
        FakeRun r;
        CHECK(co::run_verify(r.io(), "the restarted framework enabled the screen") == Outcome::Unread);
        CHECK(r.count(check) == co::Verify::kUnreadChecks && r.count(repair) == 0);
        REQUIRE(r.lines.size() == 1u);
        CHECK(ends(r.lines[0], " s after the restarted framework enabled the screen)"));
    }
}

TEST(cutout_framework_restart)
{
    const std::string cmd = co::framework_command();
    CHECK(cmd == "dumpsys window windows 2>/dev/null | grep -m1 -o 'mSystemBooted=[a-z]* mDisplayEnabled=[a-z]*'");
    CHECK(co::framework_booted("mSystemBooted=true mDisplayEnabled=true\n"));
    CHECK(co::framework_booted("mSystemBooted=true mDisplayEnabled=true\r\n"));
    CHECK(!co::framework_booted("mSystemBooted=true mDisplayEnabled=false\n"));
    CHECK(!co::framework_booted("mSystemBooted=false mDisplayEnabled=false\n"));
    CHECK(!co::framework_booted(""));
    {
        // no window manager yet, then one that has not enabled the screen,
        // then one that has: polled until then
        FakeRun r;
        r.answers = {{cmd,
                      {"", "mSystemBooted=false mDisplayEnabled=false\n", "mSystemBooted=true mDisplayEnabled=false\n",
                       "mSystemBooted=true mDisplayEnabled=true\n"}}};
        CHECK(co::await_framework(r.io()) == co::Await::Booted);
        CHECK(r.count(cmd) == 4 && r.waited == 3 * co::kFrameworkPoll);
    }
    {
        // never: bounded
        FakeRun r;
        r.answers = {{cmd, {"mSystemBooted=false mDisplayEnabled=false\n"}}};
        CHECK(co::await_framework(r.io()) == co::Await::TimedOut);
        CHECK(r.count(cmd) == co::kFrameworkPolls);
        CHECK(r.waited == (co::kFrameworkPolls - 1) * co::kFrameworkPoll);
        FakeRun none;  // the shell never answers
        CHECK(co::await_framework(none.io()) == co::Await::TimedOut && none.count(cmd) == co::kFrameworkPolls);
    }
    {
        // another start meanwhile, the run's stop
        FakeRun r;
        r.answers = {{cmd, {"mSystemBooted=false mDisplayEnabled=false\n"}}};
        r.stale_after_shells = 2;
        CHECK(co::await_framework(r.io()) == co::Await::Restarted && r.count(cmd) == 2);
        FakeRun s;
        s.answers = {{cmd, {"mSystemBooted=false mDisplayEnabled=false\n"}}};
        s.stop_after_waits = 1;
        CHECK(co::await_framework(s.io()) == co::Await::Stopped && s.count(cmd) == 2);
    }
}

TEST(cutout_run_verify_over_the_guest_vsock)
{
    // the steps over guest_shell(), each command a connection of its own to
    // a scripted adbd: a bad boot's two checks, one repair, a good check
    Rig rig;
    REQUIRE(rig.g.probe());
    std::atomic<bool> cancel{false};
    const std::string bad = check_output(kDisplay171, kWindowNone, kStatus60, kRotation0);
    const std::string good = check_output(kDisplay171, kWindow171, kStatus171, kRotation0);
    std::vector<std::string> opened;
    int checks = 0;
    const auto answer = [&](const std::string& open) {
        opened.push_back(open);
        if (open == "shell:" + co::check_command() + std::string(1, '\0')) return ++checks <= 2 ? bad : good;
        return std::string();
    };
    co::Io io;
    io.shell = [&](const std::string& c, std::string& out, std::string& why) {
        return guest_shell(rig.vsock, vs::kAdbGuestPort, c, std::chrono::milliseconds(10000), cancel, &out, &why);
    };
    io.wait = [](std::chrono::milliseconds) { return true; };
    std::vector<std::string> lines;
    std::mutex lines_mu;
    io.log = [&](const std::string& l) {
        std::lock_guard lock(lines_mu);
        lines.push_back(l);
    };
    io.stopped = [&] { return cancel.load(); };
    io.stale = [] { return false; };
    std::atomic<bool> done{false};
    co::Verify::Outcome outcome = co::Verify::Outcome::Pending;
    std::thread t([&] {
        outcome = co::run_verify(io, "the boot completed");
        done.store(true);
    });
    const auto limit = Clock::now() + std::chrono::seconds(30);
    auto adbd = std::make_unique<FakeAdbd>();
    adbd->answer = answer;
    while (!done.load() && Clock::now() < limit) {
        if (adbd->step(rig.g)) {
            adbd = std::make_unique<FakeAdbd>();
            adbd->answer = answer;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    if (!done.load()) cancel.store(true);
    t.join();
    CHECK(outcome == co::Verify::Outcome::Repaired);
    const std::string repair = "shell:" + std::string(co::kRepairCommand) + std::string(1, '\0');
    CHECK(std::count(opened.begin(), opened.end(), repair) == 1);
    CHECK(opened.size() == 4u && checks == 3);
    REQUIRE(lines.size() == 2u);
    CHECK(starts(lines[0], "guest cutout: the window manager missed it (display 171, window manager none, status bar "
                           "60, rotation 0): the framework's overlays applied again"));
    CHECK(starts(lines[1], "guest cutout: the window manager missed it, repaired (display 171, window manager has it"));
}

namespace {

// The host's /bin/sh -c script, its standard output (in dir); nullopt
// when it did not start or end within 10 s (then killed)
std::optional<std::string> host_sh(const std::string& script, const std::string& dir)
{
    const std::string out_path = dir + "/sh.out";
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&fa, 2, (dir + "/sh.err").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    std::string sh = "/bin/sh", flag = "-c", body = script, path = "PATH=/usr/bin:/bin";
    char* argv[] = {sh.data(), flag.data(), body.data(), nullptr};
    char* envp[] = {path.data(), nullptr};
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, sh.c_str(), &fa, nullptr, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return std::nullopt;
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    int st = 0;
    bool ended = false;
    while (!ended && Clock::now() < deadline) {
        if (waitpid(pid, &st, WNOHANG) == pid) {
            ended = true;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    if (!ended) {
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
        return std::nullopt;
    }
    std::ifstream in(out_path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string file_text(const std::string& path)
{
    std::ifstream in(path);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

const std::string kEmu01 = "com.android.internal.display.cutout.emulation.emu01";
const std::string kPixel = "com.android.systemui.emulation.pixel_8_pro";
const std::string kCorner = "com.android.internal.display.cutout.emulation.corner";

// An overlay's line in cmd overlay list: 'x' enabled, ' ' disabled, '-'
// not in the image (no line)
std::string overlay_line(const std::string& indent, char state, const std::string& name)
{
    if (state == '-') return "";
    return indent + "[" + std::string(1, state) + "] " + name + "\n";
}

}  // namespace

TEST(cutout_command_beside_the_haptics_overlay)
{
    namespace co = van::runtime::android::cutout;
    using List = std::vector<std::string>;
    char tmpl[] = "/tmp/van-guest-adb-XXXXXX";
    REQUIRE(mkdtemp(tmpl) != nullptr);
    const std::string dir = tmpl;
    const std::string calls = dir + "/calls";
    const std::string id = "66:1234";
    // the guest's tools as the command uses them: cmd overlay list gives
    // the list, an enable or a disable is recorded; no default overlay in
    // the log; SystemUI not started yet
    const std::string fakes =
        "cmd() { case \"$1 $2\" in \"overlay list\") printf '%s' \"$VAN_LIST\" ;; \"overlay enable\"|\"overlay disable\") "
        "echo \"$2 $3\" >>\"$VAN_CALLS\" ;; *) return 1 ;; esac; }; logcat() { :; }; pidof() { return 1; }; ";
    struct PlanCase {
        const char* what;
        co::Decision d;
    };
    const PlanCase plans[] = {
        {"check", co::plan({kEmu01, kPixel}, "", id, true)},
        {"turn-off", co::plan({}, co::record_line({kEmu01, kPixel}, id), id, false)},
        {"both", co::plan({kEmu01}, co::record_line({kEmu01, kPixel}, id), id, false)},
    };
    REQUIRE(plans[0].d.plan == co::Plan::Check && plans[0].d.check == (List{kEmu01, kPixel}));
    REQUIRE(plans[1].d.plan == co::Plan::Disable && plans[1].d.disable == (List{kEmu01, kPixel}));
    REQUIRE(plans[2].d.plan == co::Plan::Check && plans[2].d.check == List{kEmu01} &&
            plans[2].d.disable == List{kPixel});
    int runs = 0;
    for (const PlanCase& pc : plans) {
        const std::string command = co::command(pc.d.check, pc.d.disable);
        // by name only: never the haptics overlay, a target, a category or
        // an exclusive enable
        CHECK(command.find(kHapticsOverlay) == std::string::npos);
        CHECK(command.find(kLatinIme) == std::string::npos);
        CHECK(command.find("enable-exclusive") == std::string::npos && command.find("--category") == std::string::npos);
        for (const char* indent : {"", "    "}) {
            for (char e : {'x', ' ', '-'}) {
                for (char p : {'x', ' ', '-'}) {
                    for (char h : {'x', ' ', '-'}) {
                        const std::string list = std::string("android\n") + overlay_line(indent, ' ', kCorner) +
                                                 overlay_line(indent, e, kEmu01) + kLatinIme + "\n" +
                                                 overlay_line(indent, h, kHapticsOverlay) + "com.android.systemui\n" +
                                                 overlay_line(indent, p, kPixel);
                        unlink(calls.c_str());
                        const auto out = host_sh(fakes + "VAN_LIST='" + list + "'; VAN_CALLS='" + calls + "'; " + command,
                                                 dir);
                        runs++;
                        REQUIRE(out.has_value());
                        // what the overlay service is asked, and what the
                        // markers say, of each of the cutout's overlays alone
                        std::string want_calls;
                        std::vector<std::pair<std::string, co::State>> want;
                        for (const auto& o : pc.d.disable) {
                            const char st = o == kEmu01 ? e : p;
                            if (st == 'x') want_calls += "disable " + o + "\n";
                            want.emplace_back(o, st == 'x'   ? co::State::Disabled
                                                 : st == ' ' ? co::State::Off
                                                             : co::State::Absent);
                        }
                        for (const auto& o : pc.d.check) {
                            const char st = o == kEmu01 ? e : p;
                            if (st == ' ') want_calls += "enable " + o + "\n";
                            want.emplace_back(o, st == 'x'   ? co::State::On
                                                 : st == ' ' ? co::State::Early
                                                             : co::State::Absent);
                        }
                        const std::string got_calls = file_text(calls);
                        CHECK(got_calls == want_calls);
                        CHECK(got_calls.find(kHapticsOverlay) == std::string::npos);
                        const co::Answer a = co::answer(*out);
                        CHECK(!a.wait);
                        CHECK(a.overlays == want);
                        CHECK(out->find(kHapticsOverlay) == std::string::npos);
                        // the record: the cutout's overlays in effect, never
                        // the haptics overlay
                        const List kept = co::in_effect(pc.d, a);
                        CHECK(kept == pc.d.check);
                        const std::string line = kept.empty() ? "" : co::record_line(kept, id);
                        CHECK(line.find(kHapticsOverlay) == std::string::npos);
                        List back;
                        std::string user;
                        if (!kept.empty()) CHECK(co::parse_record(line, back, user) && back == kept && user == id);
                    }
                }
            }
        }
    }
    CHECK(runs == 3 * 2 * 27);
    // no overlay service yet: the command waits, asks nothing
    unlink(calls.c_str());
    const auto none = host_sh(fakes + "VAN_LIST=''; VAN_CALLS='" + calls + "'; " + co::command({kEmu01}, {kPixel}), dir);
    REQUIRE(none.has_value());
    CHECK(co::answer(*none).wait && file_text(calls).empty());
    unlink(calls.c_str());
    unlink((dir + "/sh.out").c_str());
    unlink((dir + "/sh.err").c_str());
    rmdir(dir.c_str());
}

TEST(haptics_overlay_beside_the_cutout_overlays)
{
    // LatinIME's list with the cutout's overlays in it too, in each state
    // (cmd overlay list of one target lists only its own; a list of all
    // has them): the haptics job's outcome and commands are those of the
    // list without them
    using Outcome = GuestOverlay::Outcome;
    struct Start {
        bool installed;
        unsigned version;
        bool enabled;
    };
    const Start starts[] = {
        {false, 0, false},
        {true, kHapticsOverlayVersion, true},
        {true, kHapticsOverlayVersion, false},
        {true, kHapticsOverlayVersion - 1, true},
    };
    std::vector<Outcome> seen;
    for (const Start& st : starts) {
        for (char e : {'x', ' '}) {
            for (char p : {'x', ' '}) {
                const std::string others = std::string("android\n") + overlay_line("", e, kEmu01) +
                                           "com.android.systemui\n" + overlay_line("", p, kPixel);
                GuestPackages plain, full;
                for (GuestPackages* g : {&plain, &full}) {
                    g->installed = st.installed;
                    g->version = st.version;
                    g->enabled = st.enabled;
                }
                const GuestOverlay a = plain.boot();
                // the same guest whose overlay lists also have the cutout's
                full.commands.clear();
                const GuestOverlay b = ensure_haptics_overlay(
                    [&](const std::string& c, std::string* o, std::string* w) {
                        if (!full.shell(c, o, w)) return false;
                        if (c == haptics_overlay_read_command() || c == haptics_overlay_enable_command()) *o += others;
                        return true;
                    },
                    false);
                CHECK(a.outcome == b.outcome && a.detail == b.detail && a.install_sent == b.install_sent);
                CHECK(plain.commands == full.commands);
                CHECK(plain.enabled == full.enabled && plain.installed == full.installed);
                for (const auto& c : full.commands) {
                    CHECK(c.find(kEmu01) == std::string::npos && c.find(kPixel) == std::string::npos);
                    CHECK(c.find("cmd overlay disable") == std::string::npos);
                }
                for (const std::string& c :
                     {haptics_overlay_read_command(), haptics_overlay_install_command(), haptics_overlay_enable_command()}) {
                    CHECK(c.find(kEmu01) == std::string::npos && c.find(kPixel) == std::string::npos);
                    CHECK(c.find("cmd overlay disable") == std::string::npos);
                }
                seen.push_back(b.outcome);
            }
        }
    }
    // each start's outcome as without the cutout's overlays: fresh data
    // installed, enabled kept, disabled kept (the user's), an older
    // enabled one installed again
    REQUIRE(seen.size() == 16u);
    for (int i = 0; i < 4; i++) {
        CHECK(seen[static_cast<size_t>(i)] == Outcome::Installed);
        CHECK(seen[static_cast<size_t>(4 + i)] == Outcome::Kept);
        CHECK(seen[static_cast<size_t>(8 + i)] == Outcome::Disabled);
        CHECK(seen[static_cast<size_t>(12 + i)] == Outcome::Installed);
    }
}

// The check's command run by the host's /bin/sh against the dumps of API 33
// (the status bar's source "type=ITYPE_STATUS_BAR") and of API 34 on
// ("type=statusBars"), each a good boot: the status bar's frame is read in
// both (before, API 33's status bar was never seen: "did not show")
TEST(cutout_check_command_on_the_dumps_of_api_33_and_34)
{
    namespace co = van::runtime::android::cutout;
    char tmpl[] = "/tmp/van-guest-adb-XXXXXX";
    REQUIRE(mkdtemp(tmpl) != nullptr);
    const std::string dir = tmpl;
    const std::string display =
        "  DisplayDeviceInfo{\"Built-in Screen\": uniqueId=\"local:4619827259835644672\", 720 x 1280, "
        "modeId 1, cutout DisplayCutout{insets=Rect(0, 171 - 0, 0) waterfall=Insets{left=0, top=0, right=0, "
        "bottom=0} boundingRect={Bounds=[Rect(0, 0 - 0, 0), Rect(275, 0 - 445, 171)]}}, FLAG_DEFAULT_DISPLAY}\\n";
    struct Dump {
        const char* level;
        const char* source;  // the status bar's insets source line
    };
    const Dump dumps[] = {
        {"33", "      InsetsSource type=ITYPE_STATUS_BAR frame=[0,0][720,171] visible=true "
               "insetsRoundedCornerFrame=false"},
        {"34", "      InsetsSource id=6f960000 type=statusBars frame=[0,0][720,171] visible=true "
               "flags=SUPPRESS_SCRIM|ANIMATE_RESIZING"},
    };
    for (const Dump& dump : dumps) {
        const std::string window = std::string("WINDOW MANAGER DISPLAY CONTENTS (dumpsys window displays)\\n") +
                                   "  Display: mDisplayId=0 rootTasks=2\\n"
                                   "    init=720x1280 320dpi base=720x1280 320dpi cur=720x1280 app=720x1160\\n"
                                   "    mDisplayCutout=DisplayCutout{insets=Rect(0, 171 - 0, 0) waterfall=Insets{left=0, "
                                   "top=0, right=0, bottom=0}}\\n"
                                   "    mRotation=0 mAltRotation=false\\n"
                                   "    InsetsSourceProviders:\\n" +
                                   dump.source + "\\n";
        const std::string fakes = "dumpsys() { case \"$*\" in display) printf '" + display +
                                  "' ;; \"window displays\") printf '" + window + "' ;; *) return 1 ;; esac; }; ";
        const auto out = host_sh(fakes + co::check_command(), dir);
        REQUIRE(out.has_value());
        const co::Layout l = co::layout(*out);
        if (l.status_bar != 171) std::fprintf(stderr, "API %s: %s\n", dump.level, out->c_str());
        CHECK(l.complete && l.display && l.display_top == 171 && l.window_read && l.window);
        CHECK(l.status_bar == 171 && l.rotation == 0);
        CHECK(co::look(l) == co::Look::Fine);
    }
    unlink((dir + "/sh.out").c_str());
    unlink((dir + "/sh.err").c_str());
    rmdir(dir.c_str());
}

// ---- WebGPU in the guest's web views: WebView's command-line file ----

namespace {

const std::string kRuntimesLine = std::string(kWebViewNoWebGpu) + "\n";
const std::string kProvider145 =
    "  Current WebView package (name, version): (com.android.webview, 145.0.7632.218)\n";

// The guest's side of WebView's command-line file: its properties, its
// WebView provider (dumpsys webviewupdate's line) and the file (or another
// kind of entry at its path), answering the read, the write and the
// removal as the guest's shell does (the write's noclobber, the removal's
// cmp of the exact line)
struct GuestWebViewModel {
    std::string debuggable = "1";
    std::string build_type = "userdebug";
    std::string provider_line = kProvider145;
    std::optional<std::string> file;
    std::string mode;
    bool other = false;  // a directory at the path
    // the command of that kind does not answer (not run), or runs and its
    // answer is lost
    std::string fails;
    std::string lost;
    // what the user writes there after the read (before the next command)
    std::optional<std::string> user_writes;
    std::vector<std::string> commands;
    int writes = 0;
    int removes = 0;

    std::string read() const
    {
        std::string s = debuggable + "\n" + build_type + "\n~\n" + provider_line + "~\n";
        if (other) return s + "other\n";
        if (!file) return s + "none\n";
        return s + "file\n" + file->substr(0, kWebViewCommandLineMax + 1);
    }

    bool shell(const std::string& c, std::string* out, std::string* why)
    {
        const std::string kind = c == webview_read_command()     ? "read"
                                 : c == webview_write_command()  ? "write"
                                 : c == webview_remove_command() ? "remove"
                                                                 : "?";
        commands.push_back(kind);
        if (kind == "?") {
            *why = "an unexpected command";
            return false;
        }
        if (fails == kind) {
            *why = "no answer";
            return false;
        }
        if (kind != "read" && user_writes) {
            file = std::exchange(user_writes, std::nullopt);
            mode = "666";
        }
        if (kind == "read") {
            *out = read();
        } else if (kind == "write") {
            std::string said;
            if (file || other) {
                said = std::string("/system/bin/sh: can't create ") + kWebViewCommandLine + ": File exists\n";
            } else {
                file = kRuntimesLine;
                mode = "644";
                writes++;
            }
            *out = said + "~\n" + (file ? mode : std::string("stat: No such file")) + "\n~\n" +
                   (file ? file->substr(0, kWebViewCommandLineMax + 1) : std::string("head: No such file\n"));
        } else {
            if (file && *file == kRuntimesLine) {
                file.reset();
                removes++;
            }
            *out = std::string("~\n") + (file || other ? "present" : "none") + "\n";
        }
        if (lost == kind) {
            *why = "no answer";
            return false;
        }
        return true;
    }

    GuestShell as_shell()
    {
        return [this](const std::string& c, std::string* o, std::string* w) { return shell(c, o, w); };
    }

    // one boot's try
    GuestWebView boot(WebViewWebGpu want)
    {
        commands.clear();
        return ensure_webview_webgpu(as_shell(), want);
    }
};

}  // namespace

// The commands: one line each, the file's path, the runtime's line; the
// write never over a file (noclobber) and readable by the apps; the
// removal only of the exact line; no setting, package or WebView process
// touched
TEST(webview_file_commands)
{
    for (const std::string& c : {webview_read_command(), webview_write_command(), webview_remove_command()}) {
        CHECK(c.find('\n') == std::string::npos);
        CHECK(c.find(std::string("f=") + kWebViewCommandLine + ";") != std::string::npos);
        CHECK(c.find("settings ") == std::string::npos && c.find(" pm ") == std::string::npos);
        CHECK(c.find("am ") == std::string::npos && c.find("setprop") == std::string::npos);
    }
    CHECK(webview_read_command().find("getprop ro.debuggable; getprop ro.build.type; echo '~';") == 0);
    CHECK(webview_read_command().find("dumpsys webviewupdate") != std::string::npos);
    CHECK(webview_read_command().find("head -c 4097 $f") != std::string::npos);
    const std::string write = webview_write_command();
    CHECK(write.find(std::string("set -C; printf '%s\\n' '") + kWebViewNoWebGpu + "' > $f && chmod 644 $f; set +C;") !=
          std::string::npos);
    CHECK(write.find("rm ") == std::string::npos);
    const std::string remove = webview_remove_command();
    CHECK(remove.find(std::string("if printf '%s\\n' '") + kWebViewNoWebGpu + "' | cmp -s - $f; then rm -f $f; fi;") !=
          std::string::npos);
    CHECK(std::string(kWebViewNoWebGpu) == "virtualandroidnext --disable-features=WebGPUService");
    CHECK(std::string(kWebViewCommandLine) == "/data/local/tmp/webview-command-line");
    CHECK(kWebViewFirstAffectedMajor == 143u && kWebViewFixedMajor == 146u);
}

TEST(webview_state_parsed)
{
    using File = GuestWebViewState::File;
    GuestWebViewModel m;
    std::string why;
    auto st = parse_webview_state(m.read(), &why);
    REQUIRE(st.has_value());
    CHECK(st->debuggable == "1" && st->build_type == "userdebug" && st->reads_file());
    CHECK(st->provider == "com.android.webview" && st->version == "145.0.7632.218" && st->provider_read);
    CHECK(st->file == File::None);
    m.file = kRuntimesLine;
    st = parse_webview_state(m.read(), &why);
    REQUIRE(st.has_value());
    CHECK(st->file == File::Runtimes);
    // API 37.0 r6's whole dump, also with another provider's name
    m.provider_line = "  Current WebView package (name, version): (com.google.android.webview, 146.0.7680.1)\n";
    st = parse_webview_state(m.read(), &why);
    REQUIRE(st.has_value());
    CHECK(st->provider == "com.google.android.webview" && st->version == "146.0.7680.1");
    m.provider_line = "  Current WebView package is null\n";
    st = parse_webview_state(m.read(), &why);
    REQUIRE(st.has_value());
    CHECK(st->provider.empty() && st->provider_read);
    // dumpsys not answering: the state, without its provider
    m.provider_line = "Can't find service: webviewupdate\n";
    why.clear();
    st = parse_webview_state(m.read(), &why);
    REQUIRE(st.has_value());
    CHECK(!st->provider_read && why.find("dumpsys webviewupdate gave no current package") == 0);
    // outputs that are not the read's
    for (const std::string& bad : {std::string(""), std::string("1\n"), std::string("1\nuserdebug\n~\n"),
                                   std::string("1\n~\n") + kProvider145 + "~\nnone\n",
                                   std::string("1\nuserdebug\n~\n") + kProvider145 + "~\nsomething\n",
                                   std::string("1\nuserdebug\n~\n") + kProvider145 + "~\n"}) {
        why.clear();
        CHECK(!parse_webview_state(bad, &why).has_value() && !why.empty());
    }
    // the build types and properties WebView reads the file with
    GuestWebViewState s;
    s.debuggable = "1";
    for (const char* t : {"userdebug", "eng"}) {
        s.build_type = t;
        CHECK(s.reads_file());
    }
    for (const char* t : {"user", "", "debug"}) {
        s.build_type = t;
        CHECK(!s.reads_file());
    }
    s.build_type = "userdebug";
    for (const char* d : {"0", "", "true"}) {
        s.debuggable = d;
        CHECK(!s.reads_file());
    }
    CHECK(webview_major("145.0.7632.218") == 145u);
    CHECK(webview_major("146") == 146u && webview_major("99.1") == 99u);
    CHECK(!webview_major("") && !webview_major("dev") && !webview_major("1234567.0"));
}

// Missing: written at each start where it is missing (the next boots
// keep it, a data reset or the user's removal writes it again), the
// guest's data the only record; for WebView 143 to 145
TEST(webview_file_missing_is_written)
{
    using Outcome = GuestWebView::Outcome;
    GuestWebViewModel m;
    GuestWebView r = m.boot(WebViewWebGpu::Off);
    CHECK(r.outcome == Outcome::Written && r.detail == "com.android.webview 145.0.7632.218");
    CHECK(m.commands == Cmds({"read", "write"}));
    CHECK(m.file == kRuntimesLine && m.mode == "644" && m.writes == 1);
    for (int i = 0; i < 2; i++) {
        r = m.boot(WebViewWebGpu::Off);
        CHECK(r.outcome == Outcome::Kept && m.commands == Cmds({"read"}) && m.writes == 1);
    }
    m.file.reset();  // a data reset, or the user's rm
    CHECK(m.boot(WebViewWebGpu::Off).outcome == Outcome::Written && m.writes == 2);
    // an eng build too
    GuestWebViewModel eng;
    eng.build_type = "eng";
    CHECK(eng.boot(WebViewWebGpu::Off).outcome == Outcome::Written);
    // WebView 143 and 144 too (their WebGPU makes the ES 3.1 context)
    for (const char* v : {"143.0.7499.0", "144.0.7559.1"}) {
        GuestWebViewModel w;
        w.provider_line = std::string("  Current WebView package (name, version): (com.android.webview, ") + v + ")\n";
        const GuestWebView r143 = w.boot(WebViewWebGpu::Off);
        CHECK(r143.outcome == Outcome::Written && w.file == kRuntimesLine);
        CHECK(r143.detail == std::string("com.android.webview ") + v);
    }
}

// A file there is kept as it is with either value: the runtime's line
// as the runtime's, any other (also the same switch the user wrote by
// hand with another first word) as the user's
TEST(webview_file_existing_is_kept)
{
    using Outcome = GuestWebView::Outcome;
    GuestWebViewModel ours;
    ours.file = kRuntimesLine;
    ours.mode = "666";
    CHECK(ours.boot(WebViewWebGpu::Off).outcome == Outcome::Kept && ours.commands == Cmds({"read"}));
    CHECK(ours.file == kRuntimesLine && ours.writes == 0);
    struct Case {
        std::string content;
        std::string detail;
    };
    const std::vector<Case> cases = {
        {"_ --enable-logging --v=1\n", "25 bytes: '_ --enable-logging --v=1'"},
        // the same switch by hand (the usual "_" for the program's name)
        {"_ --disable-features=WebGPUService\n", "35 bytes: '_ --disable-features=WebGPUService'"},
        {std::string(kWebViewNoWebGpu), "51 bytes: 'virtualandroidnext --disable-features=WebGPUService'"},  // no line ending
        {kRuntimesLine + "\n", "53 bytes: 'virtualandroidnext --disable-features=WebGPUService'"},
        {std::string(kWebViewNoWebGpu) + " --enable-logging\n",
         "69 bytes: 'virtualandroidnext --disable-features=WebGPUService --enable-logging'"},
        {"", "0 bytes: ''"},
        {std::string(5000, 'x'), "more than 4096 bytes"},
    };
    for (const Case& c : cases) {
        for (WebViewWebGpu want : {WebViewWebGpu::Off, WebViewWebGpu::On}) {
            GuestWebViewModel m;
            m.file = c.content;
            const GuestWebView r = m.boot(want);
            CHECK(r.outcome == Outcome::KeptOther && r.detail == c.detail);
            if (r.detail != c.detail) std::fprintf(stderr, "kept: %s\n", r.detail.c_str());
            CHECK(m.commands == Cmds({"read"}) && m.file == c.content && !m.writes && !m.removes);
        }
    }
    GuestWebViewModel dir;
    dir.other = true;
    const GuestWebView r = dir.boot(WebViewWebGpu::Off);
    CHECK(r.outcome == Outcome::KeptOther && r.detail == "not a regular file" && dir.commands == Cmds({"read"}));
    // also where the file would have no effect, or the WebView is fixed
    GuestWebViewModel user;
    user.debuggable = "0";
    user.build_type = "user";
    user.file = "_ --x\n";
    CHECK(user.boot(WebViewWebGpu::Off).outcome == Outcome::KeptOther);
}

// The switch off: the runtime's line removed (exactly it, with its line
// ending), any other file kept; nothing there, nothing to do
TEST(webview_file_switch_off_removes_only_the_runtimes)
{
    using Outcome = GuestWebView::Outcome;
    GuestWebViewModel m;
    m.file = kRuntimesLine;
    GuestWebView r = m.boot(WebViewWebGpu::On);
    CHECK(r.outcome == Outcome::Removed && m.commands == Cmds({"read", "remove"}) && !m.file && m.removes == 1);
    r = m.boot(WebViewWebGpu::On);
    CHECK(r.outcome == Outcome::Absent && m.commands == Cmds({"read"}));
    // the switch on again: written again
    CHECK(m.boot(WebViewWebGpu::Off).outcome == Outcome::Written && m.file == kRuntimesLine);
    // also where it would not be written (no effect, a fixed WebView) and
    // where dumpsys does not answer: the removal needs only the file
    for (int i = 0; i < 3; i++) {
        GuestWebViewModel o;
        o.file = kRuntimesLine;
        if (i == 0) o.debuggable = "0";
        if (i == 1) o.provider_line = "  Current WebView package (name, version): (com.android.webview, 150.0.1.2)\n";
        if (i == 2) o.provider_line = "";
        CHECK(o.boot(WebViewWebGpu::On).outcome == Outcome::Removed && !o.file);
    }
    // the same switch written by hand: kept, nothing removed
    GuestWebViewModel hand;
    hand.file = "_ --disable-features=WebGPUService\n";
    r = hand.boot(WebViewWebGpu::On);
    CHECK(r.outcome == Outcome::KeptOther && hand.commands == Cmds({"read"}));
    CHECK(hand.file == "_ --disable-features=WebGPUService\n" && !hand.removes);
    // the user's file between the read and the removal: kept (cmp), the
    // try failed, the next one keeps it as the user's
    GuestWebViewModel u;
    u.file = kRuntimesLine;
    u.user_writes = "_ --enable-logging\n";
    r = u.boot(WebViewWebGpu::On);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("removing it gave '~'") == 0);
    CHECK(u.file == "_ --enable-logging\n" && !u.removes);
    CHECK(u.boot(WebViewWebGpu::On).outcome == Outcome::KeptOther && u.file == "_ --enable-logging\n");
}

// Not written where it has no effect: WebView reads the file only on a
// debuggable build (ro.debuggable 1, userdebug or eng), and not for a
// WebView older than 143 (its WebGPU makes no ES 3.1 context: the API 33
// to 35 default images' 101, 113 and 124), with its own fix (146 and
// later) or without a provider
TEST(webview_file_not_written_without_effect)
{
    using Outcome = GuestWebView::Outcome;
    struct Case {
        std::string debuggable, build_type, provider_line, detail;
    };
    const std::vector<Case> cases = {
        {"0", "user", kProvider145, "ro.debuggable is '0', ro.build.type 'user': WebView reads no command-line file"},
        {"0", "userdebug", kProvider145, "ro.debuggable is '0', ro.build.type 'userdebug': WebView reads no "
                                         "command-line file"},
        {"1", "user", kProvider145, "ro.debuggable is '1', ro.build.type 'user': WebView reads no command-line file"},
        {"", "", kProvider145, "ro.debuggable is '', ro.build.type '': WebView reads no command-line file"},
        {"1", "userdebug", "  Current WebView package (name, version): (com.android.webview, 101.0.4951.61)\n",
         "com.android.webview 101.0.4951.61 is older than 143 (its WebGPU asks for no ES 3.1 context)"},
        {"1", "userdebug", "  Current WebView package (name, version): (com.android.webview, 113.0.5672.136)\n",
         "com.android.webview 113.0.5672.136 is older than 143 (its WebGPU asks for no ES 3.1 context)"},
        {"1", "userdebug", "  Current WebView package (name, version): (com.android.webview, 124.0.6367.219)\n",
         "com.android.webview 124.0.6367.219 is older than 143 (its WebGPU asks for no ES 3.1 context)"},
        {"1", "userdebug", "  Current WebView package (name, version): (com.android.webview, 142.0.7444.0)\n",
         "com.android.webview 142.0.7444.0 is older than 143 (its WebGPU asks for no ES 3.1 context)"},
        {"1", "userdebug", "  Current WebView package (name, version): (com.android.webview, 146.0.7680.153)\n",
         "com.android.webview 146.0.7680.153 has WebView's own fix (146 and later)"},
        {"1", "userdebug", "  Current WebView package (name, version): (com.google.android.webview, 151.0.1.1)\n",
         "com.google.android.webview 151.0.1.1 has WebView's own fix (146 and later)"},
        {"1", "userdebug", "  Current WebView package is null\n", "the guest has no WebView provider"},
        {"1", "userdebug", "  Current WebView package (name, version): (com.example.webview, dev)\n",
         "com.example.webview dev: a version without a number"},
    };
    for (const Case& c : cases) {
        GuestWebViewModel m;
        m.debuggable = c.debuggable;
        m.build_type = c.build_type;
        m.provider_line = c.provider_line;
        const GuestWebView r = m.boot(WebViewWebGpu::Off);
        CHECK(r.outcome == Outcome::Skipped && r.detail == c.detail);
        if (r.detail != c.detail) std::fprintf(stderr, "skipped: %s\n", r.detail.c_str());
        CHECK(m.commands == Cmds({"read"}) && !m.file && !m.writes);
        // the switch off: nothing there, nothing to remove
        CHECK(m.boot(WebViewWebGpu::On).outcome == Outcome::Absent && m.commands == Cmds({"read"}));
    }
}

// A try that fails leaves the file as the guest has it; the tries are
// bounded and end at a stop
TEST(webview_file_failures_bounded)
{
    using Outcome = GuestWebView::Outcome;
    // the read does not answer: nothing written
    GuestWebViewModel m;
    m.fails = "read";
    GuestWebView r = m.boot(WebViewWebGpu::Off);
    CHECK(r.outcome == Outcome::Failed && r.detail == "reading the guest's state: no answer");
    CHECK(m.commands == Cmds({"read"}) && !m.file);
    // dumpsys does not answer yet: not written, the next try writes it
    GuestWebViewModel d;
    d.provider_line = "Can't find service: webviewupdate\n";
    r = d.boot(WebViewWebGpu::Off);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("dumpsys webviewupdate gave no current package") == 0);
    CHECK(!d.file && d.commands == Cmds({"read"}));
    d.provider_line = kProvider145;
    CHECK(d.boot(WebViewWebGpu::Off).outcome == Outcome::Written);
    // the write does not answer: failed; the next try writes it
    GuestWebViewModel w;
    w.fails = "write";
    r = w.boot(WebViewWebGpu::Off);
    CHECK(r.outcome == Outcome::Failed && r.detail == "writing it: no answer" && !w.file);
    w.fails.clear();
    CHECK(w.boot(WebViewWebGpu::Off).outcome == Outcome::Written);
    // the write ran, its answer lost: the next try keeps the runtime's line
    GuestWebViewModel l;
    l.lost = "write";
    CHECK(l.boot(WebViewWebGpu::Off).outcome == Outcome::Failed && l.file == kRuntimesLine);
    l.lost.clear();
    CHECK(l.boot(WebViewWebGpu::Off).outcome == Outcome::Kept && l.writes == 1);
    // the user's file between the read and the write: never written over
    // (noclobber), the try failed, the next one keeps it
    GuestWebViewModel u;
    u.user_writes = "_ --enable-logging\n";
    r = u.boot(WebViewWebGpu::Off);
    CHECK(r.outcome == Outcome::Failed && r.detail.find("writing it gave '/system/bin/sh: can't create") == 0);
    CHECK(u.file == "_ --enable-logging\n" && !u.writes);
    CHECK(u.boot(WebViewWebGpu::Off).outcome == Outcome::KeptOther);
    // the removal does not answer: failed, the next try removes it
    GuestWebViewModel rm;
    rm.file = kRuntimesLine;
    rm.fails = "remove";
    CHECK(rm.boot(WebViewWebGpu::On).outcome == Outcome::Failed && rm.file == kRuntimesLine);
    rm.fails.clear();
    CHECK(rm.boot(WebViewWebGpu::On).outcome == Outcome::Removed);

    // the job's tries: at most 3, retry() between them, each failure
    // reported; a stop (retry() false) ends them; a success ends them
    GuestWebViewModel never;
    never.fails = "read";
    int retries = 0;
    std::vector<int> failed;
    auto on_failure = [&failed](int n, const GuestWebView& f) {
        CHECK(f.outcome == Outcome::Failed);
        failed.push_back(n);
    };
    r = keep_webview_webgpu(never.as_shell(), WebViewWebGpu::Off, 3, [&] { return ++retries > 0; }, on_failure);
    CHECK(r.outcome == Outcome::Failed && never.commands.size() == 3u && retries == 2);
    CHECK(failed == std::vector<int>({1, 2, 3}));
    never.commands.clear();
    failed.clear();
    r = keep_webview_webgpu(never.as_shell(), WebViewWebGpu::Off, 3, [] { return false; }, on_failure);
    CHECK(r.outcome == Outcome::Failed && never.commands.size() == 1u && failed == std::vector<int>({1}));
    GuestWebViewModel second;
    second.fails = "write";
    retries = 0;
    failed.clear();
    r = keep_webview_webgpu(
        second.as_shell(), WebViewWebGpu::Off, 3,
        [&] {
            retries++;
            second.fails.clear();
            return true;
        },
        on_failure);
    CHECK(r.outcome == Outcome::Written && retries == 1 && failed == std::vector<int>({1}));
    CHECK(second.commands == Cmds({"read", "write", "read", "write"}));
    // no try at all
    GuestWebViewModel none;
    r = keep_webview_webgpu(none.as_shell(), WebViewWebGpu::Off, 0, [] { return true; }, nullptr);
    CHECK(r.outcome == Outcome::Failed && none.commands.empty());
}

// The write and the removal run by the host's /bin/sh on a file of a
// scratch directory: the write makes the exact line and never writes over
// a file; the removal removes only the exact line
TEST(webview_file_commands_in_a_shell)
{
    char tmpl[] = "/tmp/van-guest-webview-XXXXXX";
    REQUIRE(mkdtemp(tmpl) != nullptr);
    const std::string dir = tmpl;
    const std::string path = dir + "/webview-command-line";
    auto here = [&](std::string c) {
        const std::string from = std::string("f=") + kWebViewCommandLine + ";";
        const size_t at = c.find(from);
        REQUIRE(at != std::string::npos);
        return c.replace(at, from.size(), "f='" + path + "';");
    };
    auto put = [&](const std::string& content) {
        std::ofstream(path, std::ios::binary) << content;
    };
    auto exists = [&] { return access(path.c_str(), F_OK) == 0; };
    // the write: the line, mode 644 (the mode line is the guest's stat's;
    // the host's own stat may differ)
    REQUIRE(host_sh(here(webview_write_command()), dir).has_value());
    CHECK(file_text(path) == kRuntimesLine);
    struct stat sb{};
    CHECK(stat(path.c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0644);
    // ... not over a file there
    put("_ --enable-logging\n");
    REQUIRE(host_sh(here(webview_write_command()), dir).has_value());
    CHECK(file_text(path) == "_ --enable-logging\n");
    // the removal: another content kept
    for (const std::string& other :
         {std::string("_ --enable-logging\n"), std::string("_ --disable-features=WebGPUService\n"),
          std::string(kWebViewNoWebGpu), kRuntimesLine + "\n", kRuntimesLine + "_ --v=1\n", std::string("")}) {
        put(other);
        const auto out = host_sh(here(webview_remove_command()), dir);
        REQUIRE(out.has_value());
        CHECK(*out == "~\npresent\n" && file_text(path) == other);
    }
    // ... the runtime's removed
    put(kRuntimesLine);
    auto out = host_sh(here(webview_remove_command()), dir);
    REQUIRE(out.has_value());
    CHECK(*out == "~\nnone\n" && !exists());
    // ... nothing there: nothing
    out = host_sh(here(webview_remove_command()), dir);
    REQUIRE(out.has_value());
    CHECK(*out == "~\nnone\n" && !exists());
    unlink(path.c_str());
    unlink((dir + "/sh.out").c_str());
    unlink((dir + "/sh.err").c_str());
    rmdir(dir.c_str());
}
