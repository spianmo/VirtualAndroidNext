// SPDX-License-Identifier: GPL-2.0-or-later
//
// A minimal adb client of the guest's adbd over the board's vsock (the
// guest's vsock port of the adb forward, 5555): one shell command, as
// runtime/scripts/adb.py runs it, its output whole or as it comes (a
// command that runs until it is cancelled, such as a filtered logcat). The image sets ro.adb.secure=0, so adbd
// asks for no authentication. The protocol (AOSP packages/modules/adb,
// protocol.txt): 24-byte little-endian headers {command, arg0, arg1,
// data length, data checksum, command ^ 0xffffffff} and their payloads;
// CNXN both ways, then OPEN "shell:<command>" (at most the device's
// maximum payload, its CNXN's arg1), the device's OKAY, WRTE of the output
// (each answered with OKAY) and CLSE.
//
// The guest changes the runtime makes (runtime/README.md, Guest settings):
// ensure_guest_setting() for each of guest_settings_for(),
// rejoin_wifi_if_disabled(), the keyboard haptics overlay
// ensure_haptics_overlay() and WebView's command-line file
// ensure_webview_webgpu().
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace van::devices::virtio {
class VirtioVsock;
}

namespace van::runtime::android {

namespace adb {

inline constexpr uint32_t kCnxn = 0x4e584e43;
inline constexpr uint32_t kOpen = 0x4e45504f;
inline constexpr uint32_t kOkay = 0x59414b4f;
inline constexpr uint32_t kClse = 0x45534c43;
inline constexpr uint32_t kWrte = 0x45545257;
inline constexpr uint32_t kAuth = 0x48545541;
inline constexpr uint32_t kVersion = 0x01000001;
inline constexpr uint32_t kMaxPayload = 256 * 1024;
inline constexpr size_t kHeaderSize = 24;

struct Message {
    uint32_t command = 0;
    uint32_t arg0 = 0;
    uint32_t arg1 = 0;
    std::string data;
};

// The message's bytes: its header, then its payload
std::string encode(const Message& m);

// The device's byte stream as messages, in order
class Reader {
public:
    void feed(const uint8_t* data, size_t len);
    // The next whole message; false when none is complete yet or the
    // stream is bad (a header whose magic does not match, a payload over
    // kMaxPayload), which bad() then says
    bool next(Message& out);
    bool bad() const { return bad_; }

private:
    std::string buf_;
    size_t at_ = 0;
    bool bad_ = false;
};

// One shell command's session: start() gives the CNXN, each device
// message gives the replies to send; opened() once the device opened the
// command's stream, done() once it closed it (output() is what it wrote
// and take_output() did not take), failed() for a device that wants
// authentication, refuses the stream or closes it before it opened, or
// takes a smaller payload than the OPEN of the command
class ShellSession {
public:
    explicit ShellSession(std::string command) : command_(std::move(command)) {}
    std::vector<Message> start();
    std::vector<Message> on_message(const Message& m);
    bool opened() const { return remote_ != 0; }
    bool done() const { return done_; }
    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }
    const std::string& output() const { return output_; }
    // What it wrote since the last take, taken from output()
    std::string take_output() { return std::exchange(output_, {}); }

private:
    static constexpr uint32_t kLocalId = 1;
    std::string command_;
    bool connected_ = false;
    uint32_t remote_ = 0;
    uint32_t max_payload_ = 0;  // the device's (its CNXN's arg1)
    bool done_ = false;
    std::string error_;
    std::string output_;
};

}  // namespace adb

// The command run by the guest's adbd (vsock port), its output in
// *output; false with the reason when it did not run within timeout or
// cancel became true (checked every 50 ms). Any thread but a vCPU's or
// the device models' event loop (it waits for the guest).
bool guest_shell(devices::virtio::VirtioVsock& vsock, uint32_t port, const std::string& command,
                 std::chrono::milliseconds timeout, const std::atomic<bool>& cancel, std::string* output,
                 std::string* why);

