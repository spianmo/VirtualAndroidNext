// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-vm-input: the in-process guest's input mapping (src/vm_input.h)
// without a guest. Display pixels to the touchscreen's units, checked
// against Android's own mapping back (TouchInputMapper: pixel = unit *
// extent / (max + 1)); committed text to key strokes of the stock layout,
// every one a key qwerty2.kl has, and everything else to paste; the keys
// API 33 and 34's qwerty.kl lacks as their shortcuts (33's copy, paste and
// cut, and 33 and 34's forward delete, as the shell's key codes), and on
// 33, which has no Ctrl, Ctrl with a letter through the shell (KeyRouter:
// Select All's Ctrl+A); the
// clip's turns (ClipGate): one change at a time, none sooner than the hold
// after a paste key, from any thread.
#include <chrono>
#include <cmath>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "van/devices/virtio/input.h"
#include "vm_input.h"

using namespace van::runtime::vm;

namespace {

double android_pixel(int32_t unit, uint32_t extent, int32_t max)
{
    return static_cast<double>(unit) * extent / (static_cast<double>(max) + 1);
}

std::set<uint16_t> stock_keys()
{
    const auto& keys = van::devices::virtio::VirtioKeyboard::stock_keys();
    return {keys.begin(), keys.end()};
}

}  // namespace

TEST(touch_units_round_trip)
{
    const int32_t max = 0x7fff;
    for (uint32_t extent : {720u, 1280u, 1080u, 2340u, 1u}) {
        double worst = 0;
        for (uint32_t px = 0; px < extent; px++) {
            for (float frac : {0.0f, 0.25f, 0.5f, 0.75f}) {
                const float x = static_cast<float>(px) + frac;
                const int32_t u = touch_units(x, extent, max);
                CHECK(u >= 0 && u <= max);
                worst = std::max(worst, std::fabs(android_pixel(u, extent, max) - x));
            }
        }
        // half a unit at most: well under a pixel
        CHECK(worst <= 0.5 * extent / (max + 1.0) + 1e-6);
    }
    // the dispatcher's coordinates of a known tap are its pixels
    CHECK(std::fabs(android_pixel(touch_units(274, 720, max), 720, max) - 274) < 0.02);
    CHECK(std::fabs(android_pixel(touch_units(1019, 1280, max), 1280, max) - 1019) < 0.02);
}

TEST(touch_units_clamped)
{
    CHECK_EQ(touch_units(-5, 720, 0x7fff), 0);
    CHECK_EQ(touch_units(0, 720, 0x7fff), 0);
    CHECK_EQ(touch_units(720, 720, 0x7fff), 0x7fff);
    CHECK_EQ(touch_units(1e9f, 720, 0x7fff), 0x7fff);
    CHECK_EQ(touch_units(std::nanf(""), 720, 0x7fff), 0);
    CHECK_EQ(touch_units(10, 0, 0x7fff), 0);
}

TEST(ascii_keys_are_stock_keys)
{
    const std::set<uint16_t> stock = stock_keys();
    int keys = 0;
    for (int c = 0; c < 128; c++) {
        KeyStroke k;
        if (!ascii_key(static_cast<char>(c), &k)) continue;
        keys++;
        CHECK(stock.count(k.code));
    }
    CHECK(stock.count(kKeyLeftShift) && stock.count(kKeyPaste));
    // letters, digits, the US symbols but ` and ~, space, Enter (\n \r), Tab
    CHECK_EQ(keys, 26 * 2 + 10 + 10 + 20 + 1 + 2 + 1);
}

