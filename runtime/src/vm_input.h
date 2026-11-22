// SPDX-License-Identifier: GPL-2.0-or-later
//
// Input of the in-process guest (van/vm.h): display pixels to the virtio
// touchscreen's units, and committed text to key presses of the stock
// layout or a paste through the guest's clipboard.
#pragma once

#include <cstdint>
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

struct KeyStroke {
    uint16_t code = 0;
    bool shift = false;
    bool operator==(const KeyStroke&) const = default;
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

}  // namespace van::runtime::vm
