// SPDX-License-Identifier: GPL-2.0-or-later
//
// Readers for the small text files in an image archive: build.prop,
// source.properties, advancedFeatures.ini and VerifiedBootParams.textproto.
#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace van::images::props {

// "key=value" lines; '#' comments; the last assignment wins.
std::map<std::string, std::string> parse_build_prop(std::string_view text);

// Java properties as written by the SDK: "key=value" or "key: value", '#' and
// '!' comments, backslash escapes and line continuations.
std::map<std::string, std::string> parse_properties(std::string_view text);

// "Name = on|off" lines; returns the names that are on, in file order.
std::vector<std::string> parse_advanced_features(std::string_view text);

// param: "androidboot.vbmeta.size=6784" lines. Returns the androidboot.*
// parameters by full key.
std::map<std::string, std::string> parse_verified_boot_params(std::string_view text);

} // namespace van::images::props