// One guest setting the runtime keeps at a value: read with `settings get
// <ns> <key>` (the settings tool's one line; "null" for a name never set)
// and, where the guest's value calls for it, written with `settings put
// <ns> <key> <value> && settings get <ns> <key>`, whose read-back must be
// the value. Write::Unset writes only where the guest's data never had it
// ("null": fresh data, or a data reset), so any value it has (the
// runtime's of a boot before, a user's) is kept; Write::Differs writes
// wherever the value is another. The table's settings are integers: a get
// that is neither "null" nor a decimal integer (the tool's error line
// among them) fails without a write, to be tried again. Nothing is
// recorded on the host.
struct GuestSettingSpec {
    enum class Write { Unset, Differs };
    const char* ns;
    const char* key;
    const char* value;
    Write write;
};

// Settings.Global captive_portal_mode 0 (CAPTIVE_PORTAL_MODE_IGNORE:
// Android's network validation off, so a network on which Google is
// unreachable validates): where the host gives the guest a network
// (HostNetworks); a mode set since (a user's) is kept
inline constexpr GuestSettingSpec kCaptivePortalMode{"global", "captive_portal_mode", "0",
                                                     GuestSettingSpec::Write::Unset};
// Settings.System vibrate_input_devices 1 (the guest's vibrations to its
// input devices' vibrators): where the host takes vibrations; a user's 0
// is kept
inline constexpr GuestSettingSpec kVibrateInputDevices{"system", "vibrate_input_devices", "1",
                                                       GuestSettingSpec::Write::Unset};

// The networks the host gives the guest in a run (runtime/README.md, The
// Wi-Fi; Host bridges, cellular): the Wi-Fi's, where its access point has
// an uplink (wifi.backend), and the virtual SIM's mobile data, where the
// modem has the SIM (ext.android.sim on) and eth0, its data link, a
// network (net.backend)
struct HostNetworks {
    bool wifi_uplink = false;
    bool sim = false;
    bool eth0_network = false;

    bool mobile_data() const { return sim && eth0_network; }
    // either of them: the captive portal mode's condition
    bool any() const { return wifi_uplink || mobile_data(); }
};

// The settings a run keeps, in the order they are written: the captive
// portal mode first, where the host gives the guest a network (a network
// joined before its write validates with the old mode), then the
// vibration's
std::vector<GuestSettingSpec> guest_settings_for(const HostNetworks& networks, bool host_vibrates);

std::string setting_get_command(const GuestSettingSpec& spec);
std::string setting_put_command(const GuestSettingSpec& spec);

// Whether the guest's value (the get's line without its line ending)
// calls for the write
bool setting_differs(const GuestSettingSpec& spec, const std::string& current);

struct GuestSetting {
    enum class Outcome { Set, Kept, Failed };
    Outcome outcome = Outcome::Failed;
    // Set: the guest's value before; Kept: the guest's value; Failed: why
    std::string detail;
};

using GuestShell = std::function<bool(const std::string& command, std::string* output, std::string* why)>;

// The setting read and, where it differs, written and read back. shell
// runs one command in the guest (its output; false with the reason when
// it did not run). A get that is neither "null" nor a decimal integer
// fails without a write.
GuestSetting ensure_guest_setting(const GuestShell& shell, const GuestSettingSpec& spec);

// ---- the Wi-Fi's saved network ----

// The access point's network (runtime/README.md, The Wi-Fi), saved by the
// guest's first-boot setup
inline constexpr const char* kWifiSsid = "AndroidWifi";
// The Wi-Fi's state and Android's saved networks as `dumpsys wifi` shows
// them (WifiActiveModeWarden's "Wi-Fi is <state>", WifiConfigManager's
// block of configured networks)
inline constexpr const char* kWifiSavedNetworks =
    "dumpsys wifi | sed -n -e '/^Wi-Fi is /p' -e '/^WifiConfigManager - Configured networks Begin/,"
    "/^WifiConfigManager - Configured networks End/p'";

