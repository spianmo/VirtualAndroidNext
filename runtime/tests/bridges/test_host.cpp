// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-run-bridges: van-run (src/van_run_main.cpp) with a synthetic host for
// the guest's peripherals, for the bridges boot test (tests/
// android-bridges-test.sh; a test target, never in van-run or an
// application). A static constructor sets the Android extension's embedder
// (android/android_host.h) in every process of it, so the kernel process
// gets a van_vm_host and feeds it at the Embedder level, as libvan_vm
// does for an application (van/vm.h is Apple's only):
//
//   camera 0   back, orientation 90, 640x480, 1280x720 and 320x240: NV21
//              full-range colour bars (white, yellow, cyan, green, magenta,
//              red, blue, black, left to right; 100 % bars, which BT.601 in
//              either range shows as 0 and 255 only), a black and white
//              16-pixel checker in the top-left quarter and a blue square
//              moving across the middle, at 30 frames a second; every
//              second the camera's latest-frame counts (android_host.h,
//              camera_counts(): "camera 0 counts at T s: pushed P, read R,
//              new N", T on the host's steady clock)
//   sensors    acceleration: gravity (9.81 m/s^2) turning in the x-y plane,
//              one turn every 20 s (x = g sin wt, y = g cos wt, z = 0);
//              gyroscope (0, 0, w) with w = 2 pi / 20 rad/s; magnetic field
//              (22, -5, -40) uT; pressure 1000.5 hPa; light: the marker of
//              the last vibrate call (0 before any); each at the period the
//              guest asks for
//   location   51.477928, -0.001545, altitude 46 m, accuracy 5 m, every
//              second while the guest's GNSS HAL runs
//   battery    once the guest's boot completed, every 15 s the next of 80 %
//              discharging, 50 % charging, 100 % on external power, 15 %
//              discharging, round and round; with VAN_BRIDGES_BATTERY_HOLD
//              set, once that file exists (looked for every 250 ms) 80 %
//              discharging, held ("battery held at 80%": no low-battery or
//              charging sound or vibration from the guest after it)
//   audio      both directions taken: a 1 kHz tone (S16, a quarter of full
//              scale) to the microphone at the stream's rate in real time;
//              the speaker drained and every half second of it analysed
//              ("audio: speaker at T s: R Hz, N frames, rms V, F at 1000
//              Hz, S silent, T of W windows tonal": channel 0's RMS, the
//              share of its power at 1 kHz, Goertzel, a pure tone 1.0, the
//              frames in runs of at least 32 silent ones and its 20 ms
//              windows with an RMS of at least 30 and at least 0.9 of their
//              power at 1 kHz), and every 10 s the totals; each sound
//              that starts after at least 50 ms of near silence (channel
//              0 under 64, then at least 2000) a line "audio: onset at
//              mono <ns> real <ns>, frame <f>, chunk <c> at <i>, read at
//              mono <ns>": the host's CLOCK_MONOTONIC and CLOCK_REALTIME
//              at which a speaker that plays each read from its time on
//              plays the sound's first frame (the read's time + i / rate),
//              the speaker's frame count of the stream, where in the read
//              it came and the read's own time (the A/V and latency
//              measurements; the drain reads at once what the ring holds,
//              so neither the speaker ring's target nor a real speaker's
//              IO buffer and route latency are in them)
//   vibrate    every call a line "vibrate <ms> ms, amplitude <a>, marker
//              <m>, at <realtime> ms": m counts the calls (from 1), and the
//              light sensor's value is the last call's marker, pushed at
//              once from the call (the guest's sensor client sees the
//              host's call in the guest's own clock: the guest's realtime
//              is not the host's to the millisecond)
//   network    1, or 0 with VAN_BRIDGES_WIFI=off (as the app's Wi-Fi
//              network switch gives it; recorded only: the Wi-Fi's uplink
//              is the runtime's option wifi.backend, which the bridges boot
//              test sets with --wifi on, as libvan_vm does for 1)
//   keyboard   VAN_BRIDGES_KEYBOARD (default, host or guest; unset:
//              default) is van_vm_host.keyboard, given to the extension at
//              the start as van_vm_start() gives it (android_host.h,
//              set_keyboard()); with VAN_BRIDGES_KEYBOARD_FILE set, each
//              new content of that file (default, host or guest) is a live
//              change, as van_vm_set_keyboard() makes it, a line "keyboard
//              <k> (live)" each; the file is watched for
//              VAN_BRIDGES_STOP_WAIT seconds
//   fingerprint
//              the guest's requests (fingerprint_request: "fingerprint:
//              request authenticate|enroll|none") answered as the app
//              answers them after Face ID, without a touch of the test's,
//              with the app's prompts (GuestFingerprintRequests): a prompt
//              when a request begins ("fingerprint: prompt for
//              authenticate|enroll"), but for an enroll within 5 s of the
//              end of an enroll it touched ("fingerprint: enroll without a
//              prompt ...") and for an authenticate within half a second
//              of the end of a request finger 1 answered or of such a
//              re-request (the app and the guest screen always there)
//              ("fingerprint: authenticate without a prompt ...": no
//              touch); half a second after a prompted authenticate began,
//              one touch of half a second (android_host.h,
//              fingerprint_touch(); "fingerprint: finger N down", then
//              "... up") with the finger that the file
//              VAN_BRIDGES_FINGER_FILE names when the request began (1
//              without the file: the enrolled finger; another: a stranger's;
//              0: none, a cancelled Face ID), and none more for that request
//              ("fingerprint: answer finger N for authenticate"); an enroll
//              touched with finger 1 (half a second down, a second up) until
//              it ends ("fingerprint: answer enroll"). With
//              VAN_BRIDGES_TOUCH_FILE set, each new content of that file (a
//              finger id; looked at 4 times a second) is one touch of half a
//              second, as the guest screen's fingerprint key gives it
//              ("fingerprint: the panel's key: finger N down")
//   bluetooth  the host's LE central (van_vm_host.bluetooth 1; with
//              VAN_BRIDGES_BLUETOOTH=off none: the controller without a
//              radio, as the app's Bluetooth switch off gives it): while the
//              guest scans, every 200 ms the advertisements of two
//              peripherals: "VAN Pulse" (connectable; the Heart Rate service
//              0x180d and the test service 7f1e0001-5642-4c45-9b3a-
//              56414e544553, TX power -4, manufacturer data of company
//              0xffff, so its name and that data spill into the scan
//              response) and a beacon (not connectable, manufacturer data
//              only); a connection to VAN Pulse 300 ms after the guest asked,
//              with its database (Heart Rate Measurement 0x2a37 notifying
//              with its CCCD, Body Sensor Location 0x2a38 readable: 1, Heart
//              Rate Control Point 0x2a39 writable: 1 accepted, anything else
//              the service's error 0x80; the test service's characteristic
//              7f1e0002-... readable and writable, 100 bytes (i * 7 + 3) at
//              first, then what the guest wrote, with a User Description
//              "VAN test value"), every GATT request answered by the feeder
//              ("bluetooth: answered <op> <attribute>: ..."), a heart rate
//              measurement notified every second while notifications are on
//              ("bluetooth: notification <n>"); a connection to the beacon
//              fails (van_vm_bluetooth_disconnected(..., FAILED))
//   calls      the modem's calls (van_vm_host version 7): call_handoff
//              logs each event ("call: hand-off <id> dial <number>
//              emergency <0|1>", "call: hand-off <id> guest ended") and
//              answers a dial as the app's user would: cancel (the
//              default: iOS's prompt cancelled, VAN_VM_HANDOFF_ENDED 1.5 s
//              after the dial) or connect (DIALING at once, ACTIVE 1.5 s
//              after the dial); VAN_BRIDGES_OUTGOING (simulated or host;
//              unset: simulated) is van_vm_host.outgoing_calls; with
//              VAN_BRIDGES_CALL_FILE set, each new content "<serial>
//              <command>" of that file is one command: "incoming
//              <number>" (an incoming call), "hangup" (the simulated
//              calls' other side hangs up), "outgoing simulated|host" (a
//              live change), "handoff cancel|connect" (how the next dials
//              are answered), "handoff-end" (the host's calls end), each a
//              line "call: <command>: <outcome>"; watched for
//              VAN_BRIDGES_STOP_WAIT seconds
//   notifications
//              VAN_BRIDGES_NOTIFICATIONS (default, off or on; unset:
//              default) is van_vm_host.notifications, given to the
//              extension at the start as van_vm_start() gives it
//              (android_host.h, set_notifications()); with
//              VAN_BRIDGES_NOTIFICATIONS_FILE set, each new content of that
//              file (default, off or on) is a live change, as
//              van_vm_set_notifications() makes it ("notifications <m>
//              (live)"); with VAN_BRIDGES_NOTIFICATION_OPEN_FILE set, each
//              new content (a key) a tap, as van_vm_notification_open()
//              asks ("notification open <key>: passed|refused"); both
//              watched for VAN_BRIDGES_STOP_WAIT seconds. Every
//              notification() call a line "notification: <json>" with its
//              kind (posted, removed, synced, opened, state) and fields,
//              a post's image as its size, id, kind (vm.h's number) and
//              format and sides (guest_notifications.h, image_info():
//              png, jpeg, or "bad" with 0 x 0)
//   stop       with VAN_BRIDGES_STOP_FILE set, once that file exists the
//              run is asked to stop (van_kernel_host_request_stop(), as
//              van_vm_stop() asks: no guest shutdown), so the runtime's end
//              of the run turns off what the guest left on; the file is
//              watched for VAN_BRIDGES_STOP_WAIT seconds (default 3600)
//
// Every callback and step is a line "van-run-bridges: ..." on standard
// error (the kernel process's: <logs>/kernel.log). The callbacks keep
// vm.h's rules as an application's must (they run with the pipe lock
// held): they only record what they got under a short lock, and the
// feeder thread writes their lines (the last ones at the process's exit).
#include <unistd.h>

