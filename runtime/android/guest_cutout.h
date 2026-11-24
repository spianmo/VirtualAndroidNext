// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's display cutout (runtime/README.md, Host bridges; app/README.md,
// Guest screen). An embedder that draws the display under a sensor housing
// names the framework's emulator cutout overlay (kOverlay) in the boot's
// default overlays (androidboot.vendor.overlay.theme, a prepare `props`
// option), which Android's overlay manager enables at its boot, before
// SystemUI lays out its status bar, and keeps enabled in the guest's data.
// A later boot of the same data whose inputs do not name it (another
// display) gets it turned off again, as early in the boot as the guest's
// overlay service answers: the record <instance>/guest-cutout says that an
// earlier boot of this userdata named it. Only that overlay is touched: its
// category (com.android.internal.emulator_display_cutout_emulation) is not
// among Developer options' Display cutout choices, which stay the user's.
// Pure logic here; the extension runs it (android_extension.cpp).
#pragma once

#include <string>

namespace van::runtime::android::cutout {

// The emulator's cutout overlay (a notch 171 pixels deep, its status bar
// as high) and the boot property that names default overlays
inline constexpr const char* kOverlay = "com.android.internal.display.cutout.emulation.emu01";
inline constexpr const char* kProperty = "androidboot.vendor.overlay.theme";

// Whether the property's value (overlay packages separated by ';') names
// kOverlay
bool named(const std::string& theme);

// The record's line for a userdata ("<device>:<inode>", or what
// userdata_identity() says without one)
std::string record_line(const std::string& userdata);

enum class Plan {
    None,     // nothing named, nothing recorded: nothing to do
    Record,   // named: write the record (the guest enables the overlay)
    Disable,  // not named, recorded for this userdata: turn it off, then drop the record
    Forget,   // not named, recorded for another userdata (a data reset): drop the record
};

// What a run does with the overlay: named by this boot or not, the
// record's text ("" when there is none) and this userdata's line
Plan plan(bool named_now, const std::string& record, const std::string& line);

// One try's shell command: the overlay turned off when it is on; its
// output is one of the markers below
std::string disable_command();

enum class Answer {
    NotYet,    // the overlay service does not answer yet (or the output is unknown)
    Disabled,  // it was on and is off now
    Off,       // it was off, or the image has no such overlay
    Failed,    // it was on and the disable failed
};

Answer answer(const std::string& output);

}  // namespace van::runtime::android::cutout