// The saved network ssid in that dump (WifiConfiguration's lines)
struct SavedWifiNetwork {
    bool saved = false;
    // NETWORK_SELECTION_DISABLED_NO_INTERNET_PERMANENT or ..._TEMPORARY
    // where it is disabled for that, else empty
    std::string disabled_for;
    // the user's choices on it, where the dump has them: Auto-connect
    // (allowAutojoin=), hidden (HIDDEN:), the metered override
    // (meteredOverride, a line only when not 0: 1 metered, 2 unmetered)
    // and the MAC randomization (macRandomizationSetting: 0 none, 1
    // persistent, 2 non-persistent, 3 auto)
    std::optional<bool> autojoin;
    std::optional<bool> hidden;
    int metered_override = 0;
    std::optional<int> mac_randomization;
    // the other fields connect-network saves anew from its own values
    // (WifiConfigManager's merge of an update): the first one with another
    // value, as the dump shows it ("BSSID: <bssid>", "setWifi7Enabled=
    // false", "restricted", ...), empty where each has the command's
    // value; unset where the dump lacks one of their lines. They are the
    // header's BSSID, HOME-PROVIDER-NETWORK, CarrierId, SubscriptionId and
    // SubscriptionGroup, the flags (trusted, and none of restricted,
    // oemPaid, oemPrivate, carrierMerged, meteredHint, repeaterEnabled),
    // no connect choice, bssidAllowlist unset, mIsSendDhcpHostnameEnabled
    // (the network's "Send device name") and setWifi7Enabled true.
    std::optional<std::string> other_field;
};
SavedWifiNetwork saved_wifi_network(const std::string& dumpsys, const std::string& ssid = kWifiSsid);

// Its disabled_for: a network that never validated is disabled for good
// when its validation fails, and Android no longer joins it
std::string wifi_disabled_for_no_internet(const std::string& dumpsys, const std::string& ssid = kWifiSsid);

// The Wi-Fi's state in that dump ("enabled", "disabled", ...), empty when
// the dump has none
std::string wifi_state(const std::string& dumpsys);

// The join of the saved network: `cmd wifi connect-network AndroidWifi
// open`, which saves the network anew from its arguments (the shell
// becomes the network's last modifier) and joins it as the user's choice,
// with the network's own choices that it can carry: -m (metered), -h
// (hidden), -r (MAC randomization). Empty, with why, where the save would
// change anything else of the network's: its Auto-connect off (the join
// would also override it), unmetered (no option), another field with a
// value other than the command's (other_field), or one the dump does not
// show. Its output is nothing, or "Connection initiated" when the join's
// listener answered within the command's wait; anything else fails.
std::string wifi_connect_command(const SavedWifiNetwork& network, std::string* why);

struct WifiRejoin {
    // Enabled: saved and not disabled for no internet; NotSaved: the dump
    // has no such saved network (forgotten by the user, or a dump whose
    // lines are not WifiConfigManager's any more)
    enum class Outcome { Enabled, NotSaved, Rejoined, Left, Failed };
    Outcome outcome = Outcome::Failed;
    // Rejoined: the reason it was disabled; Left: that reason and why it
    // is left disabled; NotSaved: the dump's size ("<n> bytes of dump",
    // with ", without WifiConfigManager's configured networks" where it
    // lacks their block); Failed: why
    std::string detail;
    // Rejoined: the join's command
    std::string command;
};

// Once per boot, with the captive portal mode 0: the saved network read
// (kWifiSavedNetworks) and, disabled for no internet, joined again
// (wifi_connect_command(), at most once), but left as it is where the
// guest's Wi-Fi is not enabled (the user turned it off) or the join would
// change anything else of the network's. With recheck (the boot that wrote the
// mode: a network joined just before the write is disabled only once its
// validation, with the old mode, fails) a network found enabled or not
// saved is read once more after wait(), which returns false when the run
// stops; the join then enables it, but Android stays on it without
// joining anew, so it validates at its next join. Each read has up to
// tries tries, retry() before each after the first (false when the run
// stops); the join is sent once, its failure not tried again: a join whose
// answer was lost may have run, and a second one would save the network
// anew while the first one connects.
WifiRejoin rejoin_wifi_if_disabled(const GuestShell& shell, bool recheck, const std::function<bool()>& wait,
                                   int tries, const std::function<bool()>& retry);