#include <time.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "android_host.h"
#include "guest_notifications.h"
#include "host_audio.h"
#include "van/kernel_host.h"
#include "van/runtime/runtime.h"
#include "van/vm.h"

namespace {

namespace android = van::runtime::android;
namespace audio = van::runtime::audio;
using Clock = std::chrono::steady_clock;

constexpr double kPi = 3.14159265358979323846;
constexpr double kTurnS = 20.0;  // gravity's turn
constexpr double kG = 9.81;
constexpr float kMagnetic[3] = {22.0f, -5.0f, -40.0f};
constexpr float kPressure = 1000.5f;
constexpr van_vm_location kFix = {51.477928, -0.001545, 46.0, 0.0, 0.0, 5.0};
constexpr auto kFramePeriod = std::chrono::microseconds(33333);
constexpr auto kBatteryStep = std::chrono::seconds(15);
constexpr auto kCountsPeriod = std::chrono::seconds(1);
// the app's prompts (GuestFingerprintRequests.enrollmentGap, .rerequestGap)
constexpr auto kEnrollmentGap = std::chrono::seconds(5);
constexpr auto kRerequestGap = std::chrono::milliseconds(500);
constexpr uint32_t kSensors[] = {VAN_VM_SENSOR_ACCELERATION, VAN_VM_SENSOR_GYROSCOPE, VAN_VM_SENSOR_MAGNETIC_FIELD,
                                 VAN_VM_SENSOR_PRESSURE, VAN_VM_SENSOR_LIGHT};

// A line on standard error (never from a callback: note())
void say(const char* format, ...) __attribute__((format(printf, 1, 2)));
void say(const char* format, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, format);
    std::vsnprintf(line, sizeof(line), format, ap);
    va_end(ap);
    std::fprintf(stderr, "van-run-bridges: %s\n", line);
}

// ---- the sources' state: set by the callbacks (the pipe services'
// thread: short), read by the feeder thread ----

struct State {
    std::mutex mu;
    bool camera_on = false;
    uint32_t width = 0, height = 0;
    uint64_t camera_generation = 0;
    uint32_t sensor_period_ms[VAN_VM_SENSOR_COUNT] = {};  // 0: off
    bool location_on = false;
    bool boot_completed = false;
    bool audio_on[2] = {};
    uint32_t audio_rate[2] = {}, audio_channels[2] = {};
    uint32_t vibrations = 0;  // the vibrate calls: the light sensor's marker
    int32_t fp_request = VAN_VM_FINGERPRINT_NONE;  // the guest's last request
    uint64_t fp_generation = 0;                    // its changes
    // Bluetooth LE: the guest's scan, its wish to connect VAN Pulse, the
    // GATT requests and refused connections for the feeder to answer
    bool bt_scan = false;
    bool bt_want = false;
    uint64_t bt_want_generation = 0;
    struct BtRequest {
        uint64_t request;
        uint32_t op;
        uint32_t attribute;
        std::vector<uint8_t> value;
    };
    std::vector<BtRequest> bt_requests;
    std::vector<uint64_t> bt_refused;
    std::vector<uint32_t> dials;                   // hand-offs dialled, not yet answered
    std::vector<std::string> lines;  // the callbacks' lines, for the feeder to write
};

State& state()
{
    static auto* s = new State;
    return *s;
}

// A callback's line, kept for the feeder (no I/O under the pipe lock); the
// caller holds state().mu
void note(const char* format, ...) __attribute__((format(printf, 1, 2)));
void note(const char* format, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, format);
    std::vsnprintf(line, sizeof(line), format, ap);
    va_end(ap);
    state().lines.emplace_back(line);
}

// The callbacks' lines so far, written out (the feeder, and at the exit)
void write_lines()
{
    std::vector<std::string> lines;
    {
        std::lock_guard lock(state().mu);
        lines.swap(state().lines);
    }
    // whole (a notification's line is longer than say()'s)
    for (const auto& l : lines) std::fprintf(stderr, "van-run-bridges: %s\n", l.c_str());
}

// ---- the camera's frames ----

// JFIF (full-range BT.601) Y, Cb, Cr of the bars
struct Yuv {
    uint8_t y, u, v;
};
constexpr Yuv kBars[8] = {
    {255, 128, 128},  // white
    {226, 1, 149},    // yellow
    {179, 171, 1},    // cyan
    {150, 44, 21},    // green
    {105, 212, 235},  // magenta
    {76, 85, 255},    // red
    {29, 255, 107},   // blue
    {0, 128, 128},    // black
};

void draw_frame(std::vector<uint8_t>& nv21, uint32_t w, uint32_t h, uint64_t n)
{
    nv21.resize(size_t{w} * h * 3 / 2);
    uint8_t* y = nv21.data();
    uint8_t* vu = y + size_t{w} * h;
    const uint32_t sq = h / 6;
    const uint32_t sx = static_cast<uint32_t>((n * 8) % (w - sq)), sy = h / 2 - sq / 2;
    for (uint32_t r = 0; r < h; r++) {
        for (uint32_t c = 0; c < w; c++) {
            Yuv p = kBars[c * 8 / w];
            if (r < h / 4 && c < w / 4) p = (((r / 16) ^ (c / 16)) & 1) ? kBars[0] : kBars[7];
            if (c >= sx && c < sx + sq && r >= sy && r < sy + sq) p = kBars[6];
            y[size_t{r} * w + c] = p.y;
            if (!(r & 1) && !(c & 1)) {
                vu[size_t{r / 2} * w + c] = p.v;
                vu[size_t{r / 2} * w + c + 1] = p.u;
            }
        }
    }
}

