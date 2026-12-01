// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-vm-host: the in-process guest's host peripherals (src/vm_host.h)
// without a guest. van_vm_host copied by its size (a larger struct's
// extra bytes not read; a version 1 caller's struct, which ends before
// vibrate, gives vibrate as 0, a version 2 caller's fingerprint_request,
// a caller's of the version before the keyboard's (kHostKeyboardVersion),
// which ends before keyboard, VAN_VM_KEYBOARD_DEFAULT, of the version
// before the cellular's no virtual SIM, of the version before the calls'
// simulated calls without a hand-off, and of the version before the
// notifications' VAN_VM_NOTIFICATIONS_DEFAULT without a callback), refused
// for a version outside 1 to this runtime's, a size below its version's, a
// sensor the guest's HAL lacks and each bad value (a keyboard past the
// guest's, a cellular past 1, an outgoing_calls past 1 or of the host
// without call_handoff, notifications past ON or ON without the callback
// among them); the host sensor of each guest sensor (the
// uncalibrated twins' calibrated one); a camera's listed sizes; the
// battery as the board shows it; the checks of a fix and a sensor event;
// a camera's latest frame (only the started size, nothing before the
// first frame, nothing after a stop, new frames counted once), also from
// threads that push and read at once; the guest's rumbles as the host's
// vibrate() calls (Android's 0..255 amplitude back exactly, until
// stopped, a stop only of the effect that plays and before its end, the
// run's end), the rumbles of Android's EventHub for Telecom's repeating
// ring and what comes after its stop (the hold: the play at the stop
// stopped, the loop's plays and stops none until the release, then the
// next vibration again; a hold in the ring's off step, of an effect
// played until stopped, the erase of a file's close, an effect uploaded
// again while it plays; the hold's ring shapes: the ring's plays before the
// latest since its start, a vibration of another shape that came before
// the hold, which makes none, and in it, which ends it, a ring stopped at
// its first play, none in the window); version 5's Bluetooth LE (0 for a version 4 caller, 1 only
// with its callbacks) and its pushes as the controller's values (an
// advertisement, a GATT database, a reason; each bad value refused).
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "vm_host.h"

using namespace van::runtime::vm;
namespace gf = van::devices::goldfish;

namespace {

van_vm_host one_camera_host()
{
    van_vm_host h{};
    h.size = sizeof(h);
    h.version = VAN_VM_HOST_VERSION;
    h.sensors = 1u << VAN_VM_SENSOR_ACCELERATION | 1u << VAN_VM_SENSOR_PRESSURE;
    h.location = 1;
    h.camera_count = 1;
    h.cameras[0].facing = 0;
    h.cameras[0].orientation_deg = 90;
    h.cameras[0].sizes[0] = {640, 480};
    h.cameras[0].sizes[1] = {1280, 720};
    return h;
}

bool refused(van_vm_host h, const char* why_part)
{
    van_vm_host out{};
    std::string why;
    if (copy_host(h, &out, &why)) return false;
    if (why.find(why_part) == std::string::npos) {
        std::fprintf(stderr, "reason '%s' lacks '%s'\n", why.c_str(), why_part);
        return false;
    }
    return true;
}

}  // namespace