// The keyboard haptics overlay: a resource overlay (RRO) of LatinIME
// (overlays/latinime-haptics/, its APK made by overlays/build-overlay.py)
// that sets LatinIME's default keypress vibration
// (array/keypress_vibration_durations) to a 12 ms oneshot, which
// input-device vibrators play, where its prebaked click is refused.
// Installed into the guest's /data as the shell user, no root: an overlay
// of LatinIME must share its signer, AOSP's test key "shared" on the
// test-keys images, so an image whose LatinIME has another is skipped. The
// guest's own state is the record: with LatinIME installed, the overlay at
// kHapticsOverlayVersion or later and enabled ("[x]" in cmd overlay list)
// is kept; one installed and disabled ("[ ]": a user's cmd overlay
// disable) is kept so, of any version; one absent, or older and enabled,
// is installed (pm install -r from the base64 APK on its standard input)
// and enabled. Only the job that installed it enables a disabled one: a
// later try of it, with installing (an earlier try sent the install, whose
// answer may have been lost), enables the overlay it finds disabled. An
// enable is followed by a stop of LatinIME's process (am stop-app), which
// reads the value once per process, and a read back; never a force-stop,
// after which InputMethodManagerService chooses the input method anew.
inline constexpr const char* kLatinIme = "com.android.inputmethod.latin";
inline constexpr const char* kHapticsOverlay = "org.virtualandroidnext.latinime.haptics";
inline constexpr unsigned kHapticsOverlayVersion = 1;

// The overlay's APK (overlays/latinime_haptics_apk.inc): its base64 and
// its size in bytes
std::string_view haptics_overlay_apk_base64();
size_t haptics_overlay_apk_size();

// The commands: the state (LatinIME's path, the overlay's version and
// LatinIME's overlays, in sections that a line "~" ends), the install
// (its output: "Success" or pm's failure) and the enable (its output, then
// a line "~" and LatinIME's overlays)
std::string haptics_overlay_read_command();
std::string haptics_overlay_install_command();
std::string haptics_overlay_enable_command();

struct GuestOverlay {
    // Enabled: this job's install enabled at a later try; Kept: enabled
    // in the guest's data; Disabled: installed and disabled in the
    // guest's data, kept so
    enum class Outcome { Installed, Enabled, Kept, Disabled, Skipped, Failed };
    Outcome outcome = Outcome::Failed;
    // Installed: the version replaced ("" for none); Disabled: the
    // installed version; Skipped, Failed: why
    std::string detail;
    // the install's command was sent (also where it failed)
    bool install_sent = false;
};

GuestOverlay ensure_haptics_overlay(const GuestShell& shell, bool installing);

// ---- WebGPU in the guest's web views: WebView's command-line file ----

