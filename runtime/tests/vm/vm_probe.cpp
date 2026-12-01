// SPDX-License-Identifier: GPL-2.0-or-later
//
// van-vm-probe: the in-process guest of van/vm.h driven line by line, for
// runtime-vm-darwin (tests/vm/vm-test.py). It creates the guest with a
// headless present sink (it keeps the last frame's surface and counts the
// frames) and answers each command on standard input with one line on
// standard output; events (state changes, the guest's clipboard, the host
// peripherals' callbacks) are lines of their own. Text travels
// hex-encoded.
//
//   van-vm-probe --kernel <package> --instance <dir> --logs <dir> --gfx <libvan_gfx> [--vcpus N] [--host]
//                [--keyboard default|host|guest] [--vibrate] [--cellular] [--option <key>=<value>]...
//
// --host gives the guest a synthetic van_vm_host (van_vm_set_host()): a
// back camera (640x480, 320x240) fed with red frames while the guest has it
// started, the acceleration (0.5, 9.5, 2.0) and the pressure 990.5 at the
// guest's periods, location (a fix of 48.8584, 2.2945 each second while
// the guest's GNSS HAL runs), the network (the Wi-Fi's access point on
// the slirp network); each callback is an event line "host <what> ...".
// --keyboard sets its keyboard (van_vm_host.keyboard; the default without
// it). --vibrate gives it a vibrate() whose every call is a line "host
// vibrate <duration_ms> <amplitude> real <the host's realtime, ms>";
// --cellular the virtual SIM (van_vm_host.cellular 1, the guest's calls
// simulated). Each --option is a line of the runtime's option file
// (van_vm_options.options), such as engine_stats=true for measurements.
//
// Commands, each after a sequence number its reply ("reply <seq> ok|err
// ...") repeats: start | info | frames | compare | readback PATH |
// tap X Y | touch ID DOWN X Y | swipe X0 Y0 X1 Y1 MS | key CODE |
// keydown CODE | keyup CODE | text HEX | paste HEX | clip HEX | footprint |
// battery PERCENT CHARGING AC | fingerprint ID | keyboard VALUE |
// incoming NUMBER | stop MS |
// pause MS | resume | gpu-pause MS | gpu-resume | gpu | cpu |
// native on|off [BUDGET_MIB] | native-status | native-generate |
// native-forget | quit
// (readback: van_vm_read_screen()'s RGBA rows into the host file PATH
// (hex), "ok readback WxH"; incoming: van_vm_modem_incoming_call();
// gpu-pause: van_vm_gpu_pause() with MS, "ok gpu-paused in N ms" or "err
// gpu-pause <code> <reason hex>"; gpu: van_vm_get_gpu_info()'s fields, its
// reason hex-encoded; footprint: the process's physical
// footprint in bytes; keyboard: van_vm_set_keyboard() with VALUE as given:
// 0 default, 1 host, 2 guest; pause: van_vm_pause() with MS, "ok paused in
// N ms" or "err pause <code> <reason hex>"; cpu: the process's CPU time,
// user and system, in ns; native: van_vm_native_configure(); native-status:
// van_vm_native_get_status()'s fields as key=value, its error hex-encoded;
// native-generate and native-forget: "ok", or "err <reason hex>"), and
// the guest's files (file_command(): paths
// and texts hex-encoded); "bg <file command>" runs one on a thread of its
// own while the next commands are answered, its reply (with its own
// sequence number) once it ended
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach/mach.h>
#endif

#include "van/vm.h"