TEST(host_copied_by_size)
{
    van_vm_host out{};
    std::string why;
    const van_vm_host h = one_camera_host();
    REQUIRE(copy_host(h, &out, &why));
    CHECK(std::memcmp(&out, &h, sizeof(h)) == 0);

    // a later caller's struct: larger, its extra bytes not read
    struct Later {
        van_vm_host v1;
        uint64_t appended;
    } later{};
    later.v1 = h;
    later.v1.size = sizeof(later);
    later.appended = ~uint64_t{0};
    REQUIRE(copy_host(later.v1, &out, &why));
    CHECK_EQ(out.size, uint64_t{sizeof(van_vm_host)});
    CHECK_EQ(out.camera_count, 1u);
    CHECK_EQ(out.cameras[0].sizes[1].width, 1280u);

    // smaller than version 1's; a version this runtime does not take
    van_vm_host small = h;
    small.version = 1;
    small.size = kHostSizeV1 - 8;
    CHECK(refused(small, "smaller than version 1"));
    van_vm_host other = h;
    other.version = VAN_VM_HOST_VERSION + 1;
    CHECK(refused(other, "this runtime takes 1.."));
    other.version = 0;
    CHECK(refused(other, "version 0"));
    // every version up to this runtime's, each at its own size
    for (uint32_t v = 1; v <= VAN_VM_HOST_VERSION; v++) {
        van_vm_host at = h;
        at.version = v;
        at.size = kHostSizes[v];
        CHECK(copy_host(at, &out, &why));
    }
    // version 1's struct ends before vibrate: the bytes after it are not
    // read, vibrate is 0; version 2's before fingerprint_request; version 3's
    // before keyboard (below)
    static_assert(kHostSizeV1 == offsetof(van_vm_host, audio_stream) + sizeof(void*));
    van_vm_host v1 = h;
    v1.version = 1;
    v1.size = kHostSizeV1;
    v1.vibrate = [](void*, uint32_t, uint32_t) {};
    REQUIRE(copy_host(v1, &out, &why));
    CHECK(out.vibrate == nullptr);
    CHECK_EQ(out.camera_count, 1u);
    van_vm_host v2 = v1;
    v2.version = 2;
    CHECK(refused(v2, "smaller than version 2"));
    v2.size = kHostSizeV2;
    v2.fingerprint_request = [](void*, int32_t) {};
    REQUIRE(copy_host(v2, &out, &why));
    CHECK(out.vibrate == v1.vibrate);
    CHECK(out.fingerprint_request == nullptr);
    static_assert(kHostSizeV2 == offsetof(van_vm_host, vibrate) + sizeof(void*));
    van_vm_host v3 = v2;
    v3.version = 3;
    CHECK(refused(v3, "smaller than version 3"));
    v3.size = kHostSizeV3;
    REQUIRE(copy_host(v3, &out, &why));
    CHECK(out.vibrate == v1.vibrate && out.fingerprint_request == v2.fingerprint_request);
    static_assert(kHostSizeV3 == offsetof(van_vm_host, fingerprint_request) + sizeof(void*));
    // the struct of the version before the keyboard's ends before keyboard:
    // the bytes after it are not read, the keyboard is the default (never
    // chosen); the keyboard's version needs its whole struct
    constexpr uint32_t kb = kHostKeyboardVersion;
    van_vm_host before = v3;
    before.version = kb - 1;
    before.size = kHostSizes[kb - 1];
    before.keyboard = VAN_VM_KEYBOARD_GUEST;
    REQUIRE(copy_host(before, &out, &why));
    CHECK_EQ(out.keyboard, uint32_t{VAN_VM_KEYBOARD_DEFAULT});
    CHECK(out.vibrate == v1.vibrate && out.fingerprint_request == v2.fingerprint_request);
    van_vm_host with = before;
    with.version = kb;
    CHECK(refused(with, ("smaller than version " + std::to_string(kb) + "'s").c_str()));
    with.size = kHostSizes[kb];
    for (const uint32_t k : {VAN_VM_KEYBOARD_DEFAULT, VAN_VM_KEYBOARD_HOST, VAN_VM_KEYBOARD_GUEST}) {
        with.keyboard = k;
        REQUIRE(copy_host(with, &out, &why));
        CHECK_EQ(out.keyboard, k);
    }
    CHECK(out.fingerprint_request == v2.fingerprint_request);
    with.keyboard = 3;
    CHECK(refused(with, "keyboard is"));
    with.keyboard = UINT32_MAX;
    CHECK(refused(with, "keyboard is"));
    // the struct of the version before the cellular's (the bluetooth's)
    // ends before cellular: no virtual SIM; the cellular's version needs
    // its whole struct; cellular is 0 or 1
    constexpr uint32_t cv = kHostCellularVersion;
    static_assert(kHostSizes[cv - 1] == offsetof(van_vm_host, bluetooth_gatt) + sizeof(void*));
    van_vm_host no_sim = h;
    no_sim.version = cv - 1;
    no_sim.size = kHostSizes[cv - 1];
    no_sim.cellular = 1;
    REQUIRE(copy_host(no_sim, &out, &why));
    CHECK_EQ(out.cellular, 0u);
    CHECK_EQ(out.camera_count, 1u);
    van_vm_host sim = no_sim;
    sim.version = cv;
    CHECK(refused(sim, ("smaller than version " + std::to_string(cv) + "'s").c_str()));
    sim.size = kHostSizes[cv];
    REQUIRE(copy_host(sim, &out, &why));
    CHECK_EQ(out.cellular, 1u);
    sim.cellular = 0;
    REQUIRE(copy_host(sim, &out, &why));
    CHECK_EQ(out.cellular, 0u);
    sim.cellular = 2;
    CHECK(refused(sim, "cellular is"));
    // the struct of the version before the calls' ends before
    // outgoing_calls: simulated calls, no hand-off; the calls' version
    // needs its whole struct; outgoing_calls is 0 or 1, 1 only with
    // call_handoff
    constexpr uint32_t kv = kHostCallsVersion;
    van_vm_host pre_calls = h;
    pre_calls.version = kv - 1;
    pre_calls.size = kHostSizes[kv - 1];
    pre_calls.outgoing_calls = VAN_VM_OUTGOING_HOST;
    pre_calls.call_handoff = [](void*, int32_t, uint32_t, const char*, int32_t) {};
    REQUIRE(copy_host(pre_calls, &out, &why));
    CHECK_EQ(out.outgoing_calls, 0u);
    CHECK(out.call_handoff == nullptr);
    van_vm_host calls = pre_calls;
    calls.version = kv;
    CHECK(refused(calls, ("smaller than version " + std::to_string(kv) + "'s").c_str()));
    calls.size = kHostSizes[kv];
    REQUIRE(copy_host(calls, &out, &why));
    CHECK_EQ(out.outgoing_calls, uint32_t{VAN_VM_OUTGOING_HOST});
    CHECK(out.call_handoff == calls.call_handoff);
    calls.outgoing_calls = 2;
    CHECK(refused(calls, "outgoing_calls is"));
    calls.outgoing_calls = VAN_VM_OUTGOING_HOST;
    calls.call_handoff = nullptr;
    CHECK(refused(calls, "needs call_handoff"));
    calls.outgoing_calls = VAN_VM_OUTGOING_SIMULATED;
    REQUIRE(copy_host(calls, &out, &why));
    CHECK(out.call_handoff == nullptr);
    // the struct of the version before the notifications' (the calls')
    // ends before notifications: the default without a callback, the
    // calls' fields read; the notifications' version needs its whole
    // struct; notifications is DEFAULT, OFF or ON, ON only with
    // notification
    constexpr uint32_t nv = kHostNotificationsVersion;
    static_assert(kHostSizes[nv - 1] == offsetof(van_vm_host, call_handoff) + sizeof(void*));
    van_vm_host pre = calls;
    pre.keyboard = VAN_VM_KEYBOARD_HOST;
    pre.outgoing_calls = VAN_VM_OUTGOING_HOST;
    pre.call_handoff = [](void*, int32_t, uint32_t, const char*, int32_t) {};
    pre.version = nv - 1;
    pre.size = kHostSizes[nv - 1];
    pre.notifications = VAN_VM_NOTIFICATIONS_ON;
    pre.notification = [](void*, const van_vm_notification*) {};
    REQUIRE(copy_host(pre, &out, &why));
    CHECK_EQ(out.notifications, uint32_t{VAN_VM_NOTIFICATIONS_DEFAULT});
    CHECK(out.notification == nullptr);
    CHECK_EQ(out.keyboard, uint32_t{VAN_VM_KEYBOARD_HOST});
    CHECK_EQ(out.outgoing_calls, uint32_t{VAN_VM_OUTGOING_HOST});
    CHECK(out.call_handoff == pre.call_handoff);
    van_vm_host n8 = pre;
    n8.version = nv;
    CHECK(refused(n8, ("smaller than version " + std::to_string(nv) + "'s").c_str()));
    n8.size = kHostSizes[nv];
    for (const uint32_t m : {VAN_VM_NOTIFICATIONS_DEFAULT, VAN_VM_NOTIFICATIONS_OFF, VAN_VM_NOTIFICATIONS_ON}) {
        n8.notifications = m;
        REQUIRE(copy_host(n8, &out, &why));
        CHECK_EQ(out.notifications, m);
        CHECK(out.notification == n8.notification);
    }
    n8.notifications = 3;
    CHECK(refused(n8, "notifications is"));
    // on needs the callback; off and the default do not
    n8.notifications = VAN_VM_NOTIFICATIONS_ON;
    n8.notification = nullptr;
    CHECK(refused(n8, "without notification"));
    n8.notifications = VAN_VM_NOTIFICATIONS_OFF;
    CHECK(copy_host(n8, &out, &why));
}