// Android's WebView 143 to 145 ends the app's process when one of its
// pages asks for a WebGPU adapter on a guest whose GLES is 3.0 (ANGLE on
// Metal): its in-process GPU thread asks the guest's EGL for an ES 3.1
// context, which it refuses, and aborts (gl_version_info.cc's FATAL).
// WebGPU's decoder makes that context on native EGL from M143 (before, only
// with --use-webgpu-adapter=opengles); Chromium fixed the abort in M146
// (eb16ea292048), where the page gets no adapter. WebView reads switches
// from kWebViewCommandLine on debuggable builds only (Build.TYPE userdebug
// or eng), at each start of a WebView in an app's process, and skips the
// first word (the program's name). With WebViewWebGpu::Off the runtime
// writes kWebViewNoWebGpu to it (as the shell user, mode 644) at each start
// where the guest's data has no such file (also after the user removed
// it), ro.debuggable is 1, ro.build.type userdebug or eng and the current
// WebView provider's versionName's major is kWebViewFirstAffectedMajor or
// later and below kWebViewFixedMajor; a file there is kept as it is (the
// runtime's line, the user's own, other switches). With WebViewWebGpu::On
// a file whose content is exactly the line and its line ending (the
// runtime's: its first word is the runtime's own) is removed, any other
// kept. The guest's own state is the record: nothing on the host.
inline constexpr const char* kWebViewCommandLine = "/data/local/tmp/webview-command-line";
inline constexpr const char* kWebViewNoWebGpu = "virtualandroidnext --disable-features=WebGPUService";
inline constexpr unsigned kWebViewFirstAffectedMajor = 143;
inline constexpr unsigned kWebViewFixedMajor = 146;
// the most of the file a read takes: a longer file is not the runtime's
inline constexpr size_t kWebViewCommandLineMax = 4096;

// Off: WebGPU off in the guest's web views (the file written where it
// has an effect); On: WebGPU as WebView has it (the runtime's file removed)
enum class WebViewWebGpu { Off, On };

// The guest's state: ro.debuggable and ro.build.type, a line "~", dumpsys
// webviewupdate's current package line, a line "~", then "none", "other"
// (no regular file) or "file" and the file's first kWebViewCommandLineMax
// + 1 bytes
std::string webview_read_command();
// The write, never over a file (the shell's noclobber), then a line "~",
// the file's mode, a line "~" and its content as the read gives it
std::string webview_write_command();
// The removal where the content is exactly the runtime's line, then a line
// "~" and "present" or "none"
std::string webview_remove_command();

struct GuestWebViewState {
    std::string debuggable;  // ro.debuggable ("" where unset)
    std::string build_type;  // ro.build.type
    // the current WebView provider and its versionName; empty where the
    // guest has none ("Current WebView package is null")
    std::string provider;
    std::string version;
    // false where dumpsys gave neither line (not answering yet)
    bool provider_read = true;
    enum class File { None, Runtimes, Other };
    File file = File::None;
    // Other: what is there ("<n> bytes: <first line>", "more than 4096
    // bytes", "not a regular file")
    std::string other;

    // WebView reads the file here (ro.debuggable 1, userdebug or eng)
    bool reads_file() const;
};

// The read's output as the state; nullopt, with why, for an output that is
// not the read's; why also where the provider's line is missing
// (provider_read false: dumpsys not answering)
std::optional<GuestWebViewState> parse_webview_state(const std::string& output, std::string* why);

// The versionName's major ("145" of "145.0.7632.218"); nullopt where it
// does not start with a number
std::optional<unsigned> webview_major(const std::string& version);

struct GuestWebView {
    // Written: the file written (detail: the provider and version);
    // Kept: the runtime's line there, kept; KeptOther: another file kept
    // as it is (detail: what is there); Removed: the runtime's file
    // removed; Absent: no file to remove; Skipped: not written (detail:
    // why: no effect, no provider, a WebView older than 143 or with its
    // own fix); Failed: why
    enum class Outcome { Written, Kept, KeptOther, Removed, Absent, Skipped, Failed };
    Outcome outcome = Outcome::Failed;
    std::string detail;
};

// One try: the state read, then the write or the removal it calls for
GuestWebView ensure_webview_webgpu(const GuestShell& shell, WebViewWebGpu want);

// Up to tries tries of it, retry() before each after the first (false: the
// run stops, no more); on_failure gets each failed try (from 1). The last
// try's result (Failed after tries failures or a stop).
GuestWebView keep_webview_webgpu(const GuestShell& shell, WebViewWebGpu want, int tries,
                                 const std::function<bool()>& retry,
                                 const std::function<void(int, const GuestWebView&)>& on_failure);