TEST(layout_events_of_the_older_layouts)
{
    using V = std::vector<KeyEvent>;
    // API 35 to 37 (qwerty2.kl): every stock key as it is
    for (int api : {35, 36, 37})
        for (uint16_t code : {kKeyCopy, kKeyPaste, kKeyCut, kKeyMoveHome, kKeyMoveEnd, uint16_t{30}}) {
            CHECK((layout_events(code, true, api) == V{{code, true}}));
            CHECK((layout_events(code, false, api) == V{{code, false}}));
        }
    // API 34 (its qwerty.kl): the shortcuts, modifier first down and last
    // up; API 33 (no Ctrl in its qwerty.kl): no event for copy, paste and
    // cut, which its shell injects, and the caret's shortcuts
    CHECK(layout_events(kKeyCopy, true, 34) == (V{{29, true}, {46, true}}));
    CHECK(layout_events(kKeyCopy, false, 34) == (V{{46, false}, {29, false}}));
    CHECK(layout_events(kKeyPaste, true, 34) == (V{{29, true}, {47, true}}));
    CHECK(layout_events(kKeyPaste, false, 34) == (V{{47, false}, {29, false}}));
    CHECK(layout_events(kKeyCut, true, 34) == (V{{29, true}, {45, true}}));
    for (uint16_t code : {kKeyCopy, kKeyPaste, kKeyCut})
        for (bool down : {true, false}) CHECK(layout_events(code, down, 33).empty());
    CHECK(shell_keycode(kKeyCut, 33) == 277);
    CHECK(shell_keycode(kKeyCopy, 33) == 278);
    CHECK(shell_keycode(kKeyPaste, 33) == 279);
    for (int api : {34, 35, 36, 37})
        for (uint16_t code : {kKeyCopy, kKeyPaste, kKeyCut}) CHECK(shell_keycode(code, api) == 0);
    for (uint16_t code : {kKeyMoveHome, kKeyMoveEnd, uint16_t{30}, uint16_t{29}}) CHECK(shell_keycode(code, 33) == 0);
    for (int api : {33, 34}) {
        CHECK(layout_events(kKeyMoveHome, true, api) == (V{{56, true}, {105, true}}));
        CHECK(layout_events(kKeyMoveEnd, false, api) == (V{{106, false}, {56, false}}));
        CHECK((layout_events(30, true, api) == V{{30, true}}));
        CHECK((layout_events(102, false, api) == V{{102, false}}));
    }
    // what they send is a key of API 34's qwerty.kl: the stock keys but
    // 585, CUT, COPY, PASTE, FORWARD_DEL, MOVE_HOME and MOVE_END
    std::set<uint16_t> older = stock_keys();
    for (uint16_t gone : {585, 137, 133, 135, 111, 452, 453}) CHECK(older.erase(gone) == 1);
    for (uint16_t code : stock_keys())
        for (bool down : {true, false})
            for (const KeyEvent& e : layout_events(code, down, 34))
                if (code != 585) CHECK(older.count(e.code));
    // and of API 33's, which has no Ctrl (29, 97) either
    for (uint16_t gone : {29, 97}) CHECK(older.erase(gone) == 1);
    for (uint16_t code : stock_keys())
        for (bool down : {true, false})
            for (const KeyEvent& e : layout_events(code, down, 33))
                if (!(code == 585 || code == 29 || code == 97)) CHECK(older.count(e.code));
}