TEST(native_identity_of_version_9)
{
    // version 8's struct ends before native_certificate: a caller of it has
    // no identity (packs ad hoc); version 9 takes both callbacks or neither
    static_assert(kHostSizes[kHostNativeVersion - 1] == offsetof(van_vm_host, notification) + sizeof(void*));
    van_vm_host h = one_camera_host();
    h.native_certificate = [](void*, uint8_t*, size_t*) -> int32_t { return -1; };
    h.native_sign = [](void*, const uint8_t*, size_t, const uint8_t*, uint8_t*, size_t*) -> int32_t { return -1; };
    van_vm_host out{};
    std::string why;
    van_vm_host v8 = h;
    v8.version = kHostNativeVersion - 1;
    v8.size = kHostSizes[kHostNativeVersion - 1];
    REQUIRE(copy_host(v8, &out, &why));
    CHECK(out.native_certificate == nullptr && out.native_sign == nullptr);
    REQUIRE(copy_host(h, &out, &why));
    CHECK(out.native_certificate == h.native_certificate && out.native_sign == h.native_sign);
    van_vm_host one = h;
    one.native_sign = nullptr;
    CHECK(refused(one, "both or neither"));
    one = h;
    one.native_certificate = nullptr;
    CHECK(refused(one, "both or neither"));
    one.native_sign = nullptr;
    CHECK(copy_host(one, &out, &why));
}

TEST(vibrator_calls)
{
    using van::devices::virtio::InputRumble;
    Vibrator v;
    auto call = [](uint32_t d, uint32_t a) { return std::optional<Vibrator::Call>(Vibrator::Call{d, a}); };
    auto same = [](const std::optional<Vibrator::Call>& a, const std::optional<Vibrator::Call>& b) {
        return a.has_value() == b.has_value() && (!a || (a->duration_ms == b->duration_ms && a->amplitude == b->amplitude));
    };
    // Android's amplitude a as EventHub sends it (a << 8) and as a full
    // scale a * 0xffff / 0xff, on either channel: back exactly, the larger
    // channel's
    for (uint32_t a = 1; a <= 255; a++) {
        for (const auto m : {static_cast<uint16_t>(a << 8), static_cast<uint16_t>(a * 0xffff / 0xff)}) {
            Vibrator w;
            CHECK(same(w.rumble(InputRumble{true, 0, 300, m, 0}, 0), call(300, a)));
            CHECK(same(w.rumble(InputRumble{true, 0, 300, 0, m}, 0), call(300, a)));
        }
    }
    CHECK(same(v.rumble(InputRumble{true, 0, 300, 0x0101, 0xffff}, 1000), call(300, 255)));
    // a stop of another effect: nothing; of this one before its end: the stop
    CHECK(same(v.rumble(InputRumble{false, 1, 0, 0, 0}, 1100), std::nullopt));
    CHECK(same(v.rumble(InputRumble{false, 0, 0, 0, 0}, 1100), call(0, 0)));
    CHECK(same(v.rumble(InputRumble{false, 0, 0, 0, 0}, 1110), std::nullopt));  // stopped already
    // a stop after its end (Android's own stop at the duration): nothing
    CHECK(same(v.rumble(InputRumble{true, 2, 50, 0x8000, 0}, 2000), call(50, 128)));
    CHECK(same(v.rumble(InputRumble{true, 2, 50, 0x80ff, 0}, 2060), call(50, 128)));
    CHECK(same(v.rumble(InputRumble{false, 2, 0, 0, 0}, 2150), std::nullopt));
    // the smallest magnitude still vibrates; a silent play stops what plays
    CHECK(same(v.rumble(InputRumble{true, 2, 100, 1, 0}, 3000), call(100, 1)));
    CHECK(same(v.rumble(InputRumble{true, 2, 100, 0, 0}, 3010), call(0, 0)));
    CHECK(same(v.rumble(InputRumble{true, 2, 100, 0, 0}, 3020), std::nullopt));
    // until stopped; a new play replaces it; the run's end stops it once
    CHECK(same(v.rumble(InputRumble{true, 4, -1, 0xffff, 0}, 4000), call(UINT32_MAX, 255)));
    CHECK(same(v.off(1u << 30), call(0, 0)));
    CHECK(same(v.off(1u << 30), std::nullopt));
    CHECK(same(v.rumble(InputRumble{true, 4, 200, 0xffff, 0}, 5000), call(200, 255)));
    CHECK(same(v.off(5199), call(0, 0)));
    CHECK(same(v.rumble(InputRumble{true, 4, 200, 0xffff, 0}, 6000), call(200, 255)));
    CHECK(same(v.off(6200), std::nullopt));  // at its end
}

