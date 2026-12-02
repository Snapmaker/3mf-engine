// Hand-written scanners (internal) — replacing std::regex (MSVC does not
// support negative lookbehind (?<!/), and ECMAScript syntax diverges; these
// patterns are simple enough that hand-writing is more controllable and
// corpus-testable).
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace u1c::scan {

/** @return A fully parsed decimal or non-finite token; rejects whitespace, leading plus, hex, and overflow. */
std::optional<double> decimal_number(std::string_view s);

// First match of (\d+(?:\.\d+)?)\s*<unit> (IGNORECASE optional), returns the
// number's original text. Covers "0.20mm" in suggest_for and "0.4 nozzle" in
// detect_nozzle.
std::optional<std::string> number_unit(std::string_view s, std::string_view unit,
                                       bool ignore_case = false);

// Full match of ^<family>\s*\((\d+(?:\.\d+)?)\s*nozzle\)$ (machine_presets variant names)
std::optional<std::string> family_nozzle(std::string_view name, std::string_view family);

// Strips the \s\d+(?:\.\d+)?\s*nozzle$ tail (presets.strip_nozzle_suffix)
std::string strip_nozzle_suffix(std::string_view name);

// Contains any of the substrings (used to filter out special profiles such as Support|Breakaway|Benchy)
bool contains_any(std::string_view s, const std::initializer_list<std::string_view>& subs);

// ^\d (process tiers: names starting with a layer height)
bool starts_with_digit(std::string_view s);

}  // namespace u1c::scan
