// SPDX-License-Identifier: GPL-2.0-or-later
//
// A minimal adb client of the guest's adbd over the board's vsock (the
// guest's vsock port of the adb forward, 5555): one shell command, as
// runtime/scripts/adb.py runs it. The image sets ro.adb.secure=0, so adbd
// asks for no authentication. The protocol (AOSP packages/modules/adb,
// protocol.txt): 24-byte little-endian headers {command, arg0, arg1,
// data length, data checksum, command ^ 0xffffffff} and their payloads;
// CNXN both ways, then OPEN "shell:<command>", the device's OKAY, WRTE of
// the output (each answered with OKAY) and CLSE.
//
// The guest settings the runtime keeps and the Wi-Fi network it joins
// again (runtime/README.md, Guest settings): ensure_guest_setting() for
// each of guest_settings_for(), rejoin_wifi_if_disabled().
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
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
// message gives the replies to send; done() once the command's stream
// closed (output() is what it wrote), failed() for a device that wants
// authentication, refuses the stream or closes it before it opened
class ShellSession {
public:
    explicit ShellSession(std::string command) : command_(std::move(command)) {}
    std::vector<Message> start();
    std::vector<Message> on_message(const Message& m);
    bool done() const { return done_; }
    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }
    const std::string& output() const { return output_; }

private:
    static constexpr uint32_t kLocalId = 1;
    std::string command_;
    bool connected_ = false;
    uint32_t remote_ = 0;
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
// wherever the value is another. Nothing is recorded on the host.
struct GuestSettingSpec {
    enum class Write { Unset, Differs };
    const char* ns;
    const char* key;
    const char* value;
    Write write;
};

// Settings.Global captive_portal_mode 0 (CAPTIVE_PORTAL_MODE_IGNORE:
// Android's network validation off, so a network on which Google is
// unreachable validates): where the host gives the guest a network; a
// mode set since (a user's) is kept
inline constexpr GuestSettingSpec kCaptivePortalMode{"global", "captive_portal_mode", "0",
                                                     GuestSettingSpec::Write::Unset};
// Settings.System vibrate_input_devices 1 (the guest's vibrations to its
// input devices' vibrators): where the host takes vibrations; a user's 0
// is kept
inline constexpr GuestSettingSpec kVibrateInputDevices{"system", "vibrate_input_devices", "1",
                                                       GuestSettingSpec::Write::Unset};

// The settings a run keeps, in the order they are written: the captive
// portal mode first (a Wi-Fi network joined before its write validates
// with the old mode), then the vibration's
std::vector<GuestSettingSpec> guest_settings_for(bool host_network, bool host_vibrates);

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
// it did not run). A get that is not one value fails without a write.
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
    enum class Outcome { Enabled, Rejoined, Left, Failed };
    Outcome outcome = Outcome::Failed;
    // Rejoined: the reason it was disabled; Left: that reason and why it
    // is left disabled; Failed: why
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
// validation, with the old mode, fails) a network found enabled is read
// once more after wait(), which returns false when the run stops; the
// join then enables it, but Android stays on it without joining anew, so
// it validates at its next join.
WifiRejoin rejoin_wifi_if_disabled(const GuestShell& shell, bool recheck, const std::function<bool()>& wait);

}  // namespace van::runtime::android