// The rumbles our kernel's virtio_input sends for Android's EventHub
// (devices' InputRumble): EventHub uploads one FF_RUMBLE effect per device
// (id 0 here) again with each step's length and magnitudes (amplitude a as
// a << 8 on both channels) and plays it; an off step, a cancel and the
// file's close (an erase) are the effect's stop
TEST(vibrator_ring_and_its_hold)
{
    using van::devices::virtio::InputRumble;
    auto call = [](uint32_t d, uint32_t a) { return std::optional<Vibrator::Call>(Vibrator::Call{d, a}); };
    auto same = [](const std::optional<Vibrator::Call>& a, const std::optional<Vibrator::Call>& b) {
        return a.has_value() == b.has_value() && (!a || (a->duration_ms == b->duration_ms && a->amplitude == b->amplitude));
    };
    const InputRumble on{true, 0, 1000, 0xff00, 0xff00};  // the ring's on step: 1000 ms at 255
    const InputRumble stop{false, 0, 0, 0, 0};
    Vibrator v;
    // Telecom's ring [0 ms off, 1000 ms at 255, 1000 ms off] repeating from
    // the second step: InputReader's 0 ms step writes no stop (nothing
    // plays), then a play every 2 s and the off step's stop at its end,
    // which a host whose play ends by itself gets no call for: 1 s on,
    // 1 s off on the host
    for (uint64_t t = 10000; t < 20000; t += 2000) {
        CHECK(same(v.rumble(on, t), call(1000, 255)));
        CHECK(same(v.rumble(stop, t + 1000), std::nullopt));
    }
    // ... a stop that arrives a moment early (the guest's timer, the
    // status queue) stops the host's play at the same time
    CHECK(same(v.rumble(on, 20000), call(1000, 255)));
    CHECK(same(v.rumble(stop, 20999), call(0, 0)));
    // Telecom's stop in the on step: the play stops at once; the loop that
    // Android's input stack steps on is held (its plays and stops none,
    // counted)
    CHECK(same(v.rumble(on, 22000), call(1000, 255)));
    CHECK(!v.held() && v.held_plays() == 0);
    CHECK(same(v.hold(22400), call(0, 0)));
    CHECK(v.held());
    CHECK(same(v.rumble(stop, 23000), std::nullopt));
    CHECK(same(v.rumble(on, 24000), std::nullopt));
    // the silence (one step at amplitude 0): InputReader's stop of the
    // play, none
    CHECK(same(v.rumble(stop, 24200), std::nullopt));
    CHECK_EQ(v.held_plays(), 1u);
    CHECK_EQ(v.replaced(), 0u);
    // the release: the next vibration plays again; a second hold in the
    // off step (nothing plays) is no call
    v.release();
    CHECK(same(v.rumble(on, 30000), call(1000, 255)));
    CHECK(same(v.rumble(stop, 31000), std::nullopt));
    CHECK(same(v.hold(31500), std::nullopt));
    CHECK(v.held());
    CHECK(same(v.rumble(on, 32000), std::nullopt));
    v.release();
    CHECK(!v.held());
    CHECK(same(v.rumble(stop, 33000), std::nullopt));  // the held play's stop: nothing plays
    CHECK(same(v.rumble(InputRumble{true, 0, 50, 0xc800, 0xc800}, 34000), call(50, 200)));
    CHECK_EQ(v.held_plays(), 2u);  // since the start
    // a hold after a play of another shape than the plays before it (the
    // loop replaced in the guest already): no hold
    CHECK(same(v.hold(34100), std::nullopt));
    CHECK(!v.held() && v.replaced() == 1u);
    // a hold of an effect played until stopped (EventHub's length 0, -1
    // from the kernel), the only play: its stop
    CHECK(same(v.rumble(InputRumble{true, 0, -1, 0xff00, 0}, 35000), call(UINT32_MAX, 255)));
    CHECK(same(v.hold(90000), call(0, 0)));
    CHECK(same(v.hold(90001), std::nullopt));  // a second stop of the ring: nothing more
    v.release();
    // the erase of the file's close: the stop of the effect that plays,
    // also after its end none
    CHECK(same(v.rumble(on, 100000), call(1000, 255)));
    CHECK(same(v.rumble(stop, 100500), call(0, 0)));
    CHECK(same(v.rumble(stop, 100600), std::nullopt));
    // the effect uploaded again while it plays (EVIOCSFF of the same id,
    // then its play): the new length from now
    CHECK(same(v.rumble(on, 110000), call(1000, 255)));
    CHECK(same(v.rumble(InputRumble{true, 0, 300, 0x8000, 0x8000}, 110200), call(300, 128)));
    CHECK(same(v.rumble(stop, 110450), call(0, 0)));
    // the run's end while held: no call, and the hold is over
    CHECK(same(v.hold(120000), std::nullopt));
    CHECK(same(v.off(120100), std::nullopt));
    CHECK(!v.held());
    CHECK(same(v.rumble(on, 130000), call(1000, 255)));
    CHECK(same(v.off(130500), call(0, 0)));
}