// ---- Bluetooth LE: the synthetic peripherals ----

constexpr uint64_t kPulse = 0x50756c7365ull;   // "Pulse"
constexpr uint64_t kBeacon = 0x426561636eull;  // "Beacn"

van_vm_bt_uuid uuid16(uint16_t v)
{
    van_vm_bt_uuid u{};
    u.bytes[0] = static_cast<uint8_t>(v >> 8);
    u.bytes[1] = static_cast<uint8_t>(v);
    u.size = 2;
    return u;
}

// 7f1e00xx-5642-4c45-9b3a-56414e544553
van_vm_bt_uuid test_uuid(uint8_t xx)
{
    const uint8_t b[16] = {0x7f, 0x1e, 0x00, xx, 0x56, 0x42, 0x4c, 0x45, 0x9b, 0x3a, 0x56, 0x41, 0x4e, 0x54, 0x45, 0x53};
    van_vm_bt_uuid u{};
    std::memcpy(u.bytes, b, 16);
    u.size = 16;
    return u;
}

van_vm_bt_attribute attribute(uint32_t kind, uint32_t id, van_vm_bt_uuid uuid, uint32_t properties = 0)
{
    van_vm_bt_attribute a{};
    a.kind = kind;
    a.id = id;
    a.uuid = uuid;
    a.properties = properties;
    return a;
}

// VAN Pulse's database: Heart Rate, then the test service
std::vector<van_vm_bt_attribute> pulse_database()
{
    return {
        attribute(VAN_VM_BT_PRIMARY_SERVICE, 100, uuid16(0x180d)),
        attribute(VAN_VM_BT_CHARACTERISTIC, 1, uuid16(0x2a37), 0x10),  // notify
        attribute(VAN_VM_BT_DESCRIPTOR, 2, uuid16(0x2902)),
        attribute(VAN_VM_BT_CHARACTERISTIC, 3, uuid16(0x2a38), 0x02),  // read
        attribute(VAN_VM_BT_CHARACTERISTIC, 4, uuid16(0x2a39), 0x08),  // write
        attribute(VAN_VM_BT_PRIMARY_SERVICE, 200, test_uuid(0x01)),
        attribute(VAN_VM_BT_CHARACTERISTIC, 5, test_uuid(0x02), 0x0e),  // read, write, write without response
        attribute(VAN_VM_BT_DESCRIPTOR, 6, uuid16(0x2901)),
    };
}

void push_advertisements(uint64_t n)
{
    const van_vm_bt_uuid services[2] = {uuid16(0x180d), test_uuid(0x01)};
    const uint8_t company[] = {0xff, 0xff, 'V', 'A', 'N'};
    van_vm_bt_advertisement a{};
    a.size = sizeof(a);
    a.peripheral = kPulse;
    a.rssi = -55 - static_cast<int32_t>(n % 4);
    a.connectable = 1;
    a.name = "VAN Pulse";
    a.name_len = 9;
    a.tx_power = -4;
    a.services = services;
    a.service_count = 2;
    a.manufacturer = company;
    a.manufacturer_len = sizeof(company);
    android::bluetooth_advertisement(a);
    uint8_t beacon[25] = {0xff, 0xff, 0x02, 0x15};
    for (size_t i = 4; i < sizeof(beacon); i++) beacon[i] = static_cast<uint8_t>(i);
    van_vm_bt_advertisement b{};
    b.size = sizeof(b);
    b.peripheral = kBeacon;
    b.rssi = -72;
    b.tx_power = 127;
    b.manufacturer = beacon;
    b.manufacturer_len = sizeof(beacon);
    android::bluetooth_advertisement(b);
}

const char* bt_op_name(uint32_t op)
{
    switch (op) {
    case VAN_VM_BT_READ: return "read";
    case VAN_VM_BT_WRITE: return "write";
    case VAN_VM_BT_WRITE_NO_RESPONSE: return "write-no-response";
    case VAN_VM_BT_NOTIFY_ON: return "notify-on";
    case VAN_VM_BT_NOTIFY_OFF: return "notify-off";
    default: return "unknown";
    }
}

// ---- the feeder: one host thread for every source ----

