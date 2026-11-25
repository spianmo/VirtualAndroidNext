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
// the guest setting ensure_vibrate_input_devices() and the keyboard
// haptics overlay ensure_haptics_overlay().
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

// Settings.System vibrate_input_devices where the guest's data never had
// it: the guest's settings read it first and answer "null" for a name
// never set (fresh data, or data reset); then it is set to 1 and read
// back. Any value it has, a decimal integer (1 set before, a user's 0),
// is kept, so nothing is recorded on the host; any other answer (the
// tool's error line among them) fails, to be tried again. shell runs one
// command in the guest (its output; false with the reason when it did
// not run).
inline constexpr const char* kVibrateGet = "settings get system vibrate_input_devices";
inline constexpr const char* kVibrateSet =
    "settings put system vibrate_input_devices 1 && settings get system vibrate_input_devices";

struct GuestSetting {
    enum class Outcome { Set, Kept, Failed };
    Outcome outcome = Outcome::Failed;
    // Kept: the guest's value; Failed: why
    std::string detail;
};

using GuestShell = std::function<bool(const std::string& command, std::string* output, std::string* why)>;

GuestSetting ensure_vibrate_input_devices(const GuestShell& shell);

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
// is kept; one not enabled is enabled; one absent or older is installed
// (pm install -r from the base64 APK on its standard input) and enabled.
// An enable is followed by a stop of LatinIME (am force-stop), which reads
// the value once per process, and a read back.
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
    enum class Outcome { Installed, Enabled, Kept, Skipped, Failed };
    Outcome outcome = Outcome::Failed;
    // Installed: the version replaced ("" for none); Skipped, Failed: why
    std::string detail;
};

GuestOverlay ensure_haptics_overlay(const GuestShell& shell);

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

}  // namespace van::runtime::android