// The hold's ring shapes (Vibrator::hold()): the plays of the ring before
// the latest; a vibration of another shape, before or while held, replaced
// the loop in the guest (the missed call's notification: 350 ms, 250 ms
// off, 350 ms)
TEST(vibrator_hold_of_the_ring_shapes)
{
    using van::devices::virtio::InputRumble;
    auto call = [](uint32_t d, uint32_t a) { return std::optional<Vibrator::Call>(Vibrator::Call{d, a}); };
    auto same = [](const std::optional<Vibrator::Call>& a, const std::optional<Vibrator::Call>& b) {
        return a.has_value() == b.has_value() && (!a || (a->duration_ms == b->duration_ms && a->amplitude == b->amplitude));
    };
    const InputRumble on{true, 0, 1000, 0xff00, 0xff00};
    const InputRumble note{true, 0, 350, 0xff00, 0xff00};
    const InputRumble stop{false, 0, 0, 0, 0};
    Vibrator v;
    // a keyboard tap before the call is not the ring's: the ring's start
    // (read 300 ms after its first play) bounds the shapes
    CHECK(same(v.rumble(InputRumble{true, 0, 12, 0x5000, 0x5000}, 5000), call(12, 80)));
    for (uint64_t t = 10000; t < 20000; t += 2000) {
        if (t == 10000) v.ring(10300);
        CHECK(same(v.rumble(on, t), call(1000, 255)));
        CHECK(same(v.rumble(stop, t + 1000), std::nullopt));
    }
    // the stop of the missed call in the off step, read 500 ms late: the
    // notification's first play came before the hold, which it replaced
    // already: it plays on, no hold, and so does its second play
    CHECK(same(v.rumble(note, 19450), call(350, 255)));
    CHECK(same(v.hold(19500), std::nullopt));
    CHECK(!v.held() && v.replaced() == 1u);
    CHECK(same(v.rumble(stop, 19800), std::nullopt));  // its end
    CHECK(same(v.rumble(note, 20050), call(350, 255)));
    // the next ring; its stop read in time: held, the loop's next play
    // none, the notification's plays play and end the hold
    v.ring(30300);
    CHECK(same(v.rumble(on, 30000), call(1000, 255)));
    CHECK(same(v.rumble(stop, 31000), std::nullopt));
    CHECK(same(v.rumble(on, 32000), call(1000, 255)));
    CHECK(same(v.hold(32600), call(0, 0)));
    CHECK(v.held());
    CHECK(same(v.rumble(on, 34000), std::nullopt));
    CHECK(same(v.rumble(note, 34400), call(350, 255)));
    CHECK(!v.held() && v.replaced() == 2u && v.held_plays() == 1u);
    CHECK(same(v.rumble(stop, 34700), call(0, 0)));  // the notification's own stop, early
    CHECK(same(v.rumble(note, 35000), call(350, 255)));
    // a ring stopped at its first play: that play's shape; a tap while held
    // replaced the loop
    v.ring(40300);
    CHECK(same(v.rumble(on, 40000), call(1000, 255)));
    CHECK(same(v.hold(40500), call(0, 0)));
    CHECK(same(v.rumble(on, 42000), std::nullopt));
    CHECK(same(v.rumble(InputRumble{true, 0, 12, 0x5000, 0x5000}, 42500), call(12, 80)));
    CHECK(!v.held() && v.replaced() == 3u);
    // a stop with no play in the window (none since 2 s before the ring's
    // start): every play none while held
    v.ring(60000);
    CHECK(same(v.hold(60100), std::nullopt));
    CHECK(v.held());
    CHECK(same(v.rumble(note, 60200), std::nullopt));
    CHECK(v.held() && v.held_plays() == 3u);
    // a hold while held changes nothing; the release
    CHECK(same(v.hold(60300), std::nullopt));
    v.release();
    CHECK(same(v.rumble(note, 61000), call(350, 255)));
    // without the ring's start: the plays of the last 6 s before the stop
    CHECK(same(v.rumble(on, 70000), call(1000, 255)));
    CHECK(same(v.rumble(on, 72000), call(1000, 255)));
    CHECK(same(v.hold(72500), call(0, 0)));
    CHECK(same(v.rumble(note, 74000), call(350, 255)));  // the 61 s play is not the ring's
    CHECK(!v.held() && v.replaced() == 4u);
}

TEST(bad_hosts_refused)
{
    van_vm_host h = one_camera_host();
    h.sensors = uint64_t{1} << VAN_VM_SENSOR_COUNT;
    CHECK(refused(h, "sensor bit"));
    // sensors the guest's HAL lacks
    for (int id : {VAN_VM_SENSOR_RGBC_LIGHT, VAN_VM_SENSOR_HEADING, VAN_VM_SENSOR_LOW_LATENCY_OFFBODY_DETECT}) {
        h = one_camera_host();
        h.sensors |= uint64_t{1} << id;
        CHECK(refused(h, "the guest's sensor HAL has none"));
    }
    {
        // ... and every other one taken
        h = one_camera_host();
        h.sensors = kHostSensors;
        van_vm_host taken{};
        std::string why;
        CHECK(copy_host(h, &taken, &why));
        CHECK_EQ(taken.sensors, kHostSensors);
        CHECK((kHostSensors >> VAN_VM_SENSOR_HINGE_ANGLE0) & 1);
    }
    h = one_camera_host();
    h.location = 2;
    CHECK(refused(h, "location"));
    h = one_camera_host();
    h.camera_count = 3;
    CHECK(refused(h, "at most 2 cameras"));
    h = one_camera_host();
    h.cameras[0].facing = 2;
    CHECK(refused(h, "facing"));
    h = one_camera_host();
    h.cameras[0].orientation_deg = 45;
    CHECK(refused(h, "orientation"));
    h = one_camera_host();
    h.cameras[0].sizes[0] = {0, 0};
    CHECK(refused(h, "has no size"));
    h = one_camera_host();
    h.cameras[0].sizes[1] = {1281, 720};
    CHECK(refused(h, "1281x720"));
    h = one_camera_host();
    h.cameras[0].sizes[1] = {641, 480};
    CHECK(refused(h, "641x480"));
    h = one_camera_host();
    h.cameras[0].sizes[1] = {0, 480};
    CHECK(refused(h, "0x480"));
    h = one_camera_host();
    h.audio = 4;
    CHECK(refused(h, "audio"));
    h = one_camera_host();
    h.network = 2;
    CHECK(refused(h, "network"));
    // a second camera's size counts once it is listed
    h = one_camera_host();
    h.cameras[1].sizes[0] = {3, 3};
    van_vm_host out{};
    std::string why;
    CHECK(copy_host(h, &out, &why));
    h.camera_count = 2;
    CHECK(refused(h, "camera 1"));
}

