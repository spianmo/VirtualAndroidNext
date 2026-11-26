// SPDX-License-Identifier: GPL-2.0-or-later
//
// Input of the in-process guest (van/vm.h): display pixels to the virtio
// touchscreen's units, committed text to key presses of the stock layout
// or a paste through the guest's clipboard, and the turns of the guest's
// clip between a paste and the next change of it.
#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace van::runtime::vm {

// x in display pixels [0, extent] to device units [0, max]: the nearest
// unit u whose pixel in Android's mapping (u * extent / (max + 1),
// TouchInputMapper with the raw range [0, max]) is x, clamped
int32_t touch_units(float x, uint32_t extent, int32_t max);

// Linux key codes the text path uses (input-event-codes.h)
inline constexpr uint16_t kKeyLeftShift = 42;
inline constexpr uint16_t kKeyPaste = 135;
inline constexpr uint16_t kKeyCopy = 133;
inline constexpr uint16_t kKeyCut = 137;
inline constexpr uint16_t kKeyMoveHome = 452;
inline constexpr uint16_t kKeyMoveEnd = 453;
inline constexpr uint16_t kKeyLeftCtrl = 29;
inline constexpr uint16_t kKeyRightCtrl = 97;
inline constexpr uint16_t kKeyRightShift = 54;
inline constexpr uint16_t kKeyDelete = 111;

struct KeyStroke {
    uint16_t code = 0;
    bool shift = false;
    bool operator==(const KeyStroke&) const = default;
};

// A key event to the virtio keyboard
struct KeyEvent {
    uint16_t code = 0;
    bool down = false;
    bool operator==(const KeyEvent&) const = default;
};

// The events that give a key of the stock qwerty2.kl to a guest of
// api_level: the key itself, except where the image lays the keyboard out
// without it. API 33 and 34 lay the board's virtio keyboard ("qwerty2")
// out with their /vendor/usr/keylayout/qwerty.kl, which has no COPY,
// PASTE, CUT, MOVE_HOME and MOVE_END; their TextView's own shortcuts do
// the same: Ctrl+C, Ctrl+V, Ctrl+X (API 34; 33's layout has no Ctrl
// either: none, shell_keycode), and Alt+Left and Alt+Right (a line's
// start and end), the modifier down before the key and up after it.
std::vector<KeyEvent> layout_events(uint16_t code, bool down, int api_level);

// The Android key code the guest's shell injects for a key its layout
// cannot give (cmd input keyevent: Android's InputShellCommand, the
// focused window's key as a TextView takes it), 0 for any other: on API
// 33, whose qwerty.kl has no Ctrl, CUT, COPY and PASTE (KEYCODE_CUT 277,
// KEYCODE_COPY 278, KEYCODE_PASTE 279); on API 33 and 34, whose qwerty.kl
// has no FORWARD_DEL, KEY_DELETE (KEYCODE_FORWARD_DEL 112)
int shell_keycode(uint16_t code, int api_level);

// The Android key code of a letter's Linux key code (KEY_A 30 ->
// KEYCODE_A 29 ... KEY_Z 44 -> KEYCODE_Z 54), 0 for any other key
int letter_keycode(uint16_t code);

// Where a key event of the host goes on a guest of api_level: events to
// the virtio keyboard, and shell, the Android key codes the guest's shell
// injects at once for it (one: cmd input keyevent; more: cmd input
// keycombination, each down in order with the meta state of those before
// it, then each up; empty: none)
struct KeyRoute {
    std::vector<KeyEvent> events;
    std::vector<int> shell;
    bool operator==(const KeyRoute&) const = default;
};

// The keys of the host to a guest: layout_events() to the keyboard, and
// shell_keycode()'s keys through the shell at their press. On API 33,
// whose qwerty.kl has no Ctrl (Ctrl+A would type an a), the router keeps
// the Ctrl and Shift keys' state (their events still go to the keyboard,
// where Ctrl does nothing), and a letter pressed while a Ctrl key is down
// goes through the shell as KEYCODE_CTRL_LEFT (113), KEYCODE_SHIFT_LEFT
// (59) when a Shift key is down, and the letter: a TextView's shortcuts
// (Ctrl+A selects all, Ctrl+Z undoes); that letter's up then goes nowhere.
// Not thread-safe; a fresh router (reset()) for each run.
class KeyRouter {
public:
    KeyRoute route(uint16_t code, bool down, int api_level);
    void reset();

private:
    bool ctrl_[2] = {};
    bool shift_[2] = {};
    std::vector<uint16_t> diverted_;  // letters whose down went to the shell
};

// The key of an ASCII character on the US layout the stock qwerty2.kl and
// its character map give, when it has one ('\n' Enter, '\t' Tab)
bool ascii_key(char c, KeyStroke* out);

// Committed text as steps: runs of key strokes, and runs of everything
// else to paste (UTF-8, whole code points)
struct TextStep {
    std::vector<KeyStroke> keys;  // or
    std::string paste;
    bool operator==(const TextStep&) const = default;
};
std::vector<TextStep> plan_text(std::string_view utf8);

// The guest's clip between a paste and the next change of it: the focused
// field reads a paste's clip when it handles the paste key, and nothing
// tells the host when, so the clip stays `hold` after the key (a fixed
// time, not a confirmation: a field slower than that reads the next clip).
// Every change of the clip (a paste's, the host clipboard's) takes a turn:
// one at a time, each no sooner than `hold` after the last paste key.
class ClipGate {
public:
    explicit constexpr ClipGate(std::chrono::steady_clock::duration hold) : hold_(hold) {}

    // The caller's turn to change the clip, held while the lock is
    std::unique_lock<std::mutex> turn();
    // The paste key of this turn's clip went out now
    void pasted(const std::unique_lock<std::mutex>& turn);

private:
    std::mutex mu_;
    const std::chrono::steady_clock::duration hold_;
    std::chrono::steady_clock::time_point key_{};
};

}  // namespace van::runtime::vm
