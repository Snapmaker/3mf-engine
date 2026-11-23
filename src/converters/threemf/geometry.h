// Geometry relocation (after a machine switch, per-plate translation clamping
// of out-of-bounds models into the new bed).
// Parsing uses pugixml (read-only); the write path is transform string surgery
// (no XML serialization involved).
#pragma once

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::geo {

using Bed = std::array<double, 4>;  // (minx, miny, maxx, maxy)

// printable_area polygon -> axis-aligned bounding box; nullopt if no valid points
std::optional<Bed> parse_printable_bbox(const Json& cfg);

// printable_height -> float; nullopt if missing/illegal
std::optional<double> parse_printable_height(const Json& cfg);

// Authoritative plate membership from model_settings.config
struct Memberships {
  // (objectid, 0-based instance ordinal) -> plate id; items with the same
  // objectid inside build are counted by order of appearance
  std::map<std::pair<std::string, int>, std::string> members;
  std::vector<std::string> plate_ids;  // all plate ids incl. empty ones, first-seen order
};
// No plate section or parse failure -> value nullopt (caller falls back to
// geometry clustering); non-integer instance_id -> err (Parse)
Result<std::optional<Memberships>> plate_memberships(const std::optional<std::string>& xml);

// Cross-file geometry loader: relative path inside the 3mf (leading / already
// stripped) -> text; missing file -> nullopt
using Loader = std::function<std::optional<std::string>(const std::string&)>;

using ModelReader = std::function<Result<std::string_view>(std::string_view)>;

/** @brief Per-item world offsets and per-plate grid offsets computed from source geometry. */
struct Placement {
  std::vector<std::optional<std::pair<double, double>>> item_deltas;
  std::vector<std::array<double, 2>> plate_grid_shifts;
  Json info;
};

/** @return Placement computed from the root model and its referenced models. */
Result<Placement> analyze_placement(std::string_view model_xml, const std::optional<Bed>& src_bed, const Bed& dst_bed,
                                    const ModelReader& reader, const std::optional<Memberships>& memberships);

/** @return Root model XML with the analyzed build-item transforms applied. */
std::string apply_placement(const std::string& model_xml, const Placement& placement);

// Main per-plate translation-clamping flow. Returns (rewritten model_xml,
// report info dict) on success; returns the XML unchanged on illegal XML / no
// item and explains in info.note (not an error); bad vertices in the root
// file -> err (Parse). plate_grid_shifts (optional), parallel to info.plates:
// add to a plate's world delta to get its plate-local delta.
Result<std::pair<std::string, Json>> relocate_plates(const std::string& model_xml,
                                             const std::optional<Bed>& src_bed, const Bed& dst_bed,
                                             const Loader& loader = nullptr,
                                             const std::optional<Memberships>& memberships =
                                                 std::nullopt,
                                             std::vector<std::array<double, 2>>* plate_grid_shifts =
                                                 nullptr);

}  // namespace u1c::geo