TEST(host_sensors_of_the_guests)
{
    const uint64_t accel_magnetic = 1u << VAN_VM_SENSOR_ACCELERATION | 1u << VAN_VM_SENSOR_MAGNETIC_FIELD;
    CHECK_EQ(host_sensor_for(accel_magnetic, VAN_VM_SENSOR_ACCELERATION), int32_t{VAN_VM_SENSOR_ACCELERATION});
    CHECK_EQ(host_sensor_for(accel_magnetic, VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED),
             int32_t{VAN_VM_SENSOR_ACCELERATION});
    CHECK_EQ(host_sensor_for(accel_magnetic, VAN_VM_SENSOR_MAGNETIC_FIELD_UNCALIBRATED),
             int32_t{VAN_VM_SENSOR_MAGNETIC_FIELD});
    // the gyroscope is not fed: neither it nor its twin
    CHECK_EQ(host_sensor_for(accel_magnetic, VAN_VM_SENSOR_GYROSCOPE), int32_t{-1});
    CHECK_EQ(host_sensor_for(accel_magnetic, VAN_VM_SENSOR_GYROSCOPE_UNCALIBRATED), int32_t{-1});
    CHECK_EQ(host_sensor_for(1u << VAN_VM_SENSOR_GYROSCOPE, VAN_VM_SENSOR_GYROSCOPE_UNCALIBRATED),
             int32_t{VAN_VM_SENSOR_GYROSCOPE});
    // a twin the host feeds itself is its own
    const uint64_t both = 1u << VAN_VM_SENSOR_ACCELERATION | 1u << VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED;
    CHECK_EQ(host_sensor_for(both, VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED),
             int32_t{VAN_VM_SENSOR_ACCELERATION_UNCALIBRATED});
    // no twin, and ids out of range
    CHECK_EQ(host_sensor_for(accel_magnetic, VAN_VM_SENSOR_PRESSURE), int32_t{-1});
    CHECK_EQ(host_sensor_for(~uint64_t{0}, -1), int32_t{-1});
    CHECK_EQ(host_sensor_for(~uint64_t{0}, VAN_VM_SENSOR_COUNT), int32_t{-1});
}

TEST(camera_sizes_listed)
{
    const van_vm_host h = one_camera_host();
    CHECK(camera_size_listed(h.cameras[0], 640, 480));
    CHECK(camera_size_listed(h.cameras[0], 1280, 720));
    CHECK(!camera_size_listed(h.cameras[0], 480, 360));
    CHECK(!camera_size_listed(h.cameras[0], 480, 640));
    CHECK(!camera_size_listed(h.cameras[0], 0, 0));
}

TEST(battery_as_the_board_shows_it)
{
    van_vm_battery b{};
    van_vm_battery out{};
    CHECK(!copy_battery(b, &out));  // size 0
    b.size = sizeof(b);
    b.percent = 42;
    b.charging = 0;
    b.ac = 0;
    REQUIRE(copy_battery(b, &out));
    gf::BatteryState s = battery_state(out);
    CHECK_EQ(s.capacity_percent, 42u);
    CHECK(!s.ac_online);
    CHECK(s.status == gf::PowerSupplyStatus::Discharging);
    b.charging = 1;
    s = battery_state(b);
    CHECK(s.ac_online);
    CHECK(s.status == gf::PowerSupplyStatus::Charging);
    b.charging = 0;
    b.ac = 1;
    b.percent = 100;
    CHECK(battery_state(b).status == gf::PowerSupplyStatus::Full);
    b.percent = 150;
    CHECK_EQ(battery_state(b).capacity_percent, 100u);
    // unknown: on external power, full
    b.percent = -1;
    b.ac = 0;
    s = battery_state(b);
    CHECK(s.ac_online);
    CHECK_EQ(s.capacity_percent, 100u);
    CHECK(s.status == gf::PowerSupplyStatus::Full);
}

TEST(fix_and_sensor_checks)
{
    van_vm_location f{51.477928, -0.001545, NAN, NAN, NAN, NAN};
    CHECK(valid_location(f));
    f.latitude_deg = 90.5;
    CHECK(!valid_location(f));
    f.latitude_deg = NAN;
    CHECK(!valid_location(f));
    f.latitude_deg = 0;
    f.longitude_deg = -180.5;
    CHECK(!valid_location(f));
    const float v[4] = {0.0f, 9.81f, 0.0f, 1.0f};
    CHECK(valid_sensor_event(VAN_VM_SENSOR_ACCELERATION, v, 3));
    CHECK(valid_sensor_event(VAN_VM_SENSOR_RGBC_LIGHT, v, 4));
    CHECK(!valid_sensor_event(VAN_VM_SENSOR_RGBC_LIGHT, v, 5));
    CHECK(!valid_sensor_event(VAN_VM_SENSOR_COUNT, v, 1));
    CHECK(!valid_sensor_event(-1, v, 1));
    CHECK(!valid_sensor_event(0, nullptr, 1));
    CHECK(!valid_sensor_event(0, v, 0));
    const float bad[1] = {INFINITY};
    CHECK(!valid_sensor_event(0, bad, 1));
}

