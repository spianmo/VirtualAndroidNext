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
// KEYCODE_COPY 278, KEYCODE_PASTE 279)
int shell_keycode(uint16_t code, int api_level);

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