void feed()
{
    State& s = state();
    const auto t0 = Clock::now();
    auto next_frame = t0;
    Clock::time_point next_sensor[VAN_VM_SENSOR_COUNT] = {};
    auto next_fix = t0;
    Clock::time_point battery_at{}, battery_look{};
    unsigned battery_step = 0;
    bool battery_held = false;
    const char* hold = std::getenv("VAN_BRIDGES_BATTERY_HOLD");
    if (hold && !*hold) hold = nullptr;
    const char* finger_file = std::getenv("VAN_BRIDGES_FINGER_FILE");
    if (finger_file && !*finger_file) finger_file = nullptr;
    const char* touch_file = std::getenv("VAN_BRIDGES_TOUCH_FILE");
    if (touch_file && !*touch_file) touch_file = nullptr;
    // the request being answered, the finger down and when it goes up, the
    // next touch
    int32_t request = VAN_VM_FINGERPRINT_NONE;
    uint64_t request_generation = 0;
    Clock::time_point finger_up{}, next_touch{};
    int32_t finger = 0, answer = 1;
    bool answered = false;
    // the app's prompts: finger 1 answered this request (or it is a
    // re-request); the end of the last such request, of the last enrolment
    // that touched
    bool answered1 = false;
    std::optional<Clock::time_point> answered_end, enrolled_end;
    // the panel's key: the touch file's last content, when it is looked at
    // next, a touch to give
    std::string touch_last;
    Clock::time_point touch_look{};
    int32_t touch_pending = 0;
    std::vector<uint8_t> frame;
    uint64_t frames = 0, generation = 0, frames_logged = 0;
    std::vector<int16_t> pcm(4800 * 2);
    uint64_t speaker_frames = 0, speaker_nonzero = 0, mic_frames = 0;
    double tone_phase = 0;
    auto next_audio_log = t0;
    // the speaker's half-second blocks (Goertzel at 1 kHz on channel 0)
    bool was_on[2] = {};
    uint32_t block_frames = 0, block_silent = 0, zero_run = 0;
    double block_energy = 0, g1 = 0, g2 = 0;
    // ... and its 20 ms windows (tonal: rms at least 30, 0.9 at 1 kHz)
    uint32_t win_frames = 0, windows = 0, tonal = 0;
    double win_energy = 0, h1 = 0, h2 = 0;
    // ... and its onsets: frames of near silence before, the stream's frames
    uint64_t quiet_frames = 0, stream_frames = 0;
    // the microphone's stream: when it began, the frames written since
    Clock::time_point mic_since{};
    uint64_t mic_written = 0;
    auto next_counts = t0;
    // Bluetooth LE: the advertisements, VAN Pulse's link and values
    auto next_advertisement = t0;
    uint64_t advertisements = 0;
    uint64_t bt_generation = 0;
    bool bt_connecting = false, bt_connected = false, bt_notify = false;
    Clock::time_point bt_connect_at{}, next_beat{};
    uint32_t beats = 0;
    std::vector<uint8_t> test_value(100);
    for (size_t i = 0; i < test_value.size(); i++) test_value[i] = static_cast<uint8_t>(i * 7 + 3);
    const std::vector<van_vm_bt_attribute> database = pulse_database();
    for (;;) {
        write_lines();
        const auto now = Clock::now();
        bool camera, location, booted, audio_on[2];
        uint32_t w, h, periods[VAN_VM_SENSOR_COUNT], audio_rate[2], audio_ch[2], marker;
        uint64_t gen, fp_generation;
        int32_t fp_request;
        bool bt_scan, bt_want;
        uint64_t bt_want_generation;
        std::vector<State::BtRequest> bt_requests;
        std::vector<uint64_t> bt_refused;
        {
            std::lock_guard lock(s.mu);
            fp_request = s.fp_request;
            fp_generation = s.fp_generation;
            bt_scan = s.bt_scan;
            bt_want = s.bt_want;
            bt_want_generation = s.bt_want_generation;
            bt_requests.swap(s.bt_requests);
            bt_refused.swap(s.bt_refused);
            camera = s.camera_on;
            w = s.width;
            h = s.height;
            gen = s.camera_generation;
            location = s.location_on;
            booted = s.boot_completed;
            marker = s.vibrations;
            for (int i = 0; i < VAN_VM_SENSOR_COUNT; i++) periods[i] = s.sensor_period_ms[i];
            for (int d = 0; d < 2; d++) {
                audio_on[d] = s.audio_on[d];
                audio_rate[d] = s.audio_rate[d];
                audio_ch[d] = s.audio_channels[d];
            }
        }
        // Bluetooth LE
        if (bt_scan && now >= next_advertisement) {
            push_advertisements(advertisements++);
            next_advertisement = now + std::chrono::milliseconds(200);
            if (advertisements % 100 == 1) {
                say("bluetooth: %llu advertisements pushed", static_cast<unsigned long long>(advertisements) * 2);
            }
        }
        if (bt_want_generation != bt_generation) {
            bt_generation = bt_want_generation;
            if (bt_want && !bt_connected) {
                bt_connecting = true;
                bt_connect_at = now + std::chrono::milliseconds(300);
            } else if (!bt_want) {
                bt_connecting = false;
                if (bt_connected) say("bluetooth: VAN Pulse disconnected by the guest after %u notifications", beats);
                bt_connected = bt_notify = false;
            }
        }
        if (bt_connecting && now >= bt_connect_at) {
            bt_connecting = false;
            const bool ok = android::bluetooth_connected(kPulse, database.data(), static_cast<uint32_t>(database.size()),
                                                         247);
            bt_connected = ok;
            say("bluetooth: VAN Pulse connected, its database pushed (%zu attributes)%s", database.size(),
                ok ? "" : ": refused");
        }
        for (uint64_t p : bt_refused) {
            android::bluetooth_disconnected(p, VAN_VM_BT_FAILED);
            say("bluetooth: connection to %s failed", p == kBeacon ? "the beacon" : "another peripheral");
        }
        for (const auto& r : bt_requests) {
            uint8_t error = 0;
            std::vector<uint8_t> value;
            switch (r.op) {
            case VAN_VM_BT_READ:
                if (r.attribute == 3) {
                    value = {0x01};  // chest
                } else if (r.attribute == 5) {
                    value = test_value;
                } else if (r.attribute == 6) {
                    const char d[] = "VAN test value";
                    value.assign(d, d + sizeof(d) - 1);
                } else {
                    error = 0x02;  // read not permitted
                }
                break;
            case VAN_VM_BT_WRITE:
            case VAN_VM_BT_WRITE_NO_RESPONSE:
                if (r.attribute == 4) {
                    error = r.value == std::vector<uint8_t>{0x01} ? 0 : 0x80;  // Control Point Not Supported
                } else if (r.attribute == 5) {
                    test_value = r.value;
                } else {
                    error = 0x03;  // write not permitted
                }
                break;
            case VAN_VM_BT_NOTIFY_ON:
            case VAN_VM_BT_NOTIFY_OFF:
                if (r.attribute == 1) {
                    bt_notify = r.op == VAN_VM_BT_NOTIFY_ON;
                    next_beat = now;
                } else {
                    error = 0x06;
                }
                break;
            default:
                error = 0x0e;
                break;
            }
            if (r.op != VAN_VM_BT_WRITE_NO_RESPONSE) {
                android::bluetooth_gatt_result(kPulse, r.request, error, value.empty() ? nullptr : value.data(),
                                               value.size());
            }
            say("bluetooth: answered %s %u (%zu bytes): error 0x%02x, %zu bytes", bt_op_name(r.op), r.attribute,
                r.value.size(), error, value.size());
        }
        if (bt_connected && bt_notify && now >= next_beat) {
            const uint8_t beat[2] = {0x00, static_cast<uint8_t>(60 + beats % 40)};
            android::bluetooth_notification(kPulse, 1, beat, sizeof(beat));
            beats++;
            next_beat = now + std::chrono::seconds(1);
            if (beats <= 5 || beats % 30 == 0) say("bluetooth: notification %u", beats);
        }
        // camera 0
        if (camera && gen != generation) {
            generation = gen;
            frames = frames_logged = 0;
            next_frame = now;
        }
        if (camera && now >= next_frame) {
            draw_frame(frame, w, h, frames);
            const int64_t ts = std::chrono::duration_cast<std::chrono::nanoseconds>(now - t0).count();
            if (android::camera_frame(0, frame.data(), frame.size(), w, h, ts)) frames++;
            if (frames >= frames_logged + 300) {
                say("camera 0: %llu frames pushed at %ux%u", static_cast<unsigned long long>(frames), w, h);
                frames_logged = frames;
            }
            next_frame += kFramePeriod;
            if (next_frame < now) next_frame = now + kFramePeriod;
        }
        if (camera && now >= next_counts) {
            const android::CameraCounts c = android::camera_counts(0);
            say("camera 0 counts at %.3f s: pushed %llu, read %llu, new %llu",
                std::chrono::duration<double>(now - t0).count(), static_cast<unsigned long long>(c.pushed),
                static_cast<unsigned long long>(c.read), static_cast<unsigned long long>(c.fresh));
            next_counts = now + kCountsPeriod;
        }
        // sensors
        const double t = std::chrono::duration<double>(now - t0).count();
        const double wt = 2 * kPi * t / kTurnS;
        for (uint32_t id : kSensors) {
            if (!periods[id] || now < next_sensor[id]) continue;
            float v[3] = {};
            uint32_t n = 3;
            switch (id) {
            case VAN_VM_SENSOR_ACCELERATION:
                v[0] = static_cast<float>(kG * std::sin(wt));
                v[1] = static_cast<float>(kG * std::cos(wt));
                break;
            case VAN_VM_SENSOR_GYROSCOPE:
                v[2] = static_cast<float>(2 * kPi / kTurnS);
                break;
            case VAN_VM_SENSOR_MAGNETIC_FIELD:
                for (int i = 0; i < 3; i++) v[i] = kMagnetic[i];
                break;
            case VAN_VM_SENSOR_LIGHT:
                v[0] = static_cast<float>(marker);
                n = 1;
                break;
            default:
                v[0] = kPressure;
                n = 1;
                break;
            }
            android::sensor_event(static_cast<int32_t>(id), v, n);
            next_sensor[id] = now + std::chrono::milliseconds(periods[id]);
        }
        // location
        if (location && now >= next_fix) {
            if (android::location_update(kFix)) say("location: fix %.6f, %.6f", kFix.latitude_deg, kFix.longitude_deg);
            next_fix = now + std::chrono::seconds(1);
        }
        // battery steps after the boot, until the hold file exists
        static const van_vm_battery kSteps[] = {
            {sizeof(van_vm_battery), 80, 0, 0, 0},
            {sizeof(van_vm_battery), 50, 1, 1, 0},
            {sizeof(van_vm_battery), 100, 0, 1, 0},
            {sizeof(van_vm_battery), 15, 0, 0, 0},
        };
        if (booted && hold && !battery_held && now >= battery_look) {
            battery_look = now + std::chrono::milliseconds(250);
            if (access(hold, F_OK) == 0) {
                battery_held = true;
                android::battery_set(kSteps[0]);
                say("battery held at %d%%", kSteps[0].percent);
            }
        }
        if (booted && !battery_held && now >= battery_at) {
            const van_vm_battery& b = kSteps[battery_step % 4];
            android::battery_set(b);
            say("battery step %u: %d%%%s%s", battery_step, b.percent, b.charging ? ", charging" : "",
                b.ac ? ", external power" : "");
            battery_step++;
            battery_at = now + kBatteryStep;
        }
        // the fingerprint: the guest's requests answered as the app does
        // (a prompt per request but a re-request's and Settings' second
        // enroll session's; once for an authenticate, touch after touch for
        // an enroll)
        if (finger && now >= finger_up) {
            const bool ok = android::fingerprint_touch(0);
            say("fingerprint: finger %d up%s", finger, ok ? "" : " (not passed on)");
            finger = 0;
            next_touch = now + std::chrono::seconds(1);
        }
        if (fp_generation != request_generation) {
            request_generation = fp_generation;
            // the request that ended (one of the same kind may follow at
            // once): its end opens the windows of the next one's
            if (request != VAN_VM_FINGERPRINT_NONE) {
                if (answered1) answered_end = now;
                else answered_end.reset();
                if (request == VAN_VM_FINGERPRINT_ENROLL && answered1) enrolled_end = now;
            }
            if (fp_request == VAN_VM_FINGERPRINT_AUTHENTICATE) enrolled_end.reset();
            request = fp_request;
            answered = false;
            answered1 = false;
            answer = 1;
            if (finger_file) {
                if (FILE* f = std::fopen(finger_file, "r")) {
                    if (std::fscanf(f, "%d", &answer) != 1 || answer < 0) answer = 1;
                    std::fclose(f);
                }
            }
            next_touch = now + std::chrono::milliseconds(500);
            if (request == VAN_VM_FINGERPRINT_ENROLL) {
                // its touches are the passed prompt's (or the grant's)
                answered1 = true;
                if (enrolled_end && now - *enrolled_end <= kEnrollmentGap) {
                    enrolled_end.reset();
                    say("fingerprint: enroll without a prompt (within %lld s of the last enrolment's end)",
                        static_cast<long long>(kEnrollmentGap.count()));
                } else {
                    say("fingerprint: prompt for enroll");
                }
            } else if (request == VAN_VM_FINGERPRINT_AUTHENTICATE) {
                if (answered_end && now - *answered_end <= kRerequestGap) {
                    answered = true;  // no prompt, no touch
                    answered1 = true;
                    say("fingerprint: authenticate without a prompt (a re-request %lld ms after an answered "
                        "request's end)",
                        static_cast<long long>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(now - *answered_end).count()));
                } else {
                    say("fingerprint: prompt for authenticate");
                }
            }
        }
        if (!finger && request == VAN_VM_FINGERPRINT_AUTHENTICATE && !answered && now >= next_touch) {
            answered = true;
            answered1 = answer == 1;
            say("fingerprint: answer finger %d for authenticate", answer);
            if (answer > 0) {
                const bool ok = android::fingerprint_touch(answer);
                say("fingerprint: finger %d down%s", answer, ok ? "" : " (not passed on)");
                finger = answer;
                finger_up = now + std::chrono::milliseconds(500);
            }
        }
        // the panel's key: a touch of the finger the touch file names now
        if (touch_file && now >= touch_look) {
            touch_look = now + std::chrono::milliseconds(250);
            std::string content;
            if (std::ifstream f(touch_file); f) std::getline(f, content);
            if (!content.empty() && content != touch_last) {
                touch_last = content;
                touch_pending = std::max(0, std::atoi(content.c_str()));
            }
        }
        if (!finger && touch_pending > 0) {
            const bool ok = android::fingerprint_touch(touch_pending);
            say("fingerprint: the panel's key: finger %d down%s", touch_pending, ok ? "" : " (not passed on)");
            finger = touch_pending;
            finger_up = now + std::chrono::milliseconds(500);
            touch_pending = 0;
        }
        if (!finger && request == VAN_VM_FINGERPRINT_ENROLL && now >= next_touch) {
            if (!answered) say("fingerprint: answer enroll");
            answered = true;
            const bool ok = android::fingerprint_touch(1);
            say("fingerprint: finger 1 down%s", ok ? "" : " (not passed on)");
            finger = 1;
            finger_up = now + std::chrono::milliseconds(500);
        }
        // audio (van_vm_audio_read() and _write()'s rings): the speaker
        // drained and counted, the microphone fed a tone
        audio::HostAudio& a = audio::host_audio();
        const uint32_t out_rate = audio_rate[VAN_VM_AUDIO_OUT], in_rate = audio_rate[VAN_VM_AUDIO_IN];
        if (!audio_on[VAN_VM_AUDIO_OUT] || !was_on[VAN_VM_AUDIO_OUT]) {
            block_frames = block_silent = zero_run = win_frames = windows = tonal = 0;
            block_energy = g1 = g2 = win_energy = h1 = h2 = 0;
            quiet_frames = stream_frames = 0;
        }
        if (audio_on[VAN_VM_AUDIO_OUT] && audio_ch[VAN_VM_AUDIO_OUT] && out_rate) {
            const uint32_t ch = audio_ch[VAN_VM_AUDIO_OUT];
            const double coeff = 2 * std::cos(2 * kPi * 1000.0 / out_rate);
            for (;;) {
                const size_t n = a.host_read(pcm.data(), 4800, ch);
                timespec read_mono{}, read_real{};
                if (n) {
                    clock_gettime(CLOCK_MONOTONIC, &read_mono);
                    clock_gettime(CLOCK_REALTIME, &read_real);
                }
                for (size_t f = 0; f < n; f++) {
                    const int v = pcm[f * ch];
                    if (std::abs(v) < 64) {
                        quiet_frames++;
                    } else {
                        if (std::abs(v) >= 2000 && quiet_frames >= out_rate / 20) {
                            const long long mono = static_cast<long long>(read_mono.tv_sec) * 1000000000LL +
                                                   read_mono.tv_nsec;
                            const long long real = static_cast<long long>(read_real.tv_sec) * 1000000000LL +
                                                   read_real.tv_nsec;
                            const long long in_read = static_cast<long long>(f) * 1000000000LL / out_rate;
                            say("audio: onset at mono %lld real %lld, frame %llu, chunk %zu at %zu, read at mono %lld",
                                mono + in_read, real + in_read, static_cast<unsigned long long>(stream_frames + f), n,
                                f, mono);
                        }
                        if (std::abs(v) >= 2000) quiet_frames = 0;
                    }
                    bool zero = true;
                    for (uint32_t c = 0; c < ch; c++) {
                        speaker_nonzero += pcm[f * ch + c] != 0;
                        zero = zero && pcm[f * ch + c] == 0;
                    }
                    // silence inside the stream: runs of at least 32 zero frames
                    zero_run = zero ? zero_run + 1 : 0;
                    if (zero_run == 32) block_silent += 32;
                    else if (zero_run > 32) block_silent++;
                    const double x = pcm[f * ch];
                    const double g0 = x + coeff * g1 - g2;
                    g2 = g1;
                    g1 = g0;
                    block_energy += x * x;
                    const double k0 = x + coeff * h1 - h2;
                    h2 = h1;
                    h1 = k0;
                    win_energy += x * x;
                    if (++win_frames == out_rate / 50) {
                        const double wp = h1 * h1 + h2 * h2 - coeff * h1 * h2;
                        windows++;
                        if (win_energy >= 30.0 * 30.0 * win_frames && 2 * wp / (win_frames * win_energy) >= 0.9)
                            tonal++;
                        win_frames = 0;
                        win_energy = h1 = h2 = 0;
                    }
                    if (++block_frames < out_rate / 2) continue;
                    const double power = g1 * g1 + g2 * g2 - coeff * g1 * g2;
                    const double tone = block_energy > 0 ? 2 * power / (block_frames * block_energy) : 0;
                    say("audio: speaker at %.3f s: %u Hz, %u frames, rms %.1f, %.3f at 1000 Hz, %u silent, %u of %u "
                        "windows tonal",
                        std::chrono::duration<double>(Clock::now() - t0).count(), out_rate, block_frames,
                        std::sqrt(block_energy / block_frames), tone, block_silent, tonal, windows);
                    block_frames = block_silent = windows = tonal = 0;
                    block_energy = g1 = g2 = 0;
                }
                speaker_frames += n;
                stream_frames += n;
                if (n < 4800) break;
            }
        }
        if (audio_on[VAN_VM_AUDIO_IN] && !was_on[VAN_VM_AUDIO_IN]) {
            mic_since = now;
            mic_written = 0;
            tone_phase = 0;
        }
        if (audio_on[VAN_VM_AUDIO_IN] && audio_ch[VAN_VM_AUDIO_IN] && in_rate) {
            // the frames due since the stream began, as a microphone makes
            // them; one that fell behind (a full ring) starts again at now
            const uint32_t ch = audio_ch[VAN_VM_AUDIO_IN];
            const auto due = static_cast<uint64_t>(std::chrono::duration<double>(now - mic_since).count() * in_rate);
            if (due > mic_written + in_rate / 5) mic_written = due - in_rate / 50;
            const size_t want = static_cast<size_t>(std::min<uint64_t>(due - std::min(due, mic_written), 4800));
            for (size_t f = 0; f < want; f++) {
                const double ph = tone_phase + 2 * kPi * 1000.0 * static_cast<double>(f) / in_rate;
                const auto v = static_cast<int16_t>(8191 * std::sin(ph));
                for (uint32_t c = 0; c < ch; c++) pcm[f * ch + c] = v;
            }
            const size_t n = want ? a.host_write(pcm.data(), want, ch) : 0;
            // the tone goes on from the last frame taken
            tone_phase = std::fmod(tone_phase + 2 * kPi * 1000.0 * static_cast<double>(n) / in_rate, 2 * kPi);
            mic_written += want;
            mic_frames += n;
        }
        was_on[VAN_VM_AUDIO_OUT] = audio_on[VAN_VM_AUDIO_OUT];
        was_on[VAN_VM_AUDIO_IN] = audio_on[VAN_VM_AUDIO_IN];
        if (now >= next_audio_log) {
            if (speaker_frames || mic_frames) {
                say("audio: speaker %llu frames (%llu samples not 0), microphone %llu frames",
                    static_cast<unsigned long long>(speaker_frames), static_cast<unsigned long long>(speaker_nonzero),
                    static_cast<unsigned long long>(mic_frames));
            }
            next_audio_log = now + std::chrono::seconds(10);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// VAN_BRIDGES_STOP_FILE: the run asked to stop once the file exists,
// watched for VAN_BRIDGES_STOP_WAIT seconds
void watch_stop_file(std::string path, std::chrono::seconds wait)
{
    const auto deadline = Clock::now() + wait;
    while (access(path.c_str(), F_OK) != 0) {
        if (Clock::now() >= deadline) {
            say("no stop file within %lld s; not watched any longer", static_cast<long long>(wait.count()));
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    say("stop requested (%s)", path.c_str());
    if (van_kernel_host_request_stop() != 0) say("no kernel runs to stop");
}

// ---- the calls (VAN_BRIDGES_CALL_FILE, the hand-offs' answers) ----

void watch_calls(std::string path, std::chrono::seconds wait)
{
    const auto deadline = Clock::now() + wait;
    std::string last;
    bool connect = false;
    struct Pending {
        uint32_t id;
        Clock::time_point at;
    };
    std::vector<Pending> answers;
    std::vector<uint32_t> active;
    while (Clock::now() < deadline) {
        const auto now = Clock::now();
        std::vector<uint32_t> dials;
        {
            std::lock_guard lock(state().mu);
            dials.swap(state().dials);
        }
        for (uint32_t id : dials) {
            if (connect) {
                const bool ok = android::modem_handoff_state(id, VAN_VM_HANDOFF_DIALING);
                say("call: hand-off %u: the host's call dials%s", id, ok ? "" : " (not passed on)");
            }
            answers.push_back({id, now + std::chrono::milliseconds(1500)});
        }
        for (auto it = answers.begin(); it != answers.end();) {
            if (now < it->at) {
                ++it;
                continue;
            }
            const int32_t st = connect ? VAN_VM_HANDOFF_ACTIVE : VAN_VM_HANDOFF_ENDED;
            const bool ok = android::modem_handoff_state(it->id, st);
            say("call: hand-off %u: %s%s", it->id, connect ? "connected (active)" : "cancelled (ended)",
                ok ? "" : " (not passed on)");
            if (connect) active.push_back(it->id);
            it = answers.erase(it);
        }
        std::string content;
        if (!path.empty()) {
            std::ifstream f(path);
            std::getline(f, content);
        }
        if (!content.empty() && content != last) {
            last = content;
            std::string serial, command, arg;
            std::istringstream in(content);
            in >> serial >> command >> arg;
            std::string outcome = "unknown command";
            if (command == "incoming") {
                outcome = android::modem_incoming_call(arg) ? "sent" : "refused";
            } else if (command == "hangup") {
                outcome = android::modem_remote_hangup() ? "sent" : "refused";
            } else if (command == "outgoing" && (arg == "simulated" || arg == "host")) {
                outcome = android::set_outgoing_calls(arg == "host" ? VAN_VM_OUTGOING_HOST : VAN_VM_OUTGOING_SIMULATED)
                              ? "set"
                              : "refused";
            } else if (command == "handoff" && (arg == "cancel" || arg == "connect")) {
                connect = arg == "connect";
                outcome = "set";
            } else if (command == "handoff-end") {
                for (uint32_t id : active) android::modem_handoff_state(id, VAN_VM_HANDOFF_ENDED);
                outcome = std::to_string(active.size()) + " ended";
                active.clear();
            }
            say("call: %s%s%s: %s", command.c_str(), arg.empty() ? "" : " ", arg.c_str(), outcome.c_str());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    say("the call file is not watched any longer");
}

// A keyboard's name (default, host, guest) as van/vm.h's value; UINT32_MAX
// for another
uint32_t keyboard_value(const std::string& k)
{
    if (k == "default") return VAN_VM_KEYBOARD_DEFAULT;
    if (k == "host") return VAN_VM_KEYBOARD_HOST;
    if (k == "guest") return VAN_VM_KEYBOARD_GUEST;
    return UINT32_MAX;
}

// VAN_BRIDGES_KEYBOARD: the start's keyboard (unset or another value: default)
uint32_t start_keyboard()
{
    const char* k = std::getenv("VAN_BRIDGES_KEYBOARD");
    const uint32_t v = keyboard_value(k ? k : "default");
    return v == UINT32_MAX ? uint32_t{VAN_VM_KEYBOARD_DEFAULT} : v;
}

// VAN_BRIDGES_KEYBOARD_FILE: each new content (default, host or guest) a
// live change of the guest's keyboard, as van_vm_set_keyboard() makes it,
// watched for wait
void watch_keyboard_file(std::string path, std::chrono::seconds wait)
{
    const auto deadline = Clock::now() + wait;
    std::string last;
    while (Clock::now() < deadline) {
        std::string k;
        std::ifstream(path) >> k;
        if (!k.empty() && k != last && keyboard_value(k) != UINT32_MAX) {
            last = k;
            const bool ok = android::set_keyboard(keyboard_value(k));
            say("keyboard %s (live)%s", k.c_str(), ok ? "" : ": refused");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    say("the keyboard file is not watched any longer");
}

// A notifications mode's name (default, off, on) as van/vm.h's value;
// UINT32_MAX for another
uint32_t notifications_value(const std::string& m)
{
    if (m == "default") return VAN_VM_NOTIFICATIONS_DEFAULT;
    if (m == "off") return VAN_VM_NOTIFICATIONS_OFF;
    if (m == "on") return VAN_VM_NOTIFICATIONS_ON;
    return UINT32_MAX;
}

// VAN_BRIDGES_NOTIFICATIONS: the start's (unset or another value: default)
uint32_t start_notifications()
{
    const char* m = std::getenv("VAN_BRIDGES_NOTIFICATIONS");
    const uint32_t v = notifications_value(m ? m : "default");
    return v == UINT32_MAX ? uint32_t{VAN_VM_NOTIFICATIONS_DEFAULT} : v;
}

// A file's whole content, its trailing line ending dropped
std::string file_text(const std::string& path)
{
    std::ifstream f(path);
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text;
}

// VAN_BRIDGES_NOTIFICATIONS_FILE: each new content a live change;
// VAN_BRIDGES_NOTIFICATION_OPEN_FILE: each new content a tap of that key
void watch_notification_files(std::string modes, std::string opens, std::chrono::seconds wait)
{
    const auto deadline = Clock::now() + wait;
    std::string last_mode, last_open;
    while (Clock::now() < deadline) {
        if (!modes.empty()) {
            const std::string m = file_text(modes);
            if (!m.empty() && m != last_mode && notifications_value(m) != UINT32_MAX) {
                last_mode = m;
                const bool ok = android::set_notifications(notifications_value(m));
                say("notifications %s (live)%s", m.c_str(), ok ? "" : ": refused");
            }
        }
        if (!opens.empty()) {
            const std::string k = file_text(opens);
            if (!k.empty() && k != last_open) {
                last_open = k;
                const bool ok = android::notification_open(k);
                std::fprintf(stderr, "van-run-bridges: notification open %s: %s\n", k.c_str(),
                             ok ? "passed" : "refused");
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    say("the notification files are not watched any longer");
}

void start_feeder()
{
    static std::once_flag once;
    std::call_once(once, [] {
        std::atexit(write_lines);
        van::runtime::start_host_thread(feed).detach();
        long long wait = 3600;
        if (const char* w = std::getenv("VAN_BRIDGES_STOP_WAIT"); w && *w) wait = std::max(1LL, std::atoll(w));
        if (const char* f = std::getenv("VAN_BRIDGES_STOP_FILE"); f && *f) {
            van::runtime::start_host_thread([path = std::string(f), wait] {
                watch_stop_file(path, std::chrono::seconds(wait));
            }).detach();
        }
        if (const char* f = std::getenv("VAN_BRIDGES_KEYBOARD_FILE"); f && *f) {
            van::runtime::start_host_thread([path = std::string(f), wait] {
                watch_keyboard_file(path, std::chrono::seconds(wait));
            }).detach();
        }
        // the hand-offs' answers, and the call file's commands
        const char* calls = std::getenv("VAN_BRIDGES_CALL_FILE");
        van::runtime::start_host_thread([path = std::string(calls ? calls : ""), wait] {
            watch_calls(path, std::chrono::seconds(wait));
        }).detach();
        const char* modes = std::getenv("VAN_BRIDGES_NOTIFICATIONS_FILE");
        const char* opens = std::getenv("VAN_BRIDGES_NOTIFICATION_OPEN_FILE");
        if ((modes && *modes) || (opens && *opens)) {
            van::runtime::start_host_thread([m = std::string(modes ? modes : ""), o = std::string(opens ? opens : ""),
                                             wait] { watch_notification_files(m, o, std::chrono::seconds(wait)); })
                .detach();
        }
    });
}

// ---- the host's callbacks (vm.h: return at once) ----

void sensor_enable(void*, int32_t sensor, int32_t on, uint32_t period_ms)
{
    if (sensor < 0 || sensor >= VAN_VM_SENSOR_COUNT) return;
    {
        std::lock_guard lock(state().mu);
        state().sensor_period_ms[sensor] = on ? (period_ms ? period_ms : 10) : 0;
        if (on) note("sensor %d on, %u ms", sensor, period_ms);
        else note("sensor %d off", sensor);
    }
    start_feeder();
}

void location_enable(void*, int32_t on)
{
    {
        std::lock_guard lock(state().mu);
        state().location_on = on != 0;
        note("location %s", on ? "on" : "off");
    }
    start_feeder();
}

int32_t camera_start(void*, uint32_t index, uint32_t width, uint32_t height)
{
    if (index != 0) return -1;
    {
        std::lock_guard lock(state().mu);
        state().camera_on = true;
        state().width = width;
        state().height = height;
        state().camera_generation++;
        note("camera %u start %ux%u", index, width, height);
    }
    start_feeder();
    return 0;
}

void camera_stop(void*, uint32_t index)
{
    std::lock_guard lock(state().mu);
    state().camera_on = false;
    note("camera %u stop", index);
}

void audio_stream(void*, int32_t dir, int32_t on, uint32_t rate, uint32_t channels)
{
    if (dir != VAN_VM_AUDIO_OUT && dir != VAN_VM_AUDIO_IN) return;
    {
        std::lock_guard lock(state().mu);
        state().audio_on[dir] = on != 0;
        state().audio_rate[dir] = rate;
        state().audio_channels[dir] = channels;
        note("audio %s %s %u Hz, %u channels", dir == VAN_VM_AUDIO_OUT ? "out" : "in", on ? "on" : "off", rate,
             channels);
    }
    start_feeder();
}

void vibrate(void*, uint32_t duration_ms, uint32_t amplitude)
{
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    const long long at = static_cast<long long>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
    uint32_t marker;
    {
        std::lock_guard lock(state().mu);
        marker = ++state().vibrations;
        note("vibrate %u ms, amplitude %u, marker %u, at %lld ms", duration_ms, amplitude, marker, at);
    }
    // the marker to the guest at once (a push: allowed from a callback)
    const float v = static_cast<float>(marker);
    android::sensor_event(VAN_VM_SENSOR_LIGHT, &v, 1);
}

const char* request_name(int32_t kind)
{
    switch (kind) {
    case VAN_VM_FINGERPRINT_AUTHENTICATE: return "authenticate";
    case VAN_VM_FINGERPRINT_ENROLL: return "enroll";
    default: return "none";
    }
}

void fingerprint_request(void*, int32_t kind)
{
    {
        std::lock_guard lock(state().mu);
        state().fp_request = kind;
        state().fp_generation++;
        note("fingerprint: request %s", request_name(kind));
    }
    start_feeder();
}

void bt_scan(void*, int32_t on, int32_t active)
{
    {
        std::lock_guard lock(state().mu);
        state().bt_scan = on != 0;
        note("bluetooth: scan %s", on ? (active ? "on (active)" : "on (passive)") : "off");
    }
    start_feeder();
}

void bt_connect(void*, uint64_t peripheral, int32_t on)
{
    {
        std::lock_guard lock(state().mu);
        State& s = state();
        note("bluetooth: connect %s %s",
             peripheral == kPulse ? "VAN Pulse" : peripheral == kBeacon ? "the beacon" : "another peripheral",
             on ? "on" : "off");
        if (peripheral == kPulse) {
            s.bt_want = on != 0;
            s.bt_want_generation++;
        } else if (on) {
            s.bt_refused.push_back(peripheral);
        }
    }
    start_feeder();
}

void bt_gatt(void*, const van_vm_bt_gatt_request* r)
{
    {
        std::lock_guard lock(state().mu);
        State::BtRequest q;
        q.request = r->request;
        q.op = r->op;
        q.attribute = r->attribute;
        if (r->value && r->len) q.value.assign(r->value, r->value + r->len);
        state().bt_requests.push_back(std::move(q));
        note("bluetooth: gatt %s %u (%u bytes)", bt_op_name(r->op), r->attribute, r->len);
    }
    start_feeder();
}

void call_handoff(void*, int32_t event, uint32_t id, const char* number, int32_t emergency)
{
    {
        std::lock_guard lock(state().mu);
        if (event == VAN_VM_CALL_DIAL) {
            note("call: hand-off %u dial %s emergency %d", id, number ? number : "(none)", emergency);
            state().dials.push_back(id);
        } else {
            note("call: hand-off %u guest ended", id);
        }
    }
    start_feeder();
}

// VAN_BRIDGES_OUTGOING: the start's outgoing calls (unset or another value: simulated)
uint32_t start_outgoing()
{
    const char* o = std::getenv("VAN_BRIDGES_OUTGOING");
    return o && std::string(o) == "host" ? uint32_t{VAN_VM_OUTGOING_HOST} : uint32_t{VAN_VM_OUTGOING_SIMULATED};
}

// A string as JSON's
std::string json(const char* s)
{
    std::string out = "\"";
    for (const char* p = s ? s : ""; *p; p++) {
        const auto c = static_cast<unsigned char>(*p);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < 0x20) {
            char u[8];
            std::snprintf(u, sizeof(u), "\\u%04x", c);
            out += u;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + "\"";
}

const char* notification_kind(int32_t kind)
{
    switch (kind) {
    case VAN_VM_NOTIFICATION_POSTED: return "posted";
    case VAN_VM_NOTIFICATION_REMOVED: return "removed";
    case VAN_VM_NOTIFICATION_SYNCED: return "synced";
    case VAN_VM_NOTIFICATION_OPENED: return "opened";
    case VAN_VM_NOTIFICATION_STATE: return "state";
    default: return "unknown";
    }
}

// An icon's bytes as a recorded value: "none", "bad", or "png <w>x<h> <bytes>"
std::string icon(const uint8_t* bytes, uint64_t size)
{
    if (!bytes || !size) return "none";
    const auto info =
        android::image_info(std::string_view(reinterpret_cast<const char*>(bytes), static_cast<size_t>(size)));
    if (!info) return "bad";
    return std::string(info->format == android::ImageInfo::Format::png ? "png " : "jpeg ") +
           std::to_string(info->width) + "x" + std::to_string(info->height) + " " + std::to_string(size);
}

// On the runtime's thread that reads the helper's channel: recorded only
void notification(void*, const van_vm_notification* n)
{
    std::string line = std::string("notification: {\"kind\":\"") + notification_kind(n->kind) + "\",\"key\":" +
                       json(n->key) + ",\"package\":" + json(n->package) + ",\"app\":" + json(n->app) +
                       ",\"title\":" + json(n->title) + ",\"text\":" + json(n->text) + ",\"detail\":" +
                       json(n->detail) + ",\"flags\":" + std::to_string(n->flags) + ",\"reason\":" +
                       std::to_string(n->reason) + ",\"count\":" + std::to_string(n->count) + ",\"state\":" +
                       std::to_string(n->state) + ",\"time\":" + std::to_string(n->post_time_ms) + ",\"size\":" +
                       std::to_string(n->size);
    std::string format = "none";
    uint32_t w = 0, h = 0;
    if (n->image && n->image_size) {
        const auto info = android::image_info(
            std::string_view(reinterpret_cast<const char*>(n->image), static_cast<size_t>(n->image_size)));
        format = !info ? "bad" : info->format == android::ImageInfo::Format::png ? "png" : "jpeg";
        if (info) {
            w = info->width;
            h = info->height;
        }
    }
    line += ",\"image_size\":" + std::to_string(n->image ? n->image_size : 0) + ",\"image_id\":" +
            json(n->image_id) + ",\"image_kind\":" + std::to_string(n->image_kind) + ",\"image_format\":\"" +
            format + "\",\"image_width\":" + std::to_string(w) + ",\"image_height\":" + std::to_string(h);
    // a conversation's (the struct's size reaches them)
    if (n->size >= offsetof(van_vm_notification, reserved3)) {
        line += ",\"sender\":" + json(n->sender) + ",\"conversation\":" + json(n->conversation) +
                ",\"conversation_id\":" + json(n->conversation_id) + ",\"participants\":" + json(n->participants) +
                ",\"group\":" + std::to_string(n->conversation_flags & VAN_VM_NOTIFICATION_GROUP) +
                ",\"avatar_id\":" + json(n->avatar_id) + ",\"avatar\":\"" + icon(n->avatar, n->avatar_size) +
                "\",\"group_icon_id\":" + json(n->group_icon_id) + ",\"group_icon\":\"" +
                icon(n->group_icon, n->group_icon_size) + "\"";
    }
    line += "}";
    {
        std::lock_guard lock(state().mu);
        state().lines.push_back(std::move(line));
    }
    start_feeder();
}

void boot_completed(void*)
{
    {
        std::lock_guard lock(state().mu);
        state().boot_completed = true;
        note("the guest's boot completed");
    }
    start_feeder();
}

van_vm_host make_host()
{
    van_vm_host h{};
    h.size = sizeof(h);
    h.version = VAN_VM_HOST_VERSION;
    for (uint32_t id : kSensors) h.sensors |= uint64_t{1} << id;
    h.sensor_enable = sensor_enable;
    h.location = 1;
    h.location_enable = location_enable;
    h.camera_count = 1;
    h.cameras[0].facing = 0;
    h.cameras[0].orientation_deg = 90;
    h.cameras[0].sizes[0] = {640, 480};
    h.cameras[0].sizes[1] = {1280, 720};
    h.cameras[0].sizes[2] = {320, 240};
    h.camera_start = camera_start;
    h.camera_stop = camera_stop;
    h.audio = 3;
    h.audio_stream = audio_stream;
    h.vibrate = vibrate;
    h.fingerprint_request = fingerprint_request;
    // the network, unless VAN_BRIDGES_WIFI=off (recorded: the embedder
    // level has no option file of its own, so the bridges boot test passes
    // wifi.backend = slirp itself, as libvan_vm does for 1)
    const char* wifi = std::getenv("VAN_BRIDGES_WIFI");
    h.network = wifi && std::string(wifi) == "off" ? 0 : 1;
    h.keyboard = start_keyboard();
    // the host's LE central, unless VAN_BRIDGES_BLUETOOTH=off (the app's
    // Bluetooth switch off)
    const char* bt = std::getenv("VAN_BRIDGES_BLUETOOTH");
    if (!bt || std::string(bt) != "off") {
        h.bluetooth = 1;
        h.bluetooth_scan = bt_scan;
        h.bluetooth_connect = bt_connect;
        h.bluetooth_gatt = bt_gatt;
    }
    h.outgoing_calls = start_outgoing();
    h.call_handoff = call_handoff;
    h.notifications = start_notifications();
    h.notification = notification;
    return h;
}

const van_vm_host g_host = make_host();

android::Embedder make_embedder()
{
    android::Embedder e;
    e.boot_completed = boot_completed;
    e.host = &g_host;
    // the process ends after its run (a reboot is a new process)
    e.keep_renderer = false;
    return e;
}

const android::Embedder g_embedder = make_embedder();

struct Install {
    Install()
    {
        android::set_embedder(&g_embedder);
        // the start's keyboard and outgoing calls, as van_vm_start() gives them
        android::set_keyboard(g_host.keyboard);
        android::set_outgoing_calls(g_host.outgoing_calls);
        // and its notifications, as van_vm_start() gives van_vm_host.notifications
        android::set_notifications(g_host.notifications);
    }
} g_install;

}  // namespace