TEST(latest_frame)
{
    LatestFrame f;
    std::vector<uint8_t> a(nv21_size(4, 2), 7), b(nv21_size(4, 2), 9), out(nv21_size(4, 2), 0);
    int64_t ts = 0;
    // not started: dropped, nothing to read
    CHECK(!f.push(a.data(), a.size(), 4, 2, 1));
    CHECK(!f.read(out.data(), out.size(), &ts));
    f.start(4, 2);
    CHECK(f.started());
    CHECK(!f.read(out.data(), out.size(), &ts));  // no frame yet
    CHECK(!f.push(a.data(), a.size(), 2, 4, 1));  // another size
    CHECK(!f.push(a.data(), a.size() - 1, 4, 2, 1));  // too short
    CHECK(f.push(a.data(), a.size(), 4, 2, 11));
    CHECK(f.push(b.data(), b.size() + 5, 4, 2, 22));  // longer: its frame taken
    CHECK(!f.read(out.data(), out.size() + 1, &ts));  // another length
    REQUIRE(f.read(out.data(), out.size(), &ts));
    CHECK(out == b);
    CHECK_EQ(ts, int64_t{22});
    LatestFrame::Counts n = f.counts();
    CHECK_EQ(n.pushed, uint64_t{2});
    CHECK_EQ(n.dropped, uint64_t{2});
    CHECK_EQ(n.read, uint64_t{1});
    CHECK_EQ(n.fresh, uint64_t{1});
    // the same frame again: read, not new
    REQUIRE(f.read(out.data(), out.size(), &ts));
    CHECK(out == b);
    n = f.counts();
    CHECK_EQ(n.read, uint64_t{2});
    CHECK_EQ(n.fresh, uint64_t{1});
    CHECK(f.push(a.data(), a.size(), 4, 2, 33));
    REQUIRE(f.read(out.data(), out.size(), &ts));
    CHECK(out == a);
    CHECK_EQ(f.counts().fresh, uint64_t{2});
    f.stop();
    CHECK(!f.started());
    CHECK(!f.push(a.data(), a.size(), 4, 2, 1));
    CHECK(!f.read(out.data(), out.size(), &ts));
    CHECK_EQ(f.counts().dropped, uint64_t{3});
    // a new start: no frame of the last one, the counts anew
    f.start(4, 2);
    CHECK(!f.read(out.data(), out.size(), &ts));
    CHECK_EQ(f.counts().pushed, uint64_t{0});
    CHECK_EQ(f.counts().fresh, uint64_t{0});
}

TEST(latest_frame_from_threads)
{
    // a host thread pushes frames of one value each, the guest's reads see
    // whole frames only
    constexpr uint32_t w = 64, h = 48;
    LatestFrame f;
    f.start(w, h);
    std::atomic<bool> done{false};
    std::thread pusher([&] {
        std::vector<uint8_t> frame(nv21_size(w, h));
        for (int i = 0; i < 2000; i++) {
            std::memset(frame.data(), i & 0xff, frame.size());
            f.push(frame.data(), frame.size(), w, h, i);
        }
        done.store(true);
    });
    std::vector<uint8_t> out(nv21_size(w, h));
    uint64_t reads = 0, torn = 0;
    while (!done.load() || reads == 0) {
        int64_t ts = 0;
        if (!f.read(out.data(), out.size(), &ts)) continue;
        reads++;
        for (uint8_t v : out) torn += v != static_cast<uint8_t>(ts & 0xff);
    }
    pusher.join();
    CHECK(reads > 0);
    CHECK_EQ(torn, uint64_t{0});
    const LatestFrame::Counts n = f.counts();
    CHECK_EQ(n.read, reads);
    CHECK(n.fresh >= 1 && n.fresh <= n.read && n.fresh <= n.pushed);
}

// Version 5: bluetooth. A version 4 caller's struct ends before it (no
// Bluetooth LE); bluetooth is 0 or 1, and 1 needs its three callbacks
TEST(host_bluetooth)
{
    static_assert(kHostSizeV4 == offsetof(van_vm_host, reserved4) + sizeof(uint32_t));
    van_vm_host out{};
    std::string why;
    van_vm_host h = one_camera_host();
    h.bluetooth = 1;
    h.bluetooth_scan = [](void*, int32_t, int32_t) {};
    h.bluetooth_connect = [](void*, uint64_t, int32_t) {};
    h.bluetooth_gatt = [](void*, const van_vm_bt_gatt_request*) {};
    REQUIRE(copy_host(h, &out, &why));
    CHECK(out.bluetooth == 1 && out.bluetooth_gatt == h.bluetooth_gatt);
    van_vm_host v4 = h;
    v4.version = 4;
    v4.size = kHostSizeV4;
    REQUIRE(copy_host(v4, &out, &why));
    CHECK(out.bluetooth == 0 && !out.bluetooth_scan && !out.bluetooth_connect && !out.bluetooth_gatt);
    van_vm_host v5 = h;
    v5.version = kHostBluetoothVersion;
    v5.size = kHostSizeV4;
    CHECK(refused(v5, "smaller than version 5"));
    v5.size = kHostSizeV5;
    REQUIRE(copy_host(v5, &out, &why));
    CHECK(out.bluetooth == 1 && out.bluetooth_gatt == h.bluetooth_gatt);
    van_vm_host bad = h;
    bad.bluetooth = 2;
    CHECK(refused(bad, "bluetooth is 0 or 1"));
    bad = h;
    bad.bluetooth_gatt = nullptr;
    CHECK(refused(bad, "bluetooth 1 needs"));
    bad.bluetooth = 0;
    CHECK(copy_host(bad, &out, &why));
}