TEST(forward_delete_and_api_33_ctrl_through_the_shell)
{
    using V = std::vector<KeyEvent>;
    using S = std::vector<int>;
    // KEY_DELETE: FORWARD_DEL is in no qwerty.kl of 33 and 34
    for (int api : {33, 34}) {
        CHECK(shell_keycode(kKeyDelete, api) == 112);
        CHECK(layout_events(kKeyDelete, true, api).empty());
        KeyRouter r;
        CHECK((r.route(kKeyDelete, true, api) == KeyRoute{{}, S{112}}));
        CHECK((r.route(kKeyDelete, false, api) == KeyRoute{}));
    }
    for (int api : {35, 36, 37}) CHECK(shell_keycode(kKeyDelete, api) == 0);
    CHECK(letter_keycode(30) == 29);  // KEY_A, KEYCODE_A
    CHECK(letter_keycode(44) == 54);  // KEY_Z, KEYCODE_Z
    CHECK(letter_keycode(46) == 31);  // KEY_C, KEYCODE_C
    CHECK(letter_keycode(2) == 0);
    CHECK(letter_keycode(kKeyLeftCtrl) == 0);
    // the app's Select All on 33 (Ctrl down, KEY_A down and up, Ctrl up):
    // Ctrl to the keyboard, A only as the shell's Ctrl+A
    {
        KeyRouter r;
        CHECK((r.route(kKeyLeftCtrl, true, 33) == KeyRoute{V{{29, true}}, {}}));
        CHECK((r.route(30, true, 33) == KeyRoute{{}, S{113, 29}}));
        CHECK((r.route(30, false, 33) == KeyRoute{}));
        CHECK((r.route(kKeyLeftCtrl, false, 33) == KeyRoute{V{{29, false}}, {}}));
        // after the Ctrl's up a letter types again
        CHECK((r.route(30, true, 33) == KeyRoute{V{{30, true}}, {}}));
        CHECK((r.route(30, false, 33) == KeyRoute{V{{30, false}}, {}}));
        // the right Ctrl and a Shift: Ctrl+Shift+Z; a repeat of Z after the
        // Ctrl's up, and Z's up, go nowhere (the keyboard never had Z down)
        CHECK((r.route(kKeyRightCtrl, true, 33) == KeyRoute{V{{97, true}}, {}}));
        CHECK((r.route(kKeyLeftShift, true, 33) == KeyRoute{V{{42, true}}, {}}));
        CHECK((r.route(44, true, 33) == KeyRoute{{}, S{113, 59, 54}}));
        CHECK((r.route(kKeyRightCtrl, false, 33) == KeyRoute{V{{97, false}}, {}}));
        CHECK((r.route(44, true, 33) == KeyRoute{}));
        CHECK((r.route(44, false, 33) == KeyRoute{}));
        CHECK((r.route(44, true, 33) == KeyRoute{V{{44, true}}, {}}));
        // a letter down before the Ctrl: its up to the keyboard
        CHECK((r.route(kKeyLeftCtrl, true, 33) == KeyRoute{V{{29, true}}, {}}));
        CHECK((r.route(44, false, 33) == KeyRoute{V{{44, false}}, {}}));
        // a key that is no letter with the Ctrl: as the layout gives it;
        // 33's copy through the shell
        CHECK((r.route(2, true, 33) == KeyRoute{V{{2, true}}, {}}));
        CHECK((r.route(kKeyCopy, true, 33) == KeyRoute{{}, S{278}}));
        CHECK((r.route(kKeyCopy, false, 33) == KeyRoute{}));
        // a fresh run: no Ctrl down
        r.reset();
        CHECK((r.route(30, true, 33) == KeyRoute{V{{30, true}}, {}}));
    }
    // 34 to 37 have Ctrl in their layouts: Ctrl+A as keys
    for (int api : {34, 35, 37}) {
        KeyRouter r;
        CHECK((r.route(kKeyLeftCtrl, true, api) == KeyRoute{V{{29, true}}, {}}));
        CHECK((r.route(30, true, api) == KeyRoute{V{{30, true}}, {}}));
        CHECK((r.route(30, false, api) == KeyRoute{V{{30, false}}, {}}));
        CHECK((r.route(kKeyCopy, true, api) ==
               KeyRoute{api == 34 ? V{{29, true}, {46, true}} : V{{kKeyCopy, true}}, {}}));
    }
}

TEST(ascii_keys_us_layout)
{
    KeyStroke k;
    REQUIRE(ascii_key('a', &k));
    CHECK((k == KeyStroke{30, false}));
    REQUIRE(ascii_key('A', &k));
    CHECK((k == KeyStroke{30, true}));
    REQUIRE(ascii_key('z', &k));
    CHECK((k == KeyStroke{44, false}));
    REQUIRE(ascii_key('0', &k));
    CHECK((k == KeyStroke{11, false}));
    REQUIRE(ascii_key('1', &k));
    CHECK((k == KeyStroke{2, false}));
    REQUIRE(ascii_key('!', &k));
    CHECK((k == KeyStroke{2, true}));
    REQUIRE(ascii_key(')', &k));
    CHECK((k == KeyStroke{11, true}));
    REQUIRE(ascii_key('@', &k));
    CHECK((k == KeyStroke{3, true}));
    REQUIRE(ascii_key('?', &k));
    CHECK((k == KeyStroke{53, true}));
    REQUIRE(ascii_key('"', &k));
    CHECK((k == KeyStroke{40, true}));
    REQUIRE(ascii_key(' ', &k));
    CHECK((k == KeyStroke{57, false}));
    REQUIRE(ascii_key('\n', &k));
    CHECK((k == KeyStroke{28, false}));
    REQUIRE(ascii_key('\t', &k));
    CHECK((k == KeyStroke{15, false}));
    CHECK(!ascii_key('`', &k));
    CHECK(!ascii_key('~', &k));
    CHECK(!ascii_key('\x01', &k));
}