namespace {

std::mutex g_out;

void say(const std::string& line)
{
    std::lock_guard lock(g_out);
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

std::string hex(const char* p, size_t n)
{
    static const char d[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; i++) {
        const auto b = static_cast<unsigned char>(p[i]);
        out += d[b >> 4];
        out += d[b & 15];
    }
    return out;
}

bool unhex(const std::string& h, std::string* out)
{
    if (h.size() % 2) return false;
    out->clear();
    for (size_t i = 0; i < h.size(); i += 2) {
        char* end = nullptr;
        const std::string byte = h.substr(i, 2);
        const long v = std::strtol(byte.c_str(), &end, 16);
        if (!end || *end) return false;
        out->push_back(static_cast<char>(v));
    }
    return true;
}

// The sink: the frames and the last one's surface
struct Sink {
    std::mutex mu;
    uint64_t frames = 0;
    uint64_t last_number = 0;
    uint32_t width = 0, height = 0, index = 0, count = 0;
    void* surface = nullptr;  // retained
} g_sink;

void on_state(void*, int state, int64_t detail)
{
    say("state " + std::to_string(state) + " " + std::to_string(detail));
}

void on_frame(void*, const van_vm_frame* f)
{
    std::lock_guard lock(g_sink.mu);
    g_sink.frames++;
    g_sink.last_number = f->frame_number;
    g_sink.width = f->width;
    g_sink.height = f->height;
    g_sink.index = f->surface_index;
    g_sink.count = f->surface_count;
#ifdef __APPLE__
    if (f->surface != g_sink.surface) {
        if (f->surface) CFRetain(f->surface);
        if (g_sink.surface) CFRelease(g_sink.surface);
        g_sink.surface = f->surface;
    }
#endif
}

void on_clipboard(void*, const char* utf8, size_t len) { say("clipboard " + hex(utf8, len)); }

// ---- the guest's files (van_vm_files_*): replies with hex-encoded text ----

std::string file_word(const van_vm_file& f)
{
    return std::to_string(f.type) + ":" + std::to_string(f.mode) + ":" + std::to_string(f.size) + ":" +
           std::to_string(f.mtime) + ":" + std::to_string(f.symlink) + ":" + hex(f.name ? f.name : "", f.name_len);
}

// A progress that counts its calls and cancels once `cancel_at` bytes are
// done (0: never)
struct Progress {
    uint64_t calls = 0, done = 0, total = 0;
    uint32_t phases = 0;  // bit per phase seen
    uint64_t cancel_at = 0;
};

int on_progress(void* opaque, uint32_t phase, uint64_t done, uint64_t total)
{
    auto* p = static_cast<Progress*>(opaque);
    p->calls++;
    p->done = done;
    p->total = total;
    p->phases |= 1u << (phase & 31);
    return p->cancel_at && done >= p->cancel_at ? 1 : 0;
}

std::string progress_words(const Progress& p)
{
    return "calls=" + std::to_string(p.calls) + " done=" + std::to_string(p.done) + " total=" + std::to_string(p.total) +
           " phases=" + std::to_string(p.phases);
}

// The file commands: ls HEX | stat HEX | space HEX | mkdir HEX |
// rename HEX HEX | rm HEX | push HOSTHEX GUESTHEX [CANCEL_AT] |
// pull GUESTHEX HOSTHEX [CANCEL_AT] | install HOSTHEX|- GUESTHEX|- FLAGS;
// false for another command
bool file_command(van_vm* vm, const std::string& cmd, std::istringstream& in, std::string* reply)
{
    static const char* const kNames[] = {"ls", "stat", "space", "mkdir", "rename", "rm", "push", "pull", "install"};
    if (std::find(std::begin(kNames), std::end(kNames), cmd) == std::end(kNames)) return false;
    std::string a, b, c;
    in >> a >> b >> c;
    std::string pa, pb;
    auto arg = [](const std::string& h, std::string* out) { return h == "-" ? (out->clear(), true) : unhex(h, out); };
    if (!arg(a, &pa) || (!b.empty() && !arg(b, &pb))) {
        *reply = "err hex";
        return true;
    }
    char error[1024] = {};
    auto err = [&] { return "err " + hex(error, std::strlen(error)); };
    const auto t0 = std::chrono::steady_clock::now();
    auto ms = [&] {
        return std::to_string(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    };
    if (cmd == "ls") {
        std::string words;
        auto each = [](void* opaque, const van_vm_file* f) { *static_cast<std::string*>(opaque) += " " + file_word(*f); };
        *reply = van_vm_files_list(vm, pa.c_str(), each, &words, error, sizeof(error)) == 0 ? "ok ls" + words : err();
    } else if (cmd == "stat") {
        van_vm_file f{};
        const int rc = van_vm_files_stat(vm, pa.c_str(), &f, error, sizeof(error));
        *reply = rc < 0 ? err() : "ok stat " + std::to_string(rc) + (rc ? " " + file_word(f) : "");
    } else if (cmd == "space") {
        uint64_t avail = 0, total = 0;
        *reply = van_vm_files_space(vm, pa.c_str(), &avail, &total, error, sizeof(error)) == 0
                     ? "ok space " + std::to_string(avail) + " " + std::to_string(total)
                     : err();
    } else if (cmd == "mkdir") {
        *reply = van_vm_files_mkdir(vm, pa.c_str(), error, sizeof(error)) == 0 ? "ok" : err();
    } else if (cmd == "rename") {
        *reply = van_vm_files_rename(vm, pa.c_str(), pb.c_str(), error, sizeof(error)) == 0 ? "ok" : err();
    } else if (cmd == "rm") {
        *reply = van_vm_files_remove(vm, pa.c_str(), error, sizeof(error)) == 0 ? "ok" : err();
    } else if (cmd == "push" || cmd == "pull") {
        Progress p;
        p.cancel_at = c.empty() ? 0 : std::strtoull(c.c_str(), nullptr, 10);
        const int rc = cmd == "push"
                           ? van_vm_files_push(vm, pa.c_str(), pb.c_str(), on_progress, &p, error, sizeof(error))
                           : van_vm_files_pull(vm, pa.c_str(), pb.c_str(), on_progress, &p, error, sizeof(error));
        *reply = (rc == 0 ? "ok " + cmd : err()) + " " + progress_words(p) + " ms=" + ms();
    } else {
        Progress p;
        van_vm_install_result r{};
        r.size = sizeof(r);
        const uint32_t flags = static_cast<uint32_t>(std::strtoul(c.c_str(), nullptr, 10));
        const int rc = van_vm_install_apk(vm, a == "-" ? nullptr : pa.c_str(), b == "-" ? nullptr : pb.c_str(), flags,
                                          on_progress, &p, &r);
        *reply = std::string(rc == 0 ? "ok install" : "err install") +
                 " package=" + hex(r.package, std::strlen(r.package)) + " version=" + hex(r.version, std::strlen(r.version)) +
                 " code=" + hex(r.code, std::strlen(r.code)) + " message=" + hex(r.message, std::strlen(r.message)) +
                 " dexopt=" + hex(r.dexopt, std::strlen(r.dexopt)) +
                 " " + progress_words(p) + " ms=" + ms();
    }
    return true;
}

// The last frame's surface against the renderer's readback: differing
// pixels (the frames before and after, to spot a post in between)
std::string compare(van_vm* vm)
{
#ifdef __APPLE__
    std::vector<uint8_t> screen(size_t{4096} * 4096 * 4);
    uint32_t w = 0, h = 0;
    uint64_t before = 0, after = 0;
    std::vector<uint8_t> surface;
    uint32_t sw = 0, sh = 0;
    {
        std::lock_guard lock(g_sink.mu);
        before = g_sink.last_number;
        auto* s = static_cast<IOSurfaceRef>(g_sink.surface);
        if (!s) return "err no frame";
        sw = static_cast<uint32_t>(IOSurfaceGetWidth(s));
        sh = static_cast<uint32_t>(IOSurfaceGetHeight(s));
        surface.resize(size_t{sw} * sh * 4);
        if (IOSurfaceLock(s, kIOSurfaceLockReadOnly, nullptr) != 0) return "err lock";
        const auto* base = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(s));
        const size_t stride = IOSurfaceGetBytesPerRow(s);
        for (uint32_t y = 0; y < sh; y++)
            for (uint32_t x = 0; x < sw; x++) {
                const uint8_t* p = base + y * stride + size_t{x} * 4;
                uint8_t* q = &surface[(size_t{y} * sw + x) * 4];
                q[0] = p[2];
                q[1] = p[1];
                q[2] = p[0];
                q[3] = p[3];
            }
        IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, nullptr);
    }
    if (van_vm_read_screen(vm, screen.data(), screen.size(), &w, &h) != 0) return "err read_screen";
    {
        std::lock_guard lock(g_sink.mu);
        after = g_sink.last_number;
    }
    if (w != sw || h != sh) return "err size " + std::to_string(sw) + "x" + std::to_string(sh);
    uint64_t differing = 0;
    for (size_t i = 0; i < size_t{w} * h; i++)
        if (std::memcmp(&surface[i * 4], &screen[i * 4], 4) != 0) differing++;
    return "ok compare differing=" + std::to_string(differing) + " pixels=" + std::to_string(size_t{w} * h) +
           " before=" + std::to_string(before) + " after=" + std::to_string(after);
#else
    (void)vm;
    return "err no surfaces on this host";
#endif
}

// The renderer's readback of the last frame (RGBA, rows top down) into a
// host file
std::string readback(van_vm* vm, const std::string& path)
{
    std::vector<uint8_t> screen(size_t{4096} * 4096 * 4);
    uint32_t w = 0, h = 0;
    if (van_vm_read_screen(vm, screen.data(), screen.size(), &w, &h) != 0) return "err read_screen";
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return "err open";
    const size_t n = size_t{w} * h * 4;
    const bool ok = std::fwrite(screen.data(), 1, n, f) == n;
    if (std::fclose(f) != 0 || !ok) return "err write";
    return "ok readback " + std::to_string(w) + "x" + std::to_string(h);
}

// The process's physical footprint (what the system's memory limits
// count): Darwin's task_vm_info; the resident set elsewhere
uint64_t footprint()
{
#ifdef __APPLE__
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return 0;
    return info.phys_footprint;
#else
    long pages = 0, resident = 0;
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
        if (std::fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
        std::fclose(f);
    }
    return static_cast<uint64_t>(resident) * static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
#endif
}

int touch(van_vm* vm, uint32_t id, bool down, float x, float y)
{
    const van_vm_touch_point p{id, down ? 1 : 0, x, y, 0};
    return van_vm_touch(vm, &p, 1);
}

// ---- the synthetic host (--host) ----

struct Host {
    std::mutex mu;
    uint32_t sensor_ms[VAN_VM_SENSOR_COUNT] = {};  // 0: off
    bool location = false;
    bool camera = false;
    uint32_t width = 0, height = 0;
    van_vm* vm = nullptr;
    std::atomic<bool> quit{false};
} g_host;

void host_sensor(void*, int32_t sensor, int32_t on, uint32_t period_ms)
{
    if (sensor < 0 || sensor >= VAN_VM_SENSOR_COUNT) return;
    {
        std::lock_guard lock(g_host.mu);
        g_host.sensor_ms[sensor] = on ? std::max<uint32_t>(period_ms, 10) : 0;
    }
    say("host sensor " + std::to_string(sensor) + " " + std::to_string(on) + " " + std::to_string(period_ms));
}

void host_location(void*, int32_t on)
{
    {
        std::lock_guard lock(g_host.mu);
        g_host.location = on != 0;
    }
    say("host location " + std::to_string(on));
}

int32_t host_camera_start(void*, uint32_t index, uint32_t w, uint32_t h)
{
    {
        std::lock_guard lock(g_host.mu);
        g_host.camera = true;
        g_host.width = w;
        g_host.height = h;
    }
    say("host camera " + std::to_string(index) + " start " + std::to_string(w) + "x" + std::to_string(h));
    return 0;
}

void host_camera_stop(void*, uint32_t index)
{
    {
        std::lock_guard lock(g_host.mu);
        g_host.camera = false;
    }
    say("host camera " + std::to_string(index) + " stop");
}

void host_audio(void*, int32_t dir, int32_t on, uint32_t rate, uint32_t channels)
{
    say("host audio " + std::to_string(dir) + " " + std::to_string(on) + " " + std::to_string(rate) + " " +
        std::to_string(channels));
}

// --vibrate: each call with the host's realtime (the guest's log times are
// its own realtime)
void host_vibrate(void*, uint32_t duration_ms, uint32_t amplitude)
{
    const auto real = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    say("host vibrate " + std::to_string(duration_ms) + " " + std::to_string(amplitude) + " real " +
        std::to_string(real));
}

van_vm_host make_host(uint32_t keyboard, bool vibrate, bool cellular)
{
    van_vm_host h{};
    h.size = sizeof(h);
    h.version = VAN_VM_HOST_VERSION;
    h.sensors = 1u << VAN_VM_SENSOR_ACCELERATION | 1u << VAN_VM_SENSOR_PRESSURE;
    h.sensor_enable = host_sensor;
    h.location = 1;
    h.location_enable = host_location;
    h.camera_count = 1;
    h.cameras[0].facing = 0;
    h.cameras[0].orientation_deg = 90;
    h.cameras[0].sizes[0] = {640, 480};
    h.cameras[0].sizes[1] = {320, 240};
    h.camera_start = host_camera_start;
    h.camera_stop = host_camera_stop;
    h.audio = 3;
    h.audio_stream = host_audio;
    h.network = 1;
    h.keyboard = keyboard;
    if (vibrate) h.vibrate = host_vibrate;
    h.cellular = cellular ? 1 : 0;
    h.outgoing_calls = VAN_VM_OUTGOING_SIMULATED;
    return h;
}

// The pushes: sensors at their periods, red frames at 30 a second, a fix
// each second (dropped without a run)
void feed()
{
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    clock::time_point next[VAN_VM_SENSOR_COUNT] = {}, next_frame = t0, next_fix = t0;
    std::vector<uint8_t> frame;
    while (!g_host.quit.load()) {
        const auto now = clock::now();
        uint32_t ms[VAN_VM_SENSOR_COUNT];
        bool location, camera;
        uint32_t w, h;
        {
            std::lock_guard lock(g_host.mu);
            std::copy(std::begin(g_host.sensor_ms), std::end(g_host.sensor_ms), ms);
            location = g_host.location;
            camera = g_host.camera;
            w = g_host.width;
            h = g_host.height;
        }
        for (int s : {VAN_VM_SENSOR_ACCELERATION, VAN_VM_SENSOR_PRESSURE}) {
            if (!ms[s] || now < next[s]) continue;
            const float accel[3] = {0.5f, 9.5f, 2.0f}, pressure[1] = {990.5f};
            van_vm_sensor_event(g_host.vm, s, s == VAN_VM_SENSOR_PRESSURE ? pressure : accel,
                                s == VAN_VM_SENSOR_PRESSURE ? 1 : 3);
            next[s] = now + std::chrono::milliseconds(ms[s]);
        }
        if (camera && now >= next_frame) {
            frame.resize(size_t{w} * h * 3 / 2);
            std::memset(frame.data(), 76, size_t{w} * h);  // JFIF red: Y 76, Cb 85, Cr 255
            for (size_t i = size_t{w} * h; i + 1 < frame.size(); i += 2) {
                frame[i] = 255;     // V
                frame[i + 1] = 85;  // U
            }
            van_vm_camera_frame(g_host.vm, 0, frame.data(), frame.size(), w, h,
                                std::chrono::duration_cast<std::chrono::nanoseconds>(now - t0).count());
            next_frame = now + std::chrono::milliseconds(33);
        }
        if (location && now >= next_fix) {
            const van_vm_location fix{48.8584, 2.2945, 35.0, 0, 0, 5.0};
            van_vm_location_update(g_host.vm, &fix);
            next_fix = now + std::chrono::seconds(1);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

}  // namespace

int main(int argc, char** argv)
{
    std::string kernel, instance, logs, gfx;
    std::vector<std::string> options;
    uint64_t vcpus = 0;
    bool with_host = false, vibrate = false, cellular = false;
    uint32_t keyboard = VAN_VM_KEYBOARD_DEFAULT;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--host" || a == "--vibrate" || a == "--cellular") {
            (a == "--host" ? with_host : a == "--vibrate" ? vibrate : cellular) = true;
            continue;
        }
        if (i + 1 >= argc) break;
        if (a == "--kernel") kernel = argv[++i];
        else if (a == "--instance") instance = argv[++i];
        else if (a == "--logs") logs = argv[++i];
        else if (a == "--gfx") gfx = argv[++i];
        else if (a == "--vcpus") vcpus = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--option") options.emplace_back(argv[++i]);
        else if (a == "--keyboard") {
            const std::string k = argv[++i];
            keyboard = k == "guest" ? VAN_VM_KEYBOARD_GUEST : k == "host" ? VAN_VM_KEYBOARD_HOST : VAN_VM_KEYBOARD_DEFAULT;
        }
    }
    if (kernel.empty() || instance.empty() || logs.empty()) {
        std::fprintf(stderr, "usage: van-vm-probe --kernel <package> --instance <dir> --logs <dir> [--gfx <lib>] "
                     "[--vcpus N] [--host] [--keyboard default|host|guest] [--vibrate] [--cellular] "
                     "[--option <key>=<value>]...\n");
        return 2;
    }
    van_vm_options o{};
    o.size = sizeof(o);
    o.kernel = kernel.c_str();
    o.instance = instance.c_str();
    o.logs = logs.c_str();
    o.gfx = gfx.empty() ? nullptr : gfx.c_str();
    o.working_set = "none";
    o.vcpus = vcpus;  // 0: the default
    std::vector<const char*> option_lines;
    for (const std::string& line : options) option_lines.push_back(line.c_str());
    option_lines.push_back(nullptr);
    o.options = options.empty() ? nullptr : option_lines.data();
    van_vm_callbacks cb{};
    cb.size = sizeof(cb);
    cb.state = on_state;
    cb.frame = on_frame;
    cb.clipboard = on_clipboard;
    van_vm* vm = nullptr;
    char error[512] = {};
    if (van_vm_create(&o, &cb, &vm, error, sizeof(error)) != 0) {
        std::fprintf(stderr, "van-vm-probe: %s\n", error);
        return 1;
    }
    std::thread feeder;
    if (with_host) {
        const van_vm_host h = make_host(keyboard, vibrate, cellular);
        if (van_vm_set_host(vm, &h, error, sizeof(error)) != 0) {
            std::fprintf(stderr, "van-vm-probe: van_vm_set_host: %s\n", error);
            van_vm_destroy(vm);
            return 1;
        }
        g_host.vm = vm;
        feeder = std::thread(feed);
    }
    say("ready");
    // the file commands of "bg", joined before the guest goes (a stop
    // ends them)
    std::vector<std::thread> background;
    for (std::string line; std::getline(std::cin, line);) {
        std::istringstream in(line);
        std::string seq, cmd;
        in >> seq >> cmd;
        // every reply names the command's sequence number
        auto say = [&seq](const std::string& text) { ::say("reply " + seq + " " + text); };
        if (cmd == "start") {
            say(van_vm_start(vm, error, sizeof(error)) == 0 ? "ok" : std::string("err ") + error);
        } else if (cmd == "info") {
            van_vm_info info{};
            info.size = sizeof(info);
            van_vm_get_info(vm, &info);
            say("ok info state=" + std::to_string(info.state) + " boots=" + std::to_string(info.boots) +
                " adb=" + std::to_string(info.adb_port) + " frames=" + std::to_string(info.frames) +
                " display=" + std::to_string(info.display_width) + "x" + std::to_string(info.display_height) +
                " exit=" + std::to_string(info.exit_status) + " vcpus=" + std::to_string(info.vcpus) +
                " started=" + std::to_string(info.vcpus_started) + " paused=" + std::to_string(info.paused) +
                " pauses=" + std::to_string(info.pauses) + " paused_ms=" + std::to_string(info.paused_ms) +
                " engine_runs=" + std::to_string(info.engine_runs) +
                " loop_runs=" + std::to_string(info.loop_runs) +
                " renderer=" + hex(info.renderer, std::strlen(info.renderer)) +
                " error=" + hex(info.error, std::strlen(info.error)));
        } else if (cmd == "frames") {
            std::string s;
            {
                std::lock_guard lock(g_sink.mu);
                s = "ok frames " + std::to_string(g_sink.frames) + " " + std::to_string(g_sink.last_number) + " " +
                    std::to_string(g_sink.width) + "x" + std::to_string(g_sink.height) + " " +
                    std::to_string(g_sink.index) + "/" + std::to_string(g_sink.count);
            }
            say(s);
        } else if (cmd == "compare") {
            say(compare(vm));
        } else if (cmd == "readback") {
            std::string h, path;
            in >> h;
            say(unhex(h, &path) ? readback(vm, path) : "err path");
        } else if (cmd == "tap") {
            float x = 0, y = 0;
            in >> x >> y;
            int rc = touch(vm, 0, true, x, y);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            rc |= touch(vm, 0, false, x, y);
            say(rc ? "err tap" : "ok");
        } else if (cmd == "touch") {
            uint32_t id = 0;
            int down = 0;
            float x = 0, y = 0;
            in >> id >> down >> x >> y;
            say(touch(vm, id, down != 0, x, y) ? "err touch" : "ok");
        } else if (cmd == "swipe") {
            float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
            int ms = 300;
            in >> x0 >> y0 >> x1 >> y1 >> ms;
            const int steps = std::max(2, ms / 16);
            int rc = touch(vm, 0, true, x0, y0);
            for (int i = 1; i <= steps; i++) {
                std::this_thread::sleep_for(std::chrono::milliseconds(ms / steps));
                const float t = static_cast<float>(i) / steps;
                rc |= touch(vm, 0, true, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t);
            }
            rc |= touch(vm, 0, false, x1, y1);
            say(rc ? "err swipe" : "ok");
        } else if (cmd == "key" || cmd == "keydown" || cmd == "keyup") {
            uint32_t code = 0;
            in >> code;
            int rc = 0;
            if (cmd != "keyup") rc |= van_vm_key(vm, code, 1);
            if (cmd == "key") std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (cmd != "keydown") rc |= van_vm_key(vm, code, 0);
            say(rc ? "err key" : "ok");
        } else if (cmd == "text" || cmd == "paste" || cmd == "clip") {
            std::string h, text;
            in >> h;
            if (!unhex(h, &text)) {
                say("err hex");
                continue;
            }
            const int rc = cmd == "text"    ? van_vm_text(vm, text.data(), text.size(), 10000)
                           : cmd == "paste" ? van_vm_paste(vm, text.data(), text.size(), 10000)
                                            : van_vm_clipboard_set(vm, text.data(), text.size());
            say(rc ? "err " + cmd : "ok");
        } else if (cmd == "footprint") {
            say("ok footprint " + std::to_string(footprint()));
        } else if (cmd == "battery") {
            van_vm_battery b{};
            b.size = sizeof(b);
            in >> b.percent >> b.charging >> b.ac;
            say(van_vm_battery_set(vm, &b) ? "err battery" : "ok");
        } else if (cmd == "fingerprint") {
            int32_t id = 0;
            in >> id;
            say(van_vm_fingerprint_touch(vm, id) ? "err fingerprint" : "ok");
        } else if (cmd == "incoming") {
            std::string number;
            in >> number;
            say(van_vm_modem_incoming_call(vm, number.c_str()) ? "err incoming" : "ok");
        } else if (cmd == "keyboard") {
            uint32_t k = 0;
            in >> k;
            say(van_vm_set_keyboard(vm, k) ? "err keyboard" : "ok");
        } else if (cmd == "stop") {
            uint32_t ms = 30000;
            in >> ms;
            const auto t0 = std::chrono::steady_clock::now();
            const int rc = van_vm_stop(vm, ms);
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
            say(rc ? "err stop" : "ok stopped in " + std::to_string(took.count()) + " ms");
        } else if (cmd == "pause" || cmd == "resume") {
            uint32_t ms = 5000;
            in >> ms;
            const auto t0 = std::chrono::steady_clock::now();
            const int rc = cmd == "pause" ? van_vm_pause(vm, ms, error, sizeof(error)) : van_vm_resume(vm);
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
            if (rc)
                say("err " + cmd + " " + std::to_string(rc) + " " + hex(error, std::strlen(error)));
            else
                say("ok " + std::string(cmd == "pause" ? "paused" : "resumed") + " in " + std::to_string(took.count()) +
                    " ms");
        } else if (cmd == "gpu-pause" || cmd == "gpu-resume") {
            uint32_t ms = 1000;
            in >> ms;
            const auto t0 = std::chrono::steady_clock::now();
            error[0] = 0;
            const int rc = cmd == "gpu-pause" ? van_vm_gpu_pause(vm, ms, error, sizeof(error)) : van_vm_gpu_resume(vm);
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
            if (rc)
                say("err " + cmd + " " + std::to_string(rc) + " " + hex(error, std::strlen(error)));
            else
                say("ok " + std::string(cmd == "gpu-pause" ? "gpu-paused" : "gpu-resumed") + " in " +
                    std::to_string(took.count()) + " ms");
        } else if (cmd == "gpu") {
            van_vm_gpu_info g{};
            g.size = sizeof(g);
            van_vm_get_gpu_info(vm, &g);
            say("ok gpu paused=" + std::to_string(g.paused) + " lost=" + std::to_string(g.lost) +
                " pauses=" + std::to_string(g.pauses) + " close_ms=" + std::to_string(g.close_ms) +
                " refused=" + std::to_string(g.refused) + " probe=" + std::to_string(g.probe) +
                " reason=" + hex(g.reason, std::strlen(g.reason)));
        } else if (cmd == "cpu") {
            rusage ru{};
            getrusage(RUSAGE_SELF, &ru);
            const uint64_t ns = (static_cast<uint64_t>(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000000ull +
                                 static_cast<uint64_t>(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec)) *
                                1000ull;
            say("ok cpu " + std::to_string(ns));
        } else if (cmd == "native") {
            std::string onoff;
            uint64_t budget_mib = 0;
            in >> onoff >> budget_mib;
            van_vm_native_config c{};
            c.size = sizeof(c);
            c.enabled = onoff == "on" ? 1 : 0;
            c.budget = budget_mib << 20;
            say(van_vm_native_configure(vm, &c) == 0 ? "ok" : "err native");
        } else if (cmd == "native-status") {
            van_vm_native_status st{};
            st.size = sizeof(st);
            if (van_vm_native_get_status(vm, &st) != 0) {
                say("err native-status");
            } else {
                say("ok enabled=" + std::to_string(st.enabled) + " activity=" + std::to_string(st.activity) +
                    " problem=" + std::to_string(st.problem) + " packs=" + std::to_string(st.packs) +
                    " loaded=" + std::to_string(st.packs_loaded) + " units=" + std::to_string(st.units) +
                    " bytes=" + std::to_string(st.bytes) + " budget=" + std::to_string(st.budget) +
                    " last=" + std::to_string(st.last_generation) + " expiry=" + std::to_string(st.identity_expiry) +
                    " samples=" + std::to_string(st.samples) + " covered=" + std::to_string(st.samples_covered) +
                    " hot=" + std::to_string(st.hot_pages) + " entries=" + std::to_string(st.region_entries) +
                    " sampling_ns=" + std::to_string(st.sampling_ns) + " pipeline_ns=" + std::to_string(st.pipeline_ns) +
                    " error=" + hex(st.error, std::strlen(st.error)));
            }
        } else if (cmd == "native-generate" || cmd == "native-forget") {
            const int rc = cmd == "native-generate" ? van_vm_native_generate(vm, error, sizeof(error))
                                                    : van_vm_native_forget(vm, error, sizeof(error));
            say(rc == 0 ? std::string("ok") : "err " + hex(error, std::strlen(error)));
        } else if (cmd == "quit") {
            say("ok");
            break;
        } else if (cmd == "bg") {
            std::string sub, rest;
            in >> sub;
            std::getline(in, rest);
            background.emplace_back([vm, seq, sub, rest] {
                std::istringstream args(rest);
                std::string reply;
                if (!file_command(vm, sub, args, &reply)) reply = "err unknown command " + sub;
                ::say("reply " + seq + " " + reply);
            });
        } else if (std::string reply; file_command(vm, cmd, in, &reply)) {
            say(reply);
        } else {
            say("err unknown command " + cmd);
        }
    }
    if (!background.empty()) {
        van_vm_stop(vm, 30000);
        for (std::thread& t : background) t.join();
    }
    van_vm_destroy(vm);
    g_host.quit.store(true);
    if (feeder.joinable()) feeder.join();
    say("bye");
    return 0;
}