// A command whose output is taken as it comes: on_output gets each piece
// in order, on_tick is called at least every 50 ms while it runs until it
// returns false (both on the calling thread, which they must not block).
// open_timeout bounds the connection until the guest's adbd opened the
// command's stream, run_timeout (0: none) the whole command; cancel and
// the timeouts are checked every 50 ms while on_tick is called, else
// every idle_slice (a long-lived stream's thread need not wake 20 times a
// second). True once the command ended (its stream closed); false with the
// reason when it did not open in time, ran past run_timeout, lost the
// connection or was cancelled. Any thread but a vCPU's or the device
// models' event loop.
struct ShellStream {
    std::chrono::milliseconds open_timeout{60000};
    std::chrono::milliseconds run_timeout{0};
    std::function<void(std::string_view)> on_output;
    // true: called again
    std::function<bool()> on_tick;
    std::chrono::milliseconds idle_slice{50};
};
bool guest_shell_stream(devices::virtio::VirtioVsock& vsock, uint32_t port, const std::string& command,
                        const ShellStream& stream, const std::atomic<bool>& cancel, std::string* why);

// ---- a stream to any of adbd's services, both ways ----

namespace adb {

// One stream to a service of the device ("localabstract:<name>": a
// connection to a guest app's abstract socket, as adb forward makes it):
// start() gives the CNXN, each device message the replies to send (the
// OPEN of the service once connected, an OKAY for each WRTE); write()
// queues bytes for the device, sent as WRTEs of at most its maximum
// payload, one at a time: the next once the device's OKAY took the last.
// opened() once the device opened the stream; done() once it closed it
// after that (output() and take_output() as ShellSession's); failed() for
// a device that wants authentication, refuses the stream (nothing
// listens) or takes a smaller payload than the OPEN
class ServiceSession {
public:
    explicit ServiceSession(std::string service) : service_(std::move(service)) {}
    std::vector<Message> start();
    std::vector<Message> on_message(const Message& m);
    // The WRTE to send now (none while the last is not taken or the stream
    // is not open; the rest stays queued)
    std::vector<Message> write(std::string_view bytes);
    bool opened() const { return remote_ != 0; }
    bool done() const { return done_; }
    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }
    const std::string& output() const { return output_; }
    std::string take_output() { return std::exchange(output_, {}); }
    // Queued bytes the device has not taken yet (one WRTE of them may be
    // on its way)
    size_t unsent() const { return pending_.size() + in_flight_; }

private:
    static constexpr uint32_t kLocalId = 1;
    std::vector<Message> flush();
    std::string service_;
    bool connected_ = false;
    uint32_t remote_ = 0;
    uint32_t max_payload_ = 0;
    bool done_ = false;
    size_t in_flight_ = 0;  // the bytes of the WRTE the device has not acknowledged
    std::string error_;
    std::string output_;
    std::string pending_;
};

}  // namespace adb

// A stream to a service of the guest's adbd (vsock port), as
// guest_shell_stream() runs a command, and both ways: input, called on the
// calling thread after each piece of output and at least every idle_slice
// while the stream is open, gives the bytes to send to the service now
// (empty: none). True once the guest closed the stream; false with the
// reason when it did not open in time (nothing listens: "the guest's adbd
// refused the stream"), ran past run_timeout, lost the connection or was
// cancelled. Any thread but a vCPU's or the device models' event loop.
struct ServiceStream {
    std::chrono::milliseconds open_timeout{60000};
    std::chrono::milliseconds run_timeout{0};
    std::function<void(std::string_view)> on_output;
    std::function<std::string()> input;
    // true: called again
    std::function<bool()> on_tick;
    std::chrono::milliseconds idle_slice{50};
    // called once when the stream opened
    std::function<void()> on_open;
};
bool guest_service_stream(devices::virtio::VirtioVsock& vsock, uint32_t port, const std::string& service,
                          const ServiceStream& stream, const std::atomic<bool>& cancel, std::string* why);

}  // namespace van::runtime::android