TEST(plan_text_keys_and_paste)
{
    // all keys: one step
    auto steps = plan_text("Hi!");
    REQUIRE(steps.size() == 1);
    CHECK((steps[0].keys == std::vector<KeyStroke>{{35, true}, {23, false}, {2, true}}));
    CHECK(steps[0].paste.empty());
    // CJK (an input method's commit): one paste
    steps = plan_text("\xe4\xbd\xa0\xe5\xa5\xbd");
    REQUIRE(steps.size() == 1);
    CHECK(steps[0].keys.empty());
    CHECK_EQ(steps[0].paste, std::string("\xe4\xbd\xa0\xe5\xa5\xbd"));
    // mixed: in order, runs kept together
    steps = plan_text("a\xc3\xa9\xe2\x82\xac b`~c");
    REQUIRE(steps.size() == 5);
    CHECK((steps[0].keys == std::vector<KeyStroke>{{30, false}}));
    CHECK_EQ(steps[1].paste, std::string("\xc3\xa9\xe2\x82\xac"));
    CHECK((steps[2].keys == std::vector<KeyStroke>{{57, false}, {48, false}}));
    CHECK_EQ(steps[3].paste, std::string("`~"));
    CHECK((steps[4].keys == std::vector<KeyStroke>{{46, false}}));
    for (const TextStep& s : steps) CHECK(s.keys.empty() != s.paste.empty());
    // "\r\n" is one Enter; other control characters and invalid bytes go
    steps = plan_text("x\r\ny\x01\xff\xe4\xbd");
    REQUIRE(steps.size() == 1);
    CHECK((steps[0].keys == std::vector<KeyStroke>{{45, false}, {28, false}, {21, false}}));
    CHECK(plan_text("").empty());
    // a 4-byte code point stays whole
    steps = plan_text("\xf0\x9f\x98\x80");
    REQUIRE(steps.size() == 1);
    CHECK_EQ(steps[0].paste, std::string("\xf0\x9f\x98\x80"));
}

TEST(clip_gate_holds_a_paste_clip)
{
    using clock = std::chrono::steady_clock;
    using std::chrono::milliseconds;
    const auto hold = milliseconds(300);
    ClipGate gate(hold);
    // before any paste: at once
    auto t0 = clock::now();
    {
        auto turn = gate.turn();
        CHECK(clock::now() - t0 < milliseconds(100));
        gate.pasted(turn);
    }
    const auto key = clock::now();
    // the next change, the host clipboard's on another thread: the hold after
    // the paste key first
    clock::time_point changed;
    std::thread host([&] {
        auto turn = gate.turn();
        changed = clock::now();
    });
    host.join();
    CHECK(changed - key >= hold);
    // a change without a paste key leaves no hold
    t0 = clock::now();
    { auto turn = gate.turn(); }
    CHECK(clock::now() - t0 < milliseconds(100));
}

TEST(clip_gate_one_change_at_a_time)
{
    using clock = std::chrono::steady_clock;
    using std::chrono::milliseconds;
    ClipGate gate(milliseconds(0));
    auto first = gate.turn();
    clock::time_point second;
    std::thread other([&] {
        auto turn = gate.turn();
        second = clock::now();
    });
    std::this_thread::sleep_for(milliseconds(200));
    const auto released = clock::now();
    first.unlock();
    other.join();
    CHECK(second >= released);
}