// The pushes' values as the controller's
TEST(bluetooth_pushes_converted)
{
    namespace bt = van::devices::bluetooth;
    van_vm_bt_uuid hr{};
    hr.bytes[0] = 0x18;
    hr.bytes[1] = 0x0d;
    hr.size = 2;
    van_vm_bt_uuid custom{};
    for (int i = 0; i < 16; i++) custom.bytes[i] = static_cast<uint8_t>(i + 1);
    custom.size = 16;
    const uint8_t mfg[] = {0x4c, 0x00, 0x02};
    const uint8_t sd_bytes[] = {7, 8};
    van_vm_bt_service_data sd{};
    sd.uuid = hr;
    sd.data = sd_bytes;
    sd.len = 2;
    van_vm_bt_advertisement a{};
    a.size = sizeof(a);
    a.peripheral = 9;
    a.rssi = -70;
    a.connectable = 1;
    a.name = "Pulse";
    a.name_len = 5;
    a.tx_power = 127;
    a.services = &hr;
    a.service_count = 1;
    a.solicited = &custom;
    a.solicited_count = 1;
    a.manufacturer = mfg;
    a.manufacturer_len = 3;
    a.service_data = &sd;
    a.service_data_count = 1;
    bt::Advertisement o;
    REQUIRE(to_advertisement(a, &o));
    CHECK(o.peripheral == 9 && o.rssi == -70 && o.connectable && o.name == "Pulse" && !o.tx_power);
    CHECK(o.services.size() == 1 && o.services[0] == bt::Uuid::of16(0x180d));
    CHECK(o.solicited.size() == 1 && o.solicited[0].size == 16 && o.solicited[0].be[15] == 16);
    CHECK(o.manufacturer && *o.manufacturer == std::vector<uint8_t>({0x4c, 0, 2}));
    CHECK(o.service_data.size() == 1 && o.service_data[0].data == std::vector<uint8_t>({7, 8}));
    a.tx_power = -4;
    REQUIRE(to_advertisement(a, &o));
    CHECK(o.tx_power && *o.tx_power == -4);
    // a manufacturer of 0 bytes is there; NULL is none
    a.manufacturer_len = 0;
    REQUIRE(to_advertisement(a, &o));
    CHECK(o.manufacturer && o.manufacturer->empty());
    a.manufacturer = nullptr;
    REQUIRE(to_advertisement(a, &o));
    CHECK(!o.manufacturer);
    // refused: too small, id 0, values out of range, lengths without bytes, a bad UUID
    auto bad = [&](auto change) {
        van_vm_bt_advertisement b = a;
        change(b);
        bt::Advertisement x;
        x.peripheral = 77;
        return !to_advertisement(b, &x) && x.peripheral == 77;
    };
    CHECK(bad([](van_vm_bt_advertisement& b) { b.size = 8; }));
    CHECK(bad([](van_vm_bt_advertisement& b) { b.peripheral = 0; }));
    CHECK(bad([](van_vm_bt_advertisement& b) { b.rssi = 200; }));
    CHECK(bad([](van_vm_bt_advertisement& b) { b.tx_power = -300; }));
    CHECK(bad([](van_vm_bt_advertisement& b) { b.name = nullptr; }));
    CHECK(bad([](van_vm_bt_advertisement& b) { b.services = nullptr; }));
    CHECK(bad([](van_vm_bt_advertisement& b) { b.service_data = nullptr; }));
    van_vm_bt_uuid three = hr;
    three.size = 3;
    CHECK(bad([&](van_vm_bt_advertisement& b) { b.services = &three; }));
    // a long name: its first 248 bytes
    const std::string long_name(300, 'n');
    a.name = long_name.c_str();
    a.name_len = static_cast<uint32_t>(long_name.size());
    REQUIRE(to_advertisement(a, &o));
    CHECK_EQ(o.name.size(), 248u);

    // a database
    van_vm_bt_attribute db[4] = {};
    db[0].kind = VAN_VM_BT_PRIMARY_SERVICE;
    db[0].id = 100;
    db[0].uuid = hr;
    db[1].kind = VAN_VM_BT_INCLUDE;
    db[1].include = 200;  // no UUID: fine for an include
    db[2].kind = VAN_VM_BT_CHARACTERISTIC;
    db[2].id = 1;
    db[2].uuid = custom;
    db[2].properties = 0x112;
    db[3].kind = VAN_VM_BT_DESCRIPTOR;
    db[3].id = 2;
    db[3].uuid = hr;
    std::vector<bt::GattAttribute> g;
    REQUIRE(to_database(db, 4, &g));
    REQUIRE(g.size() == 4);
    CHECK(g[0].kind == bt::GattKind::PrimaryService && g[0].id == 100);
    CHECK(g[1].kind == bt::GattKind::Include && g[1].include == 200);
    CHECK(g[2].kind == bt::GattKind::Characteristic && g[2].properties == 0x112 && g[2].uuid.size == 16);
    CHECK(g[3].kind == bt::GattKind::Descriptor);
    CHECK(to_database(nullptr, 0, &g) && g.empty());
    CHECK(!to_database(nullptr, 1, &g));
    db[2].kind = 9;
    CHECK(!to_database(db, 4, &g));
    db[2].kind = VAN_VM_BT_CHARACTERISTIC;
    db[2].uuid.size = 0;
    CHECK(!to_database(db, 4, &g));
    std::vector<van_vm_bt_attribute> huge(kMaxBtAttributes + 1u);
    CHECK(!to_database(huge.data(), static_cast<uint32_t>(huge.size()), &g));

    bt::LeReason r;
    CHECK(to_reason(VAN_VM_BT_REMOTE, &r) && r == bt::LeReason::Remote);
    CHECK(to_reason(VAN_VM_BT_FAILED, &r) && r == bt::LeReason::Failed);
    CHECK(!to_reason(4, &r) && !to_reason(-1, &r));
}
