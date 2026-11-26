// SPDX-License-Identifier: GPL-2.0-or-later
//
// Input of the in-process guest (vm_input.h).
#include "vm_input.h"

#include <algorithm>
#include <cmath>
#include <thread>

namespace van::runtime::vm {

int32_t touch_units(float x, uint32_t extent, int32_t max)
{
    if (!extent || max <= 0 || !(x > 0)) return 0;  // NaN and below 0 too
    const double u = std::floor(static_cast<double>(x) * (static_cast<double>(max) + 1) / extent + 0.5);
    return u >= max ? max : static_cast<int32_t>(u);
}

bool ascii_key(char c, KeyStroke* out)
{
    // input-event-codes.h: the US layout's keys that qwerty2.kl maps
    static constexpr uint16_t kLetters[26] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
                                              49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};
    static constexpr char kShiftedDigits[] = ")!@#$%^&*(";  // above 0..9
    struct Symbol {
        char plain, shifted;
        uint16_t code;
    };
    static constexpr Symbol kSymbols[] = {
        {'-', '_', 12}, {'=', '+', 13}, {'[', '{', 26}, {']', '}', 27}, {'\\', '|', 43}, {';', ':', 39},
        {'\'', '"', 40}, {',', '<', 51}, {'.', '>', 52}, {'/', '?', 53},
    };
    KeyStroke k;
    if (c >= 'a' && c <= 'z') {
        k = {kLetters[c - 'a'], false};
    } else if (c >= 'A' && c <= 'Z') {
        k = {kLetters[c - 'A'], true};
    } else if (c >= '1' && c <= '9') {
        k = {static_cast<uint16_t>(2 + (c - '1')), false};
    } else if (c == '0') {
        k = {11, false};
    } else if (c == ' ') {
        k = {57, false};
    } else if (c == '\n' || c == '\r') {
        k = {28, false};
    } else if (c == '\t') {
        k = {15, false};
    } else {
        bool found = false;
        for (int d = 0; d < 10 && !found; d++) {
            if (kShiftedDigits[d] == c) {
                k = {static_cast<uint16_t>(d == 0 ? 11 : 1 + d), true};
                found = true;
            }
        }
        for (const Symbol& s : kSymbols) {
            if (found) break;
            if (s.plain == c || s.shifted == c) {
                k = {s.code, s.shifted == c};
                found = true;
            }
        }
        // '`' and '~': KEY_GRAVE is not in qwerty2.kl; control characters
        if (!found) return false;
    }
    if (out) *out = k;
    return true;
}

namespace {

// The length of the UTF-8 sequence at s[i] (0: not a valid one)
size_t utf8_length(std::string_view s, size_t i)
{
    const auto b = static_cast<unsigned char>(s[i]);
    size_t n = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xe ? 3 : (b >> 3) == 0x1e ? 4 : 0;
    if (!n || i + n > s.size()) return 0;
    for (size_t k = 1; k < n; k++)
        if ((static_cast<unsigned char>(s[i + k]) & 0xc0) != 0x80) return 0;
    return n;
}

}  // namespace

std::vector<TextStep> plan_text(std::string_view utf8)
{
    std::vector<TextStep> steps;
    for (size_t i = 0; i < utf8.size();) {
        const size_t n = utf8_length(utf8, i);
        if (!n) {  // an invalid byte: dropped
            i++;
            continue;
        }
        KeyStroke k;
        const bool key = n == 1 && ascii_key(utf8[i], &k);
        // "\r\n" is one Enter
        if (key && utf8[i] == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n') {
            i++;
            continue;
        }
        if (key) {
            if (steps.empty() || !steps.back().paste.empty()) steps.emplace_back();
            steps.back().keys.push_back(k);
        } else if (n > 1 || static_cast<unsigned char>(utf8[i]) >= 0x20) {
            if (steps.empty() || !steps.back().keys.empty()) steps.emplace_back();
            steps.back().paste.append(utf8.substr(i, n));
        }
        i += n;
    }
    return steps;
}

std::vector<KeyEvent> layout_events(uint16_t code, bool down, int api_level)
{
    // input-event-codes.h
    constexpr uint16_t kLeftCtrl = 29, kLeftAlt = 56, kC = 46, kV = 47, kX = 45, kLeft = 105, kRight = 106;
    if (api_level != 33 && api_level != 34) return {{code, down}};
    if (shell_keycode(code, api_level)) return {};
    uint16_t modifier = 0, key = 0;
    switch (code) {
    case kKeyCopy: modifier = kLeftCtrl; key = kC; break;
    case kKeyPaste: modifier = kLeftCtrl; key = kV; break;
    case kKeyCut: modifier = kLeftCtrl; key = kX; break;
    case kKeyMoveHome: modifier = kLeftAlt; key = kLeft; break;
    case kKeyMoveEnd: modifier = kLeftAlt; key = kRight; break;
    default: return {{code, down}};
    }
    if (down) return {{modifier, true}, {key, true}};
    return {{key, false}, {modifier, false}};
}

int shell_keycode(uint16_t code, int api_level)
{
    if (api_level != 33 && api_level != 34) return 0;
    if (code == kKeyDelete) return 112;  // KEYCODE_FORWARD_DEL
    if (api_level != 33) return 0;
    switch (code) {
    case kKeyCut: return 277;
    case kKeyCopy: return 278;
    case kKeyPaste: return 279;
    default: return 0;
    }
}

namespace {

// input-event-codes.h: KEY_A..KEY_Z in alphabetical order
constexpr uint16_t kLetterCodes[26] = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
                                       49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};

}  // namespace

int letter_keycode(uint16_t code)
{
    for (int i = 0; i < 26; i++)
        if (kLetterCodes[i] == code) return 29 + i;  // KEYCODE_A 29 .. KEYCODE_Z 54
    return 0;
}

KeyRoute KeyRouter::route(uint16_t code, bool down, int api_level)
{
    constexpr int kCtrlLeft = 113, kShiftLeft = 59;  // KeyEvent.KEYCODE_*
    KeyRoute r;
    if (api_level == 33) {
        if (code == kKeyLeftCtrl || code == kKeyRightCtrl) ctrl_[code == kKeyRightCtrl] = down;
        if (code == kKeyLeftShift || code == kKeyRightShift) shift_[code == kKeyRightShift] = down;
        const auto held = std::find(diverted_.begin(), diverted_.end(), code);
        const int letter = letter_keycode(code);
        if (down && letter && (ctrl_[0] || ctrl_[1])) {
            if (held == diverted_.end()) diverted_.push_back(code);
            r.shell = {kCtrlLeft};
            if (shift_[0] || shift_[1]) r.shell.push_back(kShiftLeft);
            r.shell.push_back(letter);
            return r;
        }
        // a diverted letter's up, or its repeat after the Ctrl's up: the
        // keyboard never had its down
        if (held != diverted_.end()) {
            if (!down) diverted_.erase(held);
            return r;
        }
    }
    r.events = layout_events(code, down, api_level);
    if (down)
        if (const int keycode = shell_keycode(code, api_level)) r.shell = {keycode};
    return r;
}

void KeyRouter::reset()
{
    ctrl_[0] = ctrl_[1] = shift_[0] = shift_[1] = false;
    diverted_.clear();
}

std::unique_lock<std::mutex> ClipGate::turn()
{
    std::unique_lock lock(mu_);
    std::this_thread::sleep_until(key_ + hold_);
    return lock;
}

void ClipGate::pasted(const std::unique_lock<std::mutex>&) { key_ = std::chrono::steady_clock::now(); }

}  // namespace van::runtime::vm
