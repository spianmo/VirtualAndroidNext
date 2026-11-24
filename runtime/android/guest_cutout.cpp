// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's display cutout overlay: the plan of a run and the shell
// command that turns it off (guest_cutout.h).
#include "guest_cutout.h"

namespace van::runtime::android::cutout {

bool named(const std::string& theme)
{
    size_t at = 0;
    while (at <= theme.size()) {
        size_t end = theme.find(';', at);
        if (end == std::string::npos) end = theme.size();
        if (theme.compare(at, end - at, kOverlay) == 0) return true;
        at = end + 1;
    }
    return false;
}

std::string record_line(const std::string& userdata)
{
    return std::string(kOverlay) + " userdata=" + userdata + "\n";
}

Plan plan(bool named_now, const std::string& record, const std::string& line)
{
    if (named_now) return Plan::Record;
    if (record.empty()) return Plan::None;
    return record == line ? Plan::Disable : Plan::Forget;
}

std::string disable_command()
{
    // mksh: the list empty until the overlay service runs ("Can't find
    // service" goes to stderr)
    const std::string o = kOverlay;
    return "o=$(cmd overlay list 2>/dev/null); case \"$o\" in *\"[x] " + o + "\"*) cmd overlay disable " + o +
           " >/dev/null 2>&1 && echo van-cutout:disabled || echo van-cutout:failed;; *\"]\"*) "
           "echo van-cutout:off;; *) echo van-cutout:wait;; esac";
}

Answer answer(const std::string& output)
{
    if (output.find("van-cutout:disabled") != std::string::npos) return Answer::Disabled;
    if (output.find("van-cutout:off") != std::string::npos) return Answer::Off;
    if (output.find("van-cutout:failed") != std::string::npos) return Answer::Failed;
    return Answer::NotYet;
}

}  // namespace van::runtime::android::cutout
