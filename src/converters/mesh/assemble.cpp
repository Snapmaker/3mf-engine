// Assembly core (conv::detail): a Scene scene-tree assembly request (assets
// asset table + nodes top-level forest) -> Orca project 3MF (steps 3-9:
// settings parsing -> template/rules loading -> project_settings assembly ->
// per-asset object files -> object group expansion / plate-center relocation
// / main document -> packaging -> report). Upstream entry points: stl/stl.cpp
// (manifest file version + in-memory bytes version), mesh/mesh.cpp (in-memory
// indexed meshes), glb/glb.cpp and threemf/generic.cpp (build the scene tree
// directly); the data model and shared validation leaves are in assemble.h.
//
// Output structure (aligned with the multi-part object format of the
// Bambu/Orca exporter bbs_3mf.cpp):
// - Each root assembly -> one object on the plate: one container <object> in
//   3dmodel.model (multiple <component p:path> pointing at the part mesh
//   files, component transform = the assembly chain's accumulated
//   placement), one <item> in build; models not in any assembly each become
//   a single-part object. Inside a part mesh file, <object id> = the
//   globally unique vid (component objectid and model_settings <part id>
//   correspond to it -- Orca matches volume metadata on this);
// - Placement: object group world bounding-box center -> the printable_area
//   plate center (XY translation only, same semantics as Orca's
//   machine-switch center_plate / the migration pipeline's geometry
//   relocation), Z kept as-is; the translation goes into the item/assemble
//   transform (mesh vertices stay in world coordinates; the parts' relative
//   relationships are carried by the component transform). With multiple
//   plates (manifest plate field, 1..K contiguous), each plate's groups are
//   centered independently onto their plate region of Orca's virtual plate
//   grid (columns +X, rows -Y, pitch = bed size x 1.2, same as
//   geo::kPlateGapRatio), and model_settings writes one <plate> block per
//   plate (plater_id + model_instance membership = the authoritative plate
//   assignment); when all groups are on plate 1 / plate is unset, output is
//   byte-for-byte identical to the single-plate path;
// - Metadata/model_settings.config: per-object name + extruder (1-based;
//   Orca 0 = default, gets fallen back), multi-part objects write extruder
//   per part (Orca semantics: a single-volume object's part-level extruder
//   is wiped on load, only effective for multi-part) + matrix (4x4
//   column-vector convention = transposed mapping of m12); per-node property
//   lands in the same file -- object level into the <object> block, part
//   level into the <part> block (<metadata key value>, all strings, sparse,
//   key domain = role-less keys of the process whitelist, table-level
//   validation in step 3.5) + plate/assemble instance tables;
// - Metadata/project_settings.config: template -> machine chain -> process
//   chain -> layer-height default write -> flat process-key overrides (fully
//   table-driven, layer_height is an ordinary process key too) -> filament
//   segments (model colors deduped -> chosen preset slots) ->
//   different_settings_to_system, same order and same batch of public
//   interfaces as the migration pipeline's convert() (mpres/ppres/fil/pipe).
// - The output archive carries zero template zip entries directly: the OPC
//   skeleton ([Content_Types].xml / root .rels) are generated constants; the
//   template's empty-plate thumbnail and the slice_info stub are not carried
//   (Orca regenerates them itself on save/slice); the template 3mf is only
//   read as the configuration baseline. The source Core thumbnail (unique
//   to the generic 3MF path) is migrated byte-for-byte as
//   Metadata/plate_1.png + the model_settings thumbnail_file key.
// - Write-side split: the object files' mesh bodies are encoded directly
//   (bulk vertices/triangles, a performance-critical face); the main
//   document / object rels / model_settings go through pugixml (escaping
//   and well-formedness guaranteed by the library; on the attribute face '
//   and > are not escaped, control characters are written as numeric
//   references).
//
// 3MF hard-constraint touchpoints: v1/v2/v3 MUST be pairwise distinct ->
// degenerate triangles are dropped after welding and counted into the
// report; transform row-vector convention p' = p*M, 4x3 row-major, last row
// translation; component/item always carry a transform (aligned with
// Bambu's write-out style). Vertices %.9g (a float32 round-trips exactly;
// aligned with Orca's coordinate write-out precision).
//
// p:UUID determinism: FNV-1a-128 (manifest-derived seed, version 8/variant
// bits) -- the same manifest produces byte-identical output across the
// pyd/CLI/DLL channels (the premise of e2e comparing unpacked bytes).
//
// Asset prerequisites: assembly depends on templates/presets/rules; call
// u1c::init(repo root) first (otherwise ErrKind::Init). Memory: upstream
// streams meshes per model; object-file XML and zip compression live on the
// heap as a whole -- for inputs of hundreds of MB, the peak is about 2.5x
// the total input.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>  // _umul128 (128-bit multiplication, see umul128 below)
#endif

#include "converters/mesh/assemble.h"

#include "components/config_modifier/config_modifier.h"
#include "components/config_modifier/filament.h"
#include "components/config_modifier/migrate.h"
#include "components/preset_reader/machine_presets.h"
#include "components/preset_reader/override_fields.h"
#include "components/preset_reader/presets.h"
#include "components/preset_reader/process_presets.h"
#include "components/preset_reader/rules.h"
#include "base/threemf.h"
#include "components/template_gen/template_gen.h"
#include "pugixml.hpp"
#include "u1c/error.hpp"
#include "util/fmt.h"
#include "util/scan.h"
#include "util/text.h"

namespace u1c::conv::detail {
namespace {

using fmt::jget;      // formerly local copies, converged into util
using text::join;     // same as above

// Row-vector 12-element composition mul12 is in assemble.h (shared with the
// generic front end; promoted from this anonymous namespace into a header
// inline).

// 12 numbers joined by spaces (%g 6 digits, matching Orca's export
// convention); floating-point residue after composition (|v| < 1e-10) zeroed
// so the identity matrix keeps the tidy "1 0 0 0 1 0 0 0 1 0 0 0" form.
std::string fmt12(const double m[12]) {
  std::string out;
  out.reserve(96);
  for (int i = 0; i < 12; ++i) {
    if (i) out += ' ';
    double v = m[i];
    if (std::fabs(v) < 1e-10) v = 0;
    out += fmt::g(v);
  }
  return out;
}

constexpr double kIdent12[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};

// Vertex coordinates %.9g: a float32 source value round-trips exactly with
// 9 significant decimal digits (same convention as Orca)
std::string fmt9g(float v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.9g", static_cast<double>(v));
  return buf;
}

// Row-vector m12 (last row translation) -> the 16 numbers of the
// model_settings part matrix (column-vector 4x4 row-major string = transposed
// mapping of m12, translation lands at positions 3/7/11; Orca
// transform3d_from_string)
std::string fmt_mat16(const double m[12]) {
  const int ix[16] = {0, 3, 6, 9, 1, 4, 7, 10, 2, 5, 8, 11, -1, -1, -1, -1};
  std::string out;
  out.reserve(96);
  for (int i = 0; i < 16; ++i) {
    if (i) out += ' ';
    if (ix[i] < 0) {
      out += (i == 15 ? '1' : '0');
      continue;
    }
    double v = m[ix[i]];
    if (std::fabs(v) < 1e-10) v = 0;
    out += fmt::g(v);
  }
  return out;
}

// ---- Deterministic p:UUID (FNV-1a-128 + version 8/variant bits; stability only, no cryptography) ----

/** @return Low product bits; writes high bits using intrinsics or portable 32-bit partial products. */
inline uint64_t umul128(uint64_t a, uint64_t b, uint64_t* hi) {
#if defined(_MSC_VER) && defined(_M_X64)
  return _umul128(a, b, hi);
#elif defined(__SIZEOF_INT128__)
  const unsigned __int128 r = static_cast<unsigned __int128>(a) * b;
  *hi = static_cast<uint64_t>(r >> 64);
  return static_cast<uint64_t>(r);
#else
  const uint64_t a0 = static_cast<uint32_t>(a), a1 = a >> 32;
  const uint64_t b0 = static_cast<uint32_t>(b), b1 = b >> 32;
  const uint64_t low = a0 * b0;
  const uint64_t middle = a1 * b0 + (low >> 32);
  const uint64_t carry = a0 * b1 + static_cast<uint32_t>(middle);
  *hi = a1 * b1 + (middle >> 32) + (carry >> 32);
  return (carry << 32) | static_cast<uint32_t>(low);
#endif
}

std::string uuid_of(const std::string& seed) {
  uint64_t h_hi = 0x6c62272e07bb0142ULL, h_lo = 0x62b821756295c58dULL;
  constexpr uint64_t p_hi = 0x0000000001000000ULL, p_lo = 0x000000000000013bULL;
  for (unsigned char c : seed) {
    h_lo ^= c;  // FNV-1a: xor first, then multiply
    uint64_t t_hi = 0, dummy = 0, cross = 0;
    uint64_t lo = umul128(h_lo, p_lo, &t_hi);
    cross += umul128(h_lo, p_hi, &dummy);  // return value = contribution to the high 64 bits
    cross += umul128(h_hi, p_lo, &dummy);
    h_lo = lo;
    h_hi = t_hi + cross;  // unsigned wrap-around = drop carries >=2^128
  }
  uint8_t b[16];
  std::memcpy(b, &h_hi, 8);
  std::memcpy(b + 8, &h_lo, 8);
  b[6] = static_cast<uint8_t>((b[6] & 0x0f) | 0x80);  // version 8 (custom naming hash)
  b[8] = static_cast<uint8_t>((b[8] & 0x3f) | 0x80);  // variant 10xx
  static const char* hex = "0123456789abcdef";
  std::string out;
  out.reserve(36);
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) out += '-';
    out += hex[b[i] >> 4];
    out += hex[b[i] & 0xf];
  }
  return out;
}

}  // namespace

namespace {  // (continued)

// ---- settings resolution (reuses the kernel preset tables; touching assets -> requires u1c::init) ----------------

struct ResolvedSettings {
  mpres::MachinePreset machine;
  const ppres::ProcessPreset* process = nullptr;
  std::string filament_id;
};

Result<ResolvedSettings> resolve_settings(const Settings& s,
                                          std::vector<std::string>& warnings) {
  ResolvedSettings out;

  // Nozzle diameter tier -> machine variant (validate first, then exact
  // match; no "nearest fallback" path)
  std::string nozzle = mpres::norm_nozzle(s.nozzle);
  auto nozzles_result = mpres::variant_nozzles();
  if (!nozzles_result) {
    return fail(nozzles_result.error());
  }
  auto nozzles = std::move(nozzles_result).value();
  if (nozzle.empty() || std::find(nozzles.begin(), nozzles.end(), nozzle) == nozzles.end()) {
    return fail(u1c::ErrorCode::InvalidOptionValue, "manifest settings.nozzle: unknown nozzle diameter " + s.nozzle +
                                                        " (options: " + join("/", nozzles) + ")");
  }
  auto machine = mpres::variant_for_nozzle(nozzle);
  if (!machine) {
    return fail(machine.error());
  }
  out.machine = std::move(machine).value();

  // Process preset: an explicit one is looked up strictly within that
  // machine's tier; the default first tries "0.20mm Standard@machine"
  // (exists only for the 0.4 variant), falling back to the machine's
  // default_print_profile with a warning
  if (!s.process_preset.empty()) {
    auto process_result_1 = ppres::require_preset(s.process_preset, out.machine.id);
    if (!process_result_1) {
      return fail(process_result_1.error());
    }
    out.process = process_result_1.value();

  } else {
    auto process_result_2 = ppres::lookup("0.20mm Standard @" + out.machine.id, out.machine.id);
    if (!process_result_2) {
      return fail(process_result_2.error());
    }
    out.process = process_result_2.value();
    if (!out.process) {
      auto process_result_3 = ppres::lookup(out.machine.default_print_profile, out.machine.id);
      if (!process_result_3) {
        return fail(process_result_3.error());
      }
      out.process = process_result_3.value();
      if (out.process)
        warnings.push_back("machine " + out.machine.id + " has no '0.20mm Standard' profile, falling back to default profile " +
                           out.machine.default_print_profile);
    }
  }
  if (!out.process) {
    return fail(u1c::ErrorCode::RequiredProcessPresetMissing,
                "manifest settings.process_preset: machine " + out.machine.id +
                    " has no usable process preset (preset snapshot abnormal)");
  }

  // Filament preset: when incompatible with the machine, mirror the fallback
  // chain of fil::preset_for steps 2/3 -- step 2: the same-family nozzle
  // variant (same canonical name with the nozzle suffix removed, or further
  // qualified with a machine prefix: the nozzle variant of the base name
  // "Generic PLA" is called "Generic PLA @U1 0.6 nozzle", canonical name adds
  // "@U1"); step 3: a compatible preset in the same category (dropping the
  // special Support/Breakaway/Benchy entries, Snapmaker brand preferred); if
  // still none, keep the original preset's parameters (step 4, same
  // semantics)
  const std::string filament_id = s.filament_preset.value_or("Generic PLA");
  auto fp_result = presets::find_fil_preset(filament_id);
  if (!fp_result) {
    return fail(fp_result.error());
  }
  const presets::FilamentPreset* fp = fp_result.value();
  if (!fp) {
    if (s.filament_preset) {
      return fail(u1c::ErrorCode::UnknownFilamentPreset,
                  "manifest settings.filament_preset: unknown filament preset: " + filament_id);
    }
    // Some snapshots publish Generic PLA only under nozzle-qualified IDs.
    auto compatible = presets::resolve_compatible(filament_id, out.machine.id);
    if (!compatible) {
      return fail(compatible.error());
    }
    if (!compatible.value()) {
      return fail(u1c::ErrorCode::NoCompatibleFilamentPreset,
                  "no compatible default Generic PLA preset for " + out.machine.id);
    }
    out.filament_id = *compatible.value();
    return out;
  }
  out.filament_id = fp->id;
  auto compat_with = [&](const presets::FilamentPreset& p) {
    return std::find(p.compatible_printers.begin(), p.compatible_printers.end(),
                     out.machine.id) != p.compatible_printers.end();
  };
  if (!compat_with(*fp)) {
    // Step 2: the same-family nozzle variant (resolution shared with the 3mf
    // path; family semantics see presets::resolve_compatible)
    auto sibling = presets::resolve_compatible(fp->id, out.machine.id);
    if (!sibling) {
      return fail(sibling.error());
    }
    if (const std::optional<std::string>& sib = sibling.value()) {
      out.filament_id = *sib;
      warnings.push_back("preset " + fp->id + " is incompatible with " + out.machine.id +
                         ", switching to the same-family nozzle variant " + *sib);
    } else {
      // Step 3: a compatible preset in the same category (drop the special
      // Support/Breakaway/Benchy entries, Snapmaker brand preferred)
      std::vector<std::string> cands;
      auto candidates_result_1 = presets::fil_presets();
      if (!candidates_result_1) {
        return fail(candidates_result_1.error());
      }
      for (const auto& p : *candidates_result_1.value()) {
        if (p.category == fp->category && compat_with(p) &&
            !scan::contains_any(p.id, {"Support", "Breakaway", "Benchy"}))
          cands.push_back(p.id);
      }
      std::sort(cands.begin(), cands.end());
      if (!cands.empty()) {
        std::vector<std::string> branded;
        for (const std::string& c : cands)
          if (c.rfind("Snapmaker", 0) == 0) branded.push_back(c);
        out.filament_id = branded.empty() ? cands[0] : branded[0];
        warnings.push_back("preset " + fp->id + " is incompatible with " + out.machine.id +
                           ", switching to the compatible preset " + out.filament_id + " in the same category");
      }
    }
  }

  return out;
}

// ---- XML generation ----------------------------------------------------------------
// Write-side split: mesh bodies (the object files' bulk vertex/triangle
// data) stay directly encoded -- DOM node overhead plus tree+string double
// residency is not viable; configuration-face XML (main document/rels/
// model_settings) goes through pugixml, with escaping and well-formedness
// guaranteed by the library. The escaping differences (on the attribute
// face ' and > are not escaped; control characters are written as numeric
// references) are the new, semantically equivalent baseline.

// Escape for the hand-written paths only (the object-file envelope's unit --
// a whitelisted enum, escaping is purely defensive; the configuration face
// is already covered by pugixml escaping)
std::string xml_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      case '\'': out += "&apos;"; break;
      default: out += c;
    }
  }
  return out;
}

struct XmlStringWriter : pugi::xml_writer {
  std::string result;
  void write(const void* data, size_t size) override {
    result.append(static_cast<const char*>(data), size);
  }
};

// Declaration node (always created: without one, save auto-appends a
// default declaration lacking encoding)
void append_declaration(pugi::xml_document& doc) {
  pugi::xml_node decl = doc.append_child(pugi::node_declaration);
  decl.set_name("xml");
  decl.append_attribute("version") = "1.0";
  decl.append_attribute("encoding") = "UTF-8";
}

/**
 * Serialize + normalize two aspects of the form.
 * @param doc         the built document (must contain a declaration node)
 * @param indent      per-level indent string (main document " ", rels/ms "  ", matching the existing hand-written forms)
 * @param trailing_nl keep/strip the newline after the root closing tag (rels matches the template's no trailing newline)
 * @return XML text (UTF-8)
 * Normalization 1: self-closing " />"->"/>" -- only touches the end of an
 * attribute list (previous character is '"'): pugixml does not escape '>'
 * inside attribute values (chartypex classifies '>' into the pcdata escape
 * set only), and a global replace of the literal " />" would corrupt setting
 * values; normalization 2: format_indent always appends \n after the root
 * closing tag; the no-trailing-newline form is stripped here.
 */
std::string to_xml(const pugi::xml_document& doc, const char* indent, bool trailing_nl) {
  XmlStringWriter w;
  doc.save(w, indent, pugi::format_default, pugi::encoding_utf8);
  std::string& s = w.result;
  for (size_t p = s.find("\" />"); p != std::string::npos; p = s.find("\" />", p))
    s.replace(p + 1, 3, "/>");
  if (!trailing_nl && !s.empty() && s.back() == '\n') s.pop_back();
  return std::move(s);
}

// Attribute attach convenience (values copied in as UTF-8; attribute order = attach order)
inline void set_attr(pugi::xml_node n, const char* name, const std::string& value) {
  n.append_attribute(name).set_value(value.c_str());
}

void append_vertex(std::string& xml, float x, float y, float z) {
  xml += "     <vertex x=\"";
  xml += fmt9g(x);
  xml += "\" y=\"";
  xml += fmt9g(y);
  xml += "\" z=\"";
  xml += fmt9g(z);
  xml += "\"/>\n";
}

// Root open tag of the object files' <model> (core+p, matching the
// template; the same-shaped open tag of the configuration-face main
// document is produced by build_main_xml's attribute attaching)
const char* kModelOpenFmt =
    "<model unit=\"{UNIT}\" xml:lang=\"en-US\""
    " xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\""
    " xmlns:p=\"http://schemas.microsoft.com/3dmanufacturing/production/2015/06\""
    " requiredextensions=\"p\">\n";

std::string model_open(const std::string& unit) {
  std::string s = kModelOpenFmt;
  size_t pos = s.find("{UNIT}");
  if (pos != std::string::npos) s.replace(pos, 6, xml_escape(unit));
  return s;
}

// Object display name (used by Orca's object list): the manifest name minus
// the .stl suffix (consistent with Orca's STL import); on the in-memory
// mesh path the name is already the display name (no-suffix convention)
std::string display_name_of(const std::string& name) {
  return ends_with(name, ".stl") ? name.substr(0, name.size() - 4) : name;
}

// Object file stem: sanitized display name (path separators -> _, since
// name may be a relative-path form containing /); collisions resolved with
// _2/_3 (only path-shaped names can collide)
std::string stem_of(const std::string& display, std::map<std::string, int>& used) {
  std::string stem;
  stem.reserve(display.size());
  for (char c : display)
    stem += (c == '/' || c == '\\' || c == ':') ? '_' : c;
  auto it = used.find(stem);
  if (it == used.end()) {
    used.emplace(stem, 1);
    return stem;
  }
  // Generated names enter the pool: later literal same-name assets no longer
  // collide with generated names (a collision would make the same object
  // path overwrite another's mesh)
  for (;;) {
    std::string cand = stem + "_" + std::to_string(++it->second);
    if (used.find(cand) == used.end()) {
      used.emplace(cand, 1);
      return cand;
    }
  }
}

// ---- Scene tree semantics (plate-number effectiveness surface) + top-level object group expansion ----------------------------------

// Product of check_scene's preorder walk: the group slot table (preorder =
// container object id/UUID/report order) and the asset reference face.
// Structural validation such as name uniqueness/reference domain/depth lives
// in the upstream synthesis layer (scene_from_nodes or the front ends'
// direct-build phase); this carries only the core's consumption face.
struct TreeInfo {
  struct GroupSlot {
    std::string name;
    int plate = 0;
    bool top = false;  // top-level group (root assembly); false = nested (plate ineffective surface)
    bool has_property = false;  // node property non-empty (nested position = property ineffective surface)
  };
  std::vector<GroupSlot> groups;  // all group nodes (nested included), preorder
  std::vector<bool> in_group;     // whether an asset is referenced by a group (group-owned included)
  std::vector<int> member_plate;  // asset <- plate of the last referencing leaf (last write wins per slot)
  std::vector<int> top_plate;     // asset <- top-level leaf plate (effective position for standalone models)
  // v1 declare_parent face (consumed when emit_parent_warnings): member
  // reference order (group slot -> asset index, group-owned first, the rest
  // in child order) + each asset's first referencing group slot (preorder
  // first-seen wins)
  std::vector<std::vector<size_t>> member_refs;
  std::vector<size_t> first_group;
};

// Plate-number effectiveness surface (top-level leaves/groups only) plus
// 1..K contiguity and "ineffective" warnings -- message text/order
// verbatim-identical to v1 check_semantics (the parent-consistency family
// ordered by slot then child, the member family by asset, the nested family
// by slot again; contiguity errors go through bad() with the manifest
// prefix = the shared anchor for all front ends).
Result<TreeInfo> check_scene(const Scene& sc, std::vector<std::string>& warnings) {
  constexpr size_t kNoGroup = static_cast<size_t>(-1);
  TreeInfo info;
  info.in_group.assign(sc.assets.size(), false);
  info.member_plate.assign(sc.assets.size(), 0);
  info.top_plate.assign(sc.assets.size(), 0);
  info.first_group.assign(sc.assets.size(), kNoGroup);
  std::function<void(const TreeNode&, bool, size_t)> walk =
      [&](const TreeNode& n, bool top, size_t slot) {
    if (n.children.empty()) {  // leaf: top-level position = effective position of the standalone model; in-group = member reference
      if (!n.resource) return;  // defensive: empty leaves are already rejected by the upstream synthesis layer
      if (top) {
        info.top_plate[*n.resource] = n.plate;
      } else {
        info.in_group[*n.resource] = true;
        info.member_plate[*n.resource] = n.plate;
        info.member_refs[slot].push_back(*n.resource);
        if (info.first_group[*n.resource] == kNoGroup)
          info.first_group[*n.resource] = slot;  // first declaration wins (v1 declare_parent)
      }
      return;
    }
    size_t own = info.groups.size();
    info.groups.push_back(TreeInfo::GroupSlot{n.name, n.plate, top, !n.property.empty()});
    info.member_refs.emplace_back();
    if (n.resource) {  // group-owned = member reference (v1 first-child position: the identity part sits first among children)
      info.in_group[*n.resource] = true;
      info.member_refs[own].push_back(*n.resource);
      if (info.first_group[*n.resource] == kNoGroup)
        info.first_group[*n.resource] = own;
    }
    for (const TreeNode& c : n.children) walk(c, false, own);
  };
  for (const TreeNode& n : sc.nodes) walk(n, true, kNoGroup);
  // Parent-consistency warnings (same message text/order as v1
  // check_semantics: slot order x child order, warning each reference
  // outside the first-declared group) -- gated by emit_parent_warnings (the
  // v1 output fidelity face)
  if (sc.emit_parent_warnings)
    for (size_t g = 0; g < info.groups.size(); ++g)
      for (size_t r : info.member_refs[g])
        if (info.first_group[r] != g)
          warnings.push_back("model " + sc.assets[r].name + " appears in the children of assembly '" +
                             info.groups[g].name +
                             "' but does not declare the corresponding parent; children take precedence");
  for (size_t i = 0; i < sc.assets.size(); ++i)
    if (info.in_group[i] && info.member_plate[i] > 0)
      warnings.push_back("models[" + std::to_string(i) + "] (" + sc.assets[i].name +
                         ") is an assembly member; plate has no effect (plate assignment is decided by the root assembly)");
  for (size_t i = 0; i < info.groups.size(); ++i)
    if (!info.groups[i].top && info.groups[i].plate > 0)
      warnings.push_back("assemblies[" + std::to_string(i) + "] (" + info.groups[i].name +
                         ") is a nested assembly; plate has no effect (plate assignment is decided by the root assembly)");
  for (size_t i = 0; i < info.groups.size(); ++i)
    if (!info.groups[i].top && info.groups[i].has_property)
      warnings.push_back("assemblies[" + std::to_string(i) + "] (" + info.groups[i].name +
                         ") is a nested assembly; property has no effect (property-level settings attach to the root assembly / in-group leaves)");
  {  // contiguity: effective plates = plates of top-level leaves/groups (unset = 1); when >1 plate, they must be exactly 1..K
    std::vector<int> plates;
    bool any_set = false;
    for (size_t i = 0; i < sc.assets.size(); ++i) {
      if (info.top_plate[i] <= 0) continue;
      any_set = true;
      plates.push_back(info.top_plate[i]);  // top-level leaf and group references are mutually exclusive (rejected by the synthesis layer)
    }
    for (const TreeInfo::GroupSlot& g : info.groups) {
      if (g.plate <= 0) continue;
      any_set = true;
      if (g.top) plates.push_back(g.plate);  // nested positions already warned; not added to the effective plate set
    }
    if (any_set) {  // standalone groups with unset plate count in as implicit plate 1
      for (size_t i = 0; i < sc.assets.size(); ++i)
        if (info.top_plate[i] <= 0 && !info.in_group[i]) plates.push_back(1);
      for (const TreeInfo::GroupSlot& g : info.groups)
        if (g.plate <= 0 && g.top) plates.push_back(1);
      std::sort(plates.begin(), plates.end());
      plates.erase(std::unique(plates.begin(), plates.end()), plates.end());
      if (static_cast<int>(plates.size()) != plates.back()) {
        std::string list;
        for (int p : plates) {
          if (!list.empty()) list += ',';
          list += std::to_string(p);
        }
        return bad("plate", u1c::ErrorCode::InvalidSceneStructure,
                   "plate numbers must be contiguous starting from 1 (current: " + list + ")");
      }
    }
  }
  return info;
}

struct PartPlace {
  size_t model_ix;
  int instance_id;   // which instance of the asset (0-based, incremented across groups; used by report/UUID)
  double m[12];      // world placement (assembly-chain accumulated, row-vector)
  Json property = Json::object();  // part-level property (from the in-group leaf node; the group-owned asset's
                                  // identity first part is always empty -- the group's property goes to object level)
};

struct ObjectGroup {
  bool is_assembly = false;
  size_t asm_ix = static_cast<size_t>(-1);    // is_assembly: group slot index (preorder)
  size_t model_ix = static_cast<size_t>(-1);  // standalone asset: index into assets
  Json property = Json::object();  // object-level property (carried by the root group / top-level leaf node)
  std::vector<PartPlace> parts;
};

// Leaf model world transform = p*X(leaf)*X(parent group)*...*X(top-level
// group) (row-vector, leaf first then parents -- tree-edge semantics: a
// nested group's xf is its incoming-edge transform; the group itself adds
// nothing more). Assets not in any group each become a single-part object
// (asset order, always after all root groups; assets referenced by no node
// = identity transform, v1 flat semantics). An asset referenced by multiple
// groups yields one part instance per container; a group-owned asset = an
// identity-transform first part (the identity matrix is still multiplied
// through the ancestor chain). Group slot numbers = preorder (same order as
// check_scene's slot filling; used for report echo/container id/UUID
// derivation).
std::vector<ObjectGroup> expand_scene(const Scene& sc, const TreeInfo& info) {
  std::vector<ObjectGroup> groups;
  std::map<size_t, int> instance_counter;  // asset index -> instance count used
  auto take_instance = [&](size_t ix) { return instance_counter[ix]++; };
  size_t slot = 0;  // group slot cursor (occupied on group entry, preorder)
  std::vector<const TreeNode*> top_node(sc.assets.size(), nullptr);
  std::function<void(const TreeNode&, const double*, ObjectGroup&)> emit_group;
  std::function<void(const TreeNode&, const double*, ObjectGroup&)> emit_child =
      [&](const TreeNode& n, const double* suffix, ObjectGroup& g) {
        double own[12], next[12];
        n.xf.mat12(own);
        mul12(own, suffix, next);  // this level: own * ancestors
        if (n.children.empty()) {
          if (!n.resource) return;  // a leaf without an asset places no part (same treatment in check_scene)
          PartPlace p{*n.resource, take_instance(*n.resource), {}, n.property};
          std::memcpy(p.m, next, sizeof p.m);
          g.parts.push_back(p);
          return;
        }
        ++slot;  // nested group entering, occupies a slot
        emit_group(n, next, g);
      };
  emit_group = [&](const TreeNode& n, const double* suffix, ObjectGroup& g) {
    if (n.resource) {  // group with its own asset: identity-transform first part (the identity matrix is still multiplied through the ancestor chain)
      double ident[12], pm[12];
      Xf{}.mat12(ident);
      mul12(ident, suffix, pm);
      PartPlace p{*n.resource, take_instance(*n.resource), {}};
      std::memcpy(p.m, pm, sizeof p.m);
      g.parts.push_back(p);
    }
    for (const TreeNode& c : n.children) emit_child(c, suffix, g);
  };
  for (const TreeNode& n : sc.nodes) {
    if (n.children.empty()) {  // top-level leaf: standalone asset transform (uniformly collected in asset order, see below)
      if (n.resource) top_node[*n.resource] = &n;
      continue;
    }
    ObjectGroup g;
    g.is_assembly = true;
    g.asm_ix = slot++;  // root group takes its slot first, the subtree keeps taking slots recursively (preorder)
    g.property = n.property;  // root group node property = object level
    double ax[12];
    n.xf.mat12(ax);  // root group's own xf taken directly (no identity multiply; bit-level aligned with v1)
    emit_group(n, ax, g);
    if (!g.parts.empty()) groups.push_back(std::move(g));
  }
  for (size_t i = 0; i < sc.assets.size(); ++i) {  // assets not in any group placed directly
    if (info.in_group[i]) continue;
    ObjectGroup g;
    g.model_ix = i;
    if (top_node[i]) g.property = top_node[i]->property;  // top-level leaf property = object level
    double mx[12];
    if (top_node[i])
      top_node[i]->xf.mat12(mx);  // top-level leaf = the standalone model's own transform
    else
      std::memcpy(mx, kIdent12, sizeof mx);  // referenced by no node = identity (flat semantics)
    PartPlace p{i, take_instance(i), {}};
    std::memcpy(p.m, mx, sizeof p.m);
    g.parts.push_back(p);
    groups.push_back(std::move(g));
  }
  return groups;
}

// ---- Object file generation (mesh bodies encoded directly) --------------------------------------------

// Face-paint side input of build_object_xml: tri carries per kept-triangle
// palette indices (AssetEntry.tri_paint), lut maps palette index -> 1-based
// output filament slot; triangles whose slot equals default_slot omit the
// attribute (Orca state 0 = follow the part's extruder -- byte-stable and
// smaller than writing every triangle).
struct ObjectPaint {
  const std::vector<uint8_t>* tri = nullptr;
  const std::vector<int>* lut = nullptr;  // palette index -> 1-based output slot
  uint8_t default_slot = 0;
};

/**
 * Object file 3D/Objects/<stem>.model: single-asset mesh body.
 * @param vid part object id (globally unique; component objectid / model_settings part id
 *            correspond to it -- Orca matches volume metadata on this)
 * @param paint face-paint side input; nullptr = unpainted (old byte form)
 * @return XML text (hand-written form: 1-space indent per level, vertices %.9g, trailing newline)
 */
std::string build_object_xml(const AssetEntry& mo, const ParsedStl& ps,
                             const std::string& unit, size_t vid,
                             const ObjectPaint* paint = nullptr) {
  const Mesh& mesh = ps.mesh;
  size_t nt = mesh.idx.size() / 3;
  std::string xml;
  xml.reserve(512 + mesh.pos.size() / 3 * 64 + nt * 40);
  xml += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  xml += model_open(unit);
  xml += " <metadata name=\"Snapmaker_Orca:3mfVersion\">1</metadata>\n";
  xml += " <resources>\n  <object id=\"" + std::to_string(vid) + "\" p:UUID=\"";
  xml += uuid_of("u1c/stl/1/mesh/" + mo.name);
  xml += "\" type=\"model\">\n   <mesh>\n    <vertices>\n";
  const float* p = mesh.pos.data();
  size_t nv = mesh.pos.size() / 3;
  for (size_t v = 0; v < nv; ++v, p += 3) append_vertex(xml, p[0], p[1], p[2]);
  xml += "    </vertices>\n    <triangles>\n";
  const uint32_t* t = mesh.idx.data();
  for (size_t k = 0; k < nt; ++k, t += 3) {
    xml += "     <triangle v1=\"" + std::to_string(t[0]) + "\" v2=\"" + std::to_string(t[1]) +
           "\" v3=\"" + std::to_string(t[2]) + "\"";
    if (paint && paint->tri && k < paint->tri->size() &&
        static_cast<size_t>((*paint->tri)[k]) < paint->lut->size()) {
      int slot = (*paint->lut)[(*paint->tri)[k]];
      if (slot != paint->default_slot) {
        std::string code = paint_color_of(slot);
        if (!code.empty()) xml += " paint_color=\"" + code + "\"";
      }
    }
    xml += "/>\n";
  }
  xml += "    </triangles>\n   </mesh>\n  </object>\n </resources>\n <build/>\n</model>\n";
  return xml;
}

// ---- Configuration-face XML generation (pugixml) --------------------------------------------------

/**
 * Main document 3D/3dmodel.model: container objects (components pointing at
 * the part files) + build items, pure structure without bulk geometry.
 * @param item_tf plate-center translation transform string of each group's build/assemble item
 * @return XML text (1-space indent per level, trailing newline)
 */
std::string build_main_xml(const Scene& sc, const std::vector<ObjectGroup>& groups,
                          const TreeInfo& info, const std::vector<std::string>& stems,
                          const std::vector<std::string>& displays,
                          const std::vector<std::string>& item_tf, size_t n) {
  pugi::xml_document doc;
  append_declaration(doc);
  pugi::xml_node model = doc.append_child("model");
  model.append_attribute("unit") = sc.unit.c_str();
  model.append_attribute("xml:lang") = "en-US";
  model.append_attribute("xmlns") = "http://schemas.microsoft.com/3dmanufacturing/core/2015/02";
  model.append_attribute("xmlns:p") = "http://schemas.microsoft.com/3dmanufacturing/production/2015/06";
  model.append_attribute("requiredextensions") = "p";
  // Application/Snapmaker_Orca:3mfVersion carry values, the other 7 keys empty
  // text (empty pcdata attached to keep the open/close form; the key set
  // matches the template, no CreationDate/DesignerUserId/ModificationDate)
  auto add_meta = [&](const char* name, const char* value) {
    pugi::xml_node m = model.append_child("metadata");
    m.append_attribute("name") = name;
    m.append_child(pugi::node_pcdata).set_value(value);
  };
  add_meta("Application", "Snapmaker_Orca-2.4.0");
  add_meta("Snapmaker_Orca:3mfVersion", "1");
  for (const char* k : {"Copyright", "Description", "Designer", "DesignerCover",
                        "License", "Origin", "Title"})
    add_meta(k, "");
  pugi::xml_node resources = model.append_child("resources");
  // Seed dedup: display names can fold ("cube.stl" and "cube" both yield
  // "cube"); on collision append the asset index -- UUID uniqueness (the
  // production extension) is no longer tainted by identical display names;
  // without collision the original seed is kept (golden bytes unchanged)
  std::map<std::string, int> seed_use;
  for (const std::string& d : displays) ++seed_use[d];
  auto obj_seed = [&](size_t model_ix) {
    std::string s = displays[model_ix];
    if (seed_use[s] > 1) s += "#" + std::to_string(model_ix);
    return s;
  };
  for (size_t g = 0; g < groups.size(); ++g) {  // container ids come after the mesh vids (2..2+n-1): 2+n+g
    const ObjectGroup& grp = groups[g];
    std::string seed = grp.is_assembly ? "asm/" + info.groups[grp.asm_ix].name
                                        : obj_seed(grp.model_ix);
    pugi::xml_node obj = resources.append_child("object");
    set_attr(obj, "id", std::to_string(2 + n + g));
    set_attr(obj, "p:UUID", uuid_of("u1c/stl/1/object/" + seed));
    obj.append_attribute("type") = "model";
    pugi::xml_node comps = obj.append_child("components");
    for (const PartPlace& p : grp.parts) {
      pugi::xml_node c = comps.append_child("component");
      set_attr(c, "p:path", "/3D/Objects/" + stems[p.model_ix] + ".model");
      set_attr(c, "objectid", std::to_string(2 + p.model_ix));
      set_attr(c, "p:UUID", uuid_of("u1c/stl/1/component/" + seed + "/" +
                                    sc.assets[p.model_ix].name + "/" +
                                    std::to_string(p.instance_id)));
      set_attr(c, "transform", fmt12(p.m));
    }
  }
  pugi::xml_node build = model.append_child("build");
  set_attr(build, "p:UUID", uuid_of("u1c/stl/1/build"));
  for (size_t g = 0; g < groups.size(); ++g) {
    const ObjectGroup& grp = groups[g];
    std::string seed = grp.is_assembly ? "asm/" + info.groups[grp.asm_ix].name
                                        : obj_seed(grp.model_ix);
    pugi::xml_node item = build.append_child("item");
    set_attr(item, "objectid", std::to_string(2 + n + g));
    set_attr(item, "p:UUID", uuid_of("u1c/stl/1/item/" + seed));
    set_attr(item, "transform", item_tf[g]);
    item.append_attribute("printable") = "1";
  }
  return to_xml(doc, " ", true);
}

/**
 * 3D/_rels/3dmodel.model.rels: relationship table for each object file.
 * @return XML text (1-space indent per level, no trailing newline -- matching the template)
 */
std::string build_rels_xml(const std::vector<std::string>& stems) {
  pugi::xml_document doc;
  append_declaration(doc);
  pugi::xml_node rels = doc.append_child("Relationships");
  rels.append_attribute("xmlns") =
      "http://schemas.openxmlformats.org/package/2006/relationships";
  for (size_t i = 0; i < stems.size(); ++i) {
    pugi::xml_node r = rels.append_child("Relationship");
    set_attr(r, "Target", "/3D/Objects/" + stems[i] + ".model");
    set_attr(r, "Id", "rel-" + std::to_string(i + 1));
    set_attr(r, "Type", "http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel");
  }
  return to_xml(doc, " ", false);
}

// Read-only input aggregate for build_model_settings_xml (products of
// assemble steps 5-7)
struct MsInputs {
  const std::vector<ObjectGroup>& groups;
  const TreeInfo& info;
  const std::vector<std::string>& displays;
  const std::vector<ParsedStl>& parsed;
  const std::vector<int>& src_to_out;       // source color slot -> output slot
  const std::vector<int>& model_color_slot;  // asset -> source color slot
  const std::vector<std::string>& item_tf;   // plate-center translation transform string per group
  const std::vector<int>& group_plate;       // effective plate per group (1-based)
  std::string filament_maps;                 // output slot -> toolhead (1-based) rotation string
  int plate_count = 1;
  size_t n = 0;               // asset count (part id = 2+i, object id = 2+n+g)
  bool has_thumbnail = false;  // source Core thumbnail migrated directly (thumbnail_file written for the main plate only)
};

/**
 * Metadata/model_settings.config: per-object name/extruder/property + per-part
 * name/matrix/extruder/property/mesh_stat + one plate block per plate
 * (model_instance membership = the authoritative plate assignment) + the
 * assemble instance table.
 * @return XML text (2-space indent per level, trailing newline)
 */
std::string build_model_settings_xml(const MsInputs& in) {
  pugi::xml_document doc;
  append_declaration(doc);
  pugi::xml_node config = doc.append_child("config");
  auto kv = [](pugi::xml_node parent, const std::string& key, const std::string& value) {
    pugi::xml_node m = parent.append_child("metadata");
    set_attr(m, "key", key);
    set_attr(m, "value", value);
  };
  for (size_t g = 0; g < in.groups.size(); ++g) {
    const ObjectGroup& grp = in.groups[g];
    std::string gname = grp.is_assembly ? in.info.groups[grp.asm_ix].name
                                         : in.displays[grp.model_ix];
    bool multi = grp.parts.size() > 1;
    int first_ext =
        in.src_to_out[static_cast<size_t>(in.model_color_slot[grp.parts[0].model_ix])] + 1;
    pugi::xml_node obj = config.append_child("object");
    set_attr(obj, "id", std::to_string(2 + in.n + g));
    kv(obj, "name", gname);
    kv(obj, "extruder", std::to_string(first_ext));
    for (auto it = grp.property.begin(); it != grp.property.end(); ++it)  // object-level property
      kv(obj, it.key(), it.value().get_ref<const std::string&>());
    for (const PartPlace& p : grp.parts) {
      size_t i = p.model_ix;
      int ext = in.src_to_out[static_cast<size_t>(in.model_color_slot[i])] + 1;  // 1-based (0 = default)
      pugi::xml_node part = obj.append_child("part");
      set_attr(part, "id", std::to_string(2 + i));
      part.append_attribute("subtype") = "normal_part";
      kv(part, "name", in.displays[i]);
      kv(part, "matrix", fmt_mat16(p.m));
      if (multi)  // single-part objects' part-level extruder is wiped by Orca on load; not written
        kv(part, "extruder", std::to_string(ext));
      for (auto it = p.property.begin(); it != p.property.end(); ++it)  // part-level property
        kv(part, it.key(), it.value().get_ref<const std::string&>());
      pugi::xml_node stat = part.append_child("mesh_stat");
      stat.append_attribute("edges_fixed") = "0";
      set_attr(stat, "degenerate_facets", std::to_string(in.parsed[i].dropped_degenerate));
      stat.append_attribute("facets_removed") = "0";
      stat.append_attribute("facets_reversed") = "0";
      stat.append_attribute("backwards_edges") = "0";
    }
  }
  // Plate blocks written per plate (plater_id ascending); the thumbnail is
  // written only when the source thumbnail is migrated directly (the
  // template's empty-plate preview is not carried); with multiple plates
  // only the main plate (there is only one source image)
  for (int p = 1; p <= in.plate_count; ++p) {
    pugi::xml_node plate = config.append_child("plate");
    kv(plate, "plater_id", std::to_string(p));
    kv(plate, "plater_name", "");
    kv(plate, "locked", "false");
    kv(plate, "filament_map_mode", "Auto For Flush");
    kv(plate, "filament_maps", in.filament_maps);
    if (in.has_thumbnail && p == 1) kv(plate, "thumbnail_file", "Metadata/plate_1.png");
    for (size_t g = 0; g < in.groups.size(); ++g) {
      if (in.group_plate[g] != p) continue;
      pugi::xml_node mi = plate.append_child("model_instance");
      kv(mi, "object_id", std::to_string(2 + in.n + g));
      kv(mi, "instance_id", "0");
      kv(mi, "identify_id", std::to_string(g + 1));
    }
  }
  pugi::xml_node assemble = config.append_child("assemble");
  for (size_t g = 0; g < in.groups.size(); ++g) {
    pugi::xml_node it = assemble.append_child("assemble_item");
    set_attr(it, "object_id", std::to_string(2 + in.n + g));
    it.append_attribute("instance_id") = "0";
    set_attr(it, "transform", in.item_tf[g]);
    it.append_attribute("offset") = "0 0 0";
  }
  return to_xml(doc, "  ", true);
}

// ---- Bounding boxes and plate center -----------------------------------------------------------

struct BBox {
  double mn[3] = {0, 0, 0};
  double mx[3] = {0, 0, 0};
  bool empty = true;
  void extend(const double p[3]) {
    if (empty) {
      for (int k = 0; k < 3; ++k) mn[k] = mx[k] = p[k];
      empty = false;
      return;
    }
    for (int k = 0; k < 3; ++k) {
      if (p[k] < mn[k]) mn[k] = p[k];
      if (p[k] > mx[k]) mx[k] = p[k];
    }
  }
  void center(double out[3]) const {
    for (int k = 0; k < 3; ++k) out[k] = (mn[k] + mx[k]) / 2;
  }
};

// Model local bounding box (post-weld vertices)
BBox mesh_bbox(const Mesh& mesh) {
  BBox b;
  const float* p = mesh.pos.data();
  size_t nv = mesh.pos.size() / 3;
  for (size_t v = 0; v < nv; ++v, p += 3) {
    double d[3] = {p[0], p[1], p[2]};
    b.extend(d);
  }
  return b;
}

// Post-placement world bounding box: the local box's 8 corners through the
// 12-element row-vector transform
BBox placed_bbox(const BBox& local, const double m[12]) {
  BBox b;
  for (int c = 0; c < 8; ++c) {
    double p[3] = {c & 1 ? local.mx[0] : local.mn[0],
                   c & 2 ? local.mx[1] : local.mn[1],
                   c & 4 ? local.mx[2] : local.mn[2]};
    double w[3];
    for (int j = 0; j < 3; ++j) w[j] = p[0] * m[j] + p[1] * m[3 + j] + p[2] * m[6 + j] + m[9 + j];
    b.extend(w);
  }
  return b;
}

// printable_area (form ["0.5x1", ...] or "0.5x1|...") -> plate bounding box
// + center (the multi-plate virtual plate grid pitch takes the bed size); on
// parse failure sets ok=false (bb/center not written)
void plate_area_of(const Json& cfg, double bb[4], double center[2], bool& ok) {
  ok = false;
  const Json* pa = jget(cfg, "printable_area");
  if (!pa) return;
  std::vector<std::string> pts;
  if (pa->is_array()) {
    for (const Json& v : *pa)
      if (v.is_string()) pts.push_back(v.get_ref<const std::string&>());
  } else if (pa->is_string()) {
    std::string s = pa->get_ref<const std::string&>();
    size_t start = 0;
    while (start <= s.size()) {
      size_t bar = s.find('|', start);
      pts.push_back(s.substr(start, bar == std::string::npos ? bar : bar - start));
      if (bar == std::string::npos) break;
      start = bar + 1;
    }
  }
  BBox b;
  for (const std::string& pt : pts) {
    size_t sep = pt.find_first_of("xX,");
    if (sep == std::string::npos) continue;
    try {
      double p[2] = {std::stod(pt.substr(0, sep)), std::stod(pt.substr(sep + 1))};
      b.extend(p);
    } catch (const std::exception&) {
      return;  // bad entry -> the whole thing is treated as unparseable
    }
  }
  if (b.empty) return;
  bb[0] = b.mn[0];
  bb[1] = b.mn[1];
  bb[2] = b.mx[0];
  bb[3] = b.mx[1];
  double c[3];
  b.center(c);
  center[0] = c[0];
  center[1] = c[1];
  ok = true;
}

}  // namespace

Result<bool> printable_volume_of(const std::string& nozzle, double size[3]) {
  auto machine_result = mpres::variant_for_nozzle(mpres::norm_nozzle(nozzle));
  if (!machine_result) {
    return fail(machine_result.error());
  }
  const mpres::MachinePreset& machine = machine_result.value();
  double bb[4], center[2];
  bool ok = false;
  plate_area_of(machine.config, bb, center, ok);
  const Json* height = jget(machine.config, "printable_height");
  if (!ok || !height) return false;
  double z = 0;
  if (height->is_number()) {
    z = height->get<double>();
  } else if (height->is_string()) {
    try {
      z = std::stod(height->get_ref<const std::string&>());
    } catch (const std::exception&) {
      return false;
    }
  }
  if (!(z > 0)) return false;
  size[0] = bb[2] - bb[0];
  size[1] = bb[3] - bb[1];
  size[2] = z;
  return true;
}

// ---- settings parsing (shared by manifest settings and in-memory mesh/glb options) ------------

namespace {

// Whitelist type -> validation rule dispatch (Orca PrintConfig type face;
// unknown types take the coString rule -- any string)
bool is_vector_type(const std::string& t) {
  return t == "coFloats" || t == "coInts" || t == "coStrings" || t == "coBools" ||
         t == "coPercents" || t == "coFloatsOrPercents" || t == "coEnums";
}

bool is_numeric_type(const std::string& t) {
  return t == "coFloat" || t == "coInt" || t == "coPercent" || t == "coFloatOrPercent";
}

// Single scalar validated by type, validate-only no normalization (path =
// error message path, e.g. "settings.wall_loops"): the kernel requires the
// input to already be the on-disk form (the Orca preset file JSON face --
// all strings); JSON forms such as numbers/booleans are converted by the
// caller before being passed in. Vector types are mapped here to their
// element scalar type (coFloats->coFloat numeric validation, coBools->
// coBool, etc.) -- array element-wise checks and scalar pass-through of
// vector keys share the same rule face; coEnums has no enum_values in the
// table, falls back to coString.
Result<Json> validate_scalar(const Json& v, const OverrideField& f,
                             const std::string& path) {
  std::string t = f.type;
  if (t == "coFloats") t = "coFloat";
  else if (t == "coInts") t = "coInt";
  else if (t == "coPercents") t = "coPercent";
  else if (t == "coFloatsOrPercents") t = "coFloatOrPercent";
  else if (t == "coBools") t = "coBool";
  else if (t == "coEnums") t = "coString";
  if (!v.is_string()) {
    return bad(path, u1c::ErrorCode::InvalidOptionType,
               "must be a string (the kernel validates without normalizing; pass the on-disk form)");
  }
  const std::string& s = v.get_ref<const std::string&>();
  if (t == "coBool") {
    if (s == "0" || s == "1") return v;
    return bad(path, u1c::ErrorCode::InvalidOptionValue, "must be \"0\" or \"1\"");
  }
  if (t == "coEnum" && !f.enum_values.empty()) {
    if (std::find(f.enum_values.begin(), f.enum_values.end(), s) != f.enum_values.end())
      return v;
    return bad(path, u1c::ErrorCode::InvalidOptionValue,
               "must be one of the following values: " + join(", ", f.enum_values));
  }
  if (is_numeric_type(t)) {
    std::string raw = text::py_strip(s);
    if (!raw.empty() && raw.back() == '%' && (t == "coPercent" || t == "coFloatOrPercent")) {
      raw.pop_back();
    }
    if (!raw.empty() && raw.front() == '+') {
      raw.erase(0, 1);
      if (raw.empty() || raw.front() == '-' || raw.front() == '+') {
        return bad(path, u1c::ErrorCode::InvalidOptionValue, "not a valid number: " + s);
      }
    }
    const auto parsed = scan::decimal_number(raw);
    if (!parsed) {
      return bad(path, u1c::ErrorCode::InvalidOptionValue, "not a valid number: " + s);
    }
    const double number = *parsed;
    if (!std::isfinite(number)) {
      return bad(path, u1c::ErrorCode::InvalidOptionValue, "must be a finite number");
    }
    if (t == "coInt" && (raw.find_first_not_of("-0123456789") != std::string::npos || std::trunc(number) != number)) {
      return bad(path, u1c::ErrorCode::InvalidOptionValue, "must be an integer");
    }
    if ((f.min && number < *f.min) || (f.max && number > *f.max)) {
      const std::string lower = f.min ? Json(*f.min).dump() : "-inf";
      const std::string upper = f.max ? Json(*f.max).dump() : "inf";
      return bad(path, u1c::ErrorCode::InvalidOptionValue, "must be in range [" + lower + ", " + upper + "]");
    }
    return v;
  }
  return v;  // coString and unknown types: any string (including the empty string)
}

}  // namespace

// Table-driven single-key parsing: key in the table -> dispatched by the
// table's role/type, validate-only no normalization; not in the table ->
// "unknown field". settings (manifest/in-memory mesh/glb options) and the
// two 3mf paths (generic assembly / migration) share the same function,
// table, and message text -- key domain/slots/rules all live in the table;
// the only code-special-cased key is space_info (the platform provenance
// block, see parse_space_info).
Result<SettingsField> parse_settings_field(const std::string& key, const Json& v) {
  const std::string path = "settings." + key;
  Result<std::optional<OverrideField>> field = override_field(key);
  if (!field) return fail(field.error());  // Io: whitelist table missing/corrupt
  if (!field.value().has_value()) {
    return bad("settings", u1c::ErrorCode::UnknownOption, "unknown field " + key);
  }  // same message text as reject_unknown
  const OverrideField& f = *field.value();
  if (!f.role.empty()) {  // slot key (the table's role marks the destination: the preset profile-name slot)
    if (!v.is_string() || v.get_ref<const std::string&>().empty()) {
      return bad(path, u1c::ErrorCode::InvalidOptionValue, "must be a non-empty string");
    }
    return SettingsField{f.role, v};
  }
  if (is_vector_type(f.type) && v.is_array()) {
    if (v.empty()) {
      return bad(path, u1c::ErrorCode::InvalidOptionValue, "array must not be empty");
    }
    for (size_t i = 0; i < v.size(); ++i) {  // element-wise validation by element type, pass-through verbatim
      Result<Json> e = validate_scalar(v[i], f, path + "[" + std::to_string(i) + "]");
      if (!e) return fail(e.error());
    }
    return SettingsField{std::string(), v};
  }
  // Scalar given for a vector type = single-value pass-through (same form as
  // presets); scalar types validated by type -- both pass through verbatim
  Result<Json> s = validate_scalar(v, f, path);
  if (!s) return fail(s.error());
  return SettingsField{std::string(), v};
}

// Node-property single-key validation (table-level leaf of TreeNode.property):
// same table and rules as parse_settings_field, additionally rejecting three
// kinds -- the reserved key extruder (the extruder is derived from model
// colors), slot keys (project-global quantities), and array forms of vector
// keys (per-node properties are scalar only).
Result<void> parse_node_property(const std::string& key, const Json& v,
                               const std::string& path) {
  if (key == "extruder") {
    return bad(path, u1c::ErrorCode::InvalidOptionValue,
               "extruder is derived from model colors (color dedup -> filament slot -> toolhead); per-node setting is "
               "not supported");
  }
  Result<std::optional<OverrideField>> field = override_field(key);
  if (!field) return fail(field.error());  // Io: whitelist table missing/corrupt
  if (!field.value().has_value()) {
    return bad(path, u1c::ErrorCode::UnknownOption, "unknown field " + key);
  }
  const OverrideField& f = *field.value();
  if (!f.role.empty()) {
    return bad(path, u1c::ErrorCode::InvalidOptionValue,
               "slot key " + key + " (" + f.role + ") is a project-global quantity; per-node setting is not supported");
  }
  if (v.is_array()) {
    return bad(path, u1c::ErrorCode::InvalidOptionValue,
               "vector keys (array form) are not supported yet -- per-node properties are scalar strings only");
  }
  if (!v.is_string()) {
    return bad(path, u1c::ErrorCode::InvalidOptionType,
               "must be a string (the kernel validates without normalizing; pass the on-disk form)");
  }
  Result<Json> s = validate_scalar(v, f, path);
  if (!s) return fail(s.error());
  return {};
}

// space_info provenance block parsing (the only non-process special-case key
// in settings): three-key structure validation then whole-block pass-through
// (extendInfo content is arbitrary) -- given (including the empty object) ->
// the assembly packs Metadata/space_info.json.
Result<Json> parse_space_info(const Json& si) {
  if (!si.is_object()) {
    return bad("settings.space_info", u1c::ErrorCode::InvalidOptionType, "must be an object");
  }
  if (Result<void> ok = reject_unknown(
          si, {"project_id", "export_id", "extendInfo"}, "settings.space_info");
      !ok)
    return fail(ok.error());
  if (si.contains("project_id") && !si.at("project_id").is_string()) {
    return bad("settings.space_info.project_id", u1c::ErrorCode::InvalidOptionType, "must be a string");
  }
  if (si.contains("export_id") && !si.at("export_id").is_string()) {
    return bad("settings.space_info.export_id", u1c::ErrorCode::InvalidOptionType, "must be a string");
  }
  if (si.contains("extendInfo") && !si.at("extendInfo").is_object()) {
    return bad("settings.space_info.extendInfo", u1c::ErrorCode::InvalidOptionType, "must be an object");
  }
  return si;
}

Result<Settings> parse_settings(const Json& sj) {
  Settings s;
  for (auto it = sj.begin(); it != sj.end(); ++it) {
    if (it.key() == "space_info") {  // platform provenance block: not a process key; parsed then passed through whole
      Result<Json> si = parse_space_info(*it);
      if (!si) return fail(si.error());
      s.space_info = std::move(si.value());
      continue;
    }
    Result<SettingsField> f = parse_settings_field(it.key(), *it);
    if (!f) return fail(f.error());
    const std::string& role = f.value().role;
    if (role.empty()) {  // direct-write process key (see the assemble override section)
      s.overrides[it.key()] = std::move(f.value().value);
    } else if (role == "nozzle") {
      s.nozzle = f.value().value.get_ref<const std::string&>();
    } else if (role == "filament_preset") {
      s.filament_preset = f.value().value.get_ref<const std::string&>();
    } else if (role == "process_preset") {
      s.process_preset = f.value().value.get_ref<const std::string&>();
    } else {  // the table contains a slot name the code does not know = table/code version mismatch
      return bad("settings." + it.key(), u1c::ErrorCode::UnknownOption, "unknown slot " + role);
    }
  }
  return s;
}

// OPC skeleton constants: [Content_Types].xml is byte-identical to the
// template's corresponding entry (Default declarations covering the
// not-carried png/gcode are harmless -- OPC allows unreferenced extension
// declarations, and Orca can use them directly when saving the thumbnail
// back); the root .rels keeps only the 3dmodel main relationship, no
// trailing newline (matching the template's writing style).
constexpr const char* kContentTypesXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
    " <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package."
    "relationships+xml\"/>\n"
    " <Default Extension=\"model\" ContentType=\"application/vnd.ms-package."
    "3dmanufacturing-3dmodel+xml\"/>\n"
    " <Default Extension=\"png\" ContentType=\"image/png\"/>\n"
    " <Default Extension=\"gcode\" ContentType=\"text/x.gcode\"/>\n"
    "</Types>";
constexpr const char* kRootRelsXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
    " <Relationship Target=\"/3D/3dmodel.model\" Id=\"rel-1\" Type=\"http://schemas."
    "microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n"
    "</Relationships>";

// ---- Orca paint_color encoding (whole-triangle unsplit form) ------------------------------

std::string paint_color_of(int slot_1based) {
  int n = slot_1based;
  if (n < 1 || n > 255) return std::string();
  if (n == 1) return "4";
  if (n == 2) return "8";
  int v = n - 3;  // base-15 payload: terminal chunk + F continuation chunks
  std::string s(1, "0123456789ABCDEF"[v % 15]);
  s.append(static_cast<size_t>(v / 15), 'F');
  s += 'C';
  return s;
}

int parse_paint_color(const std::string& hex) {
  if (hex.empty()) return 0;
  auto digit = [](char ch) -> int {
    return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
  };
  if (hex.size() == 1) {
    if (hex == "4") return 1;
    if (hex == "8") return 2;
    return 0;
  }
  // Chain form: [terminal 0-E][F...][C]; a terminal F would be ambiguous and
  // is never produced (encode emits at most chunk E as the terminal digit)
  if (hex.back() != 'C') return 0;
  int d = digit(hex[0]);
  if (d < 0 || d > 14) return 0;
  for (size_t i = 1; i + 1 < hex.size(); ++i)
    if (hex[i] != 'F') return 0;
  long long n = 3 + 15LL * static_cast<long long>(hex.size() - 2) + d;
  return n >= 1 && n <= 255 ? static_cast<int>(n) : 0;
}

// ---- Assembly core (steps 3-9, shared by the manifest path and the in-memory mesh path) ---------------------

Result<Json> assemble(const Scene& sc, const std::string& out,
                      const std::function<Result<ParsedStl>(size_t i)>& load_mesh,
                      const std::string& source_path, std::vector<uint8_t>* out_buf,
                      const std::string& template_path, const std::string& rules_path) {
  return assemble(sc, out_buf ? ThreemfOutput(*out_buf) : ThreemfOutput(out), load_mesh, source_path, template_path,
                  rules_path);
}

Result<Json> assemble(const Scene& sc, const ThreemfOutput& output,
                      const std::function<Result<ParsedStl>(size_t i)>& load_mesh, const std::string& source_path,
                      const std::string& template_path, const std::string& rules_path) {
  std::vector<std::string> warnings;
  Result<TreeInfo> info_r = check_scene(sc, warnings);
  if (!info_r) return fail(info_r.error());
  TreeInfo info = std::move(info_r.value());

  // 3. settings resolution (nozzle/process/filament/layer height; first asset touch, without init -> ErrKind::Init)
  Result<ResolvedSettings> res_r = resolve_settings(sc.settings, warnings);
  if (!res_r) return fail(res_r.error());
  ResolvedSettings res = std::move(res_r.value());

  // 3.5 per-node property validation (table-level leaf parse_node_property; always empty for GLB/generic 3MF, passes straight through)
  std::function<Result<void>(const TreeNode&, const std::string&)> check_node =
      [&](const TreeNode& n, const std::string& where) -> Result<void> {
    for (auto it = n.property.begin(); it != n.property.end(); ++it) {
      Result<void> v = parse_node_property(it.key(), *it, where + ".property." + it.key());
      if (!v) return fail(v.error());
    }
    for (size_t j = 0; j < n.children.size(); ++j) {
      Result<void> v = check_node(n.children[j], where + ".children[" + std::to_string(j) + "]");
      if (!v) return fail(v.error());
    }
    return {};
  };
  for (size_t i = 0; i < sc.nodes.size(); ++i) {
    Result<void> v = check_node(sc.nodes[i], "nodes[" + std::to_string(i) + "]");
    if (!v) return fail(v.error());
  }

  // 4. Template + rules loading (reuses the template generator/preset
  //    reader asset faces; empty template_path/rules_path = built-in
  //    defaults -- stl/mesh front-end artifacts unchanged, the generic 3MF
  //    path passes them through)
  Result<tgen::LoadedTemplate> tmpl_r = tgen::load_template(
      template_path.empty() ? std::nullopt : std::optional<std::string>(template_path));
  if (!tmpl_r) return fail(tmpl_r.error());
  Json template_cfg = std::move(tmpl_r.value().cfg);  // only the configuration baseline is taken; zero zip entries carried directly
  int template_m = 0;
  if (const Json* colors = jget(template_cfg, "filament_colour")) {
    if (colors->is_array()) template_m = static_cast<int>(colors->size());
    else template_m = 1;
  }
  Result<Rules> rules_r = load_rules(rules_path);
  if (!rules_r) return fail(rules_r.error());
  Rules rules = std::move(rules_r.value());

  // 5. project_settings assembly (order aligned with migration convert():
  //    template -> machine chain -> process chain -> layer-height override ->
  //    flat process-key overrides -> filament segments ->
  //    different_settings_to_system rebuild)
  Json out_cfg = template_cfg;
  mpres::apply_machine_overlay(out_cfg, res.machine);
  ppres::apply_process_overlay(out_cfg, *res.process);
  const Json system_base_cfg = out_cfg;
  for (auto it = sc.settings.process_config.begin(); it != sc.settings.process_config.end(); ++it) {
    out_cfg[it.key()] = it.value();
  }
  Json base_cfg = out_cfg;  // Effective target baseline before explicit overrides.
  // Flat process-key overrides (role-less keys in settings, layer_height
  // included): written key by key -- not via overlay_chain (that skips keys
  // missing from the template cfg; the whitelist has keys absent from the
  // template); the whitelist and filament-segment keys are disjoint, so the
  // later section's clear-then-write does not swallow override keys. Map
  // key order is deterministic -> artifacts/reports are reproducible.
  std::vector<std::string> override_keys;
  for (auto it = sc.settings.process_config.begin(); it != sc.settings.process_config.end(); ++it) {
    override_keys.push_back(it.key());
  }
  Json events = Json::array();
  for (const auto& kv : sc.settings.overrides) {
    out_cfg[kv.first] = kv.second;
    override_keys.push_back(kv.first);
    events.push_back(Json{{"stage", "overrides"}, {"key", kv.first}, {"to", kv.second}});
  }

  // Filament plan: exact dedup of model colors (first-seen order) ->
  // align_count (when > target slot count, greedy color clustering + forced
  // merges, thresholds from the rules table; N <= M passes 1:1 straight
  // through). Target = max_colors (the GLB front end's color cap, default
  // 32) or the template slot count (other front ends -- behavior unchanged).
  // Painted assets (non-empty tri_paint) contribute their dominant palette
  // color instead of the flat factor color; the rest of the palette joins the
  // same dedup right after (fixed pass order -> deterministic)
  std::vector<std::string> distinct_colors;                  // first-seen order (uppercase #RRGGBB)
  std::vector<int> model_color_slot(sc.assets.size(), 0);
  auto distinct_of = [&distinct_colors](const std::string& color) {
    size_t slot = std::find(distinct_colors.begin(), distinct_colors.end(), color) -
                  distinct_colors.begin();
    if (slot == distinct_colors.size()) distinct_colors.push_back(color);
    return static_cast<int>(slot);
  };
  bool has_paint = false;
  for (size_t i = 0; i < sc.assets.size(); ++i) {
    const AssetEntry& e = sc.assets[i];
    bool painted = !e.tri_paint.empty() && e.paint_default >= 0 &&
                   static_cast<size_t>(e.paint_default) < sc.paint_palette.size();
    has_paint = has_paint || painted;
    model_color_slot[i] = distinct_of(fil::normalize_color(
        painted ? sc.paint_palette[static_cast<size_t>(e.paint_default)] : e.color));
  }
  std::vector<int> paint_lut(sc.paint_palette.size(), 0);  // palette -> distinct color slot
  if (has_paint)  // all-palette participation; with no painted asset left (overrides) the palette stays out entirely
    for (size_t p = 0; p < sc.paint_palette.size(); ++p)
      paint_lut[p] = distinct_of(fil::normalize_color(sc.paint_palette[p]));
  std::vector<fil::SourceSlot> slots;
  slots.reserve(distinct_colors.size());
  for (size_t k = 0; k < distinct_colors.size(); ++k) {
    auto& slot = slots.emplace_back();
    slot.index = static_cast<int>(k);
    slot.type_raw = "PLA";
    slot.subtype = "PLA";
    slot.category = "PLA";
    slot.color = distinct_colors[k];
  }
  const int target_m = sc.max_colors > 0 ? sc.max_colors : template_m;
  fil::FilamentPlan plan = fil::align_count(slots, target_m, rules.cluster_max_delta_e);
  std::vector<int> src_to_out(plan.slots.empty() ? 0 : slots.size(), 0);
  for (size_t o = 0; o < plan.groups.size(); ++o)
    for (int s : plan.groups[o]) src_to_out[static_cast<size_t>(s)] = static_cast<int>(o);
  // Palette index -> 1-based output slot; painted part default = its dominant
  // palette color's slot (model_settings extruder and the paint_color default
  // therefore always agree)
  for (size_t p = 0; p < paint_lut.size(); ++p)
    paint_lut[p] = src_to_out[static_cast<size_t>(paint_lut[p])] + 1;

  std::vector<std::string> preset_ids(plan.out_count, res.filament_id);
  if (Result<void> applied = fil::apply_filaments(out_cfg, plan, &preset_ids, rules,
                                                  template_cfg, res.machine.id,
                                                  Json::object(), &warnings, events);
      !applied)
    return fail(applied.error());
  auto diff_result = cmod::write_diff_to_system(out_cfg, res.process->id, res.machine.id, preset_ids, system_base_cfg,
                                                CraftPlan{}, events, override_keys);
  if (!diff_result) {
    return fail(diff_result.error());
  }
  Json diff = std::move(diff_result).value();

  // 6. Per-asset geometry parsing -> object file XML (buffers and weld tables released per file)
  const size_t n = sc.assets.size();
  std::map<std::string, int> stem_used;
  std::vector<std::string> stems(n), displays(n), obj_xml(n);
  std::vector<ParsedStl> parsed(n);
  std::vector<ObjectPaint> paints(n);
  std::vector<int> paint_color_count(n, 0);  // distinct output slots used per painted asset
  std::set<int> paint_used_slots;            // union over painted assets (report only)
  Json models_rep = Json::array();
  long long total_triangles = 0;
  for (size_t i = 0; i < n; ++i) {
    const AssetEntry& mo = sc.assets[i];
    Result<ParsedStl> mesh_r = load_mesh(i);  // geometry source injection: STL file / in-memory mesh
    if (!mesh_r) return fail(mesh_r.error());
    parsed[i] = std::move(mesh_r.value());

    if (!mo.tri_paint.empty() && mo.paint_default >= 0 &&
        static_cast<size_t>(mo.paint_default) < sc.paint_palette.size()) {
      paints[i].tri = &mo.tri_paint;
      paints[i].lut = &paint_lut;
      paints[i].default_slot =
          static_cast<uint8_t>(src_to_out[static_cast<size_t>(model_color_slot[i])] + 1);
      std::set<int> used;
      for (uint8_t p : mo.tri_paint)
        if (static_cast<size_t>(p) < paint_lut.size()) used.insert(paint_lut[p]);
      paint_color_count[i] = static_cast<int>(used.size());
      paint_used_slots.insert(used.begin(), used.end());
    }

    displays[i] = display_name_of(mo.name);
    stems[i] = stem_of(displays[i], stem_used);
    obj_xml[i] = build_object_xml(mo, parsed[i], sc.unit, 2 + i,
                                  paints[i].tri ? &paints[i] : nullptr);
    total_triangles += static_cast<long long>(parsed[i].mesh.idx.size() / 3);
  }

  // 7. Object group expansion + plate-center relocation + main document + rels + model_settings
  std::vector<ObjectGroup> groups = expand_scene(sc, info);

  // Placement relocation: each plate's groups' world bounding-box center ->
  // the center of their plate region (XY only, same semantics as Orca's
  // machine-switch center_plate / the migration pipeline's geometry
  // relocation; Z untouched). Multiple plates = Orca's virtual plate grid
  // (columns +X, rows -Y, pitch = bed size x 1.2, same as
  // geo::kPlateGapRatio); with all groups on plate 1 (plate unset) this
  // degenerates to the original single global shift -- artifact
  // byte-for-byte unchanged
  std::vector<int> group_plate(groups.size(), 1);
  int plate_count = 1;
  for (size_t g = 0; g < groups.size(); ++g) {
    int p = groups[g].is_assembly ? info.groups[groups[g].asm_ix].plate
                                  : info.top_plate[groups[g].model_ix];
    group_plate[g] = p > 0 ? p : 1;
    plate_count = std::max(plate_count, group_plate[g]);
  }
  BBox all;
  std::vector<BBox> plate_all(plate_count);  // per-plate group bounding boxes (accumulated in the same order as all)
  for (size_t g = 0; g < groups.size(); ++g) {
    BBox& u = plate_all[group_plate[g] - 1];
    for (const PartPlace& p : groups[g].parts) {
      BBox w = placed_bbox(mesh_bbox(parsed[p.model_ix].mesh), p.m);
      for (int c = 0; c < 8; ++c) {
        double pt[3] = {c & 1 ? w.mx[0] : w.mn[0], c & 2 ? w.mx[1] : w.mn[1],
                        c & 4 ? w.mx[2] : w.mn[2]};
        all.extend(pt);
        u.extend(pt);
      }
    }
  }
  double shift[3] = {0, 0, 0};
  bool plate_ok = false;
  double plate_c[2] = {0, 0};
  double bed_bb[4] = {0, 0, 0, 0};
  plate_area_of(out_cfg, bed_bb, plate_c, plate_ok);
  // Offset of each plate region's center relative to the main plate center (virtual plate grid; non-zero only with multiple plates)
  std::vector<double> plate_dx(plate_count, 0.0), plate_dy(plate_count, 0.0);
  if (plate_ok && plate_count > 1) {
    long long cols = std::max(1LL, static_cast<long long>(std::ceil(
                                       std::sqrt(static_cast<double>(plate_count)))));
    double pitch_w = (bed_bb[2] - bed_bb[0]) * 1.2;  // pitch factor same as geo::kPlateGapRatio
    double pitch_h = (bed_bb[3] - bed_bb[1]) * 1.2;
    for (int p = 1; p <= plate_count; ++p) {
      const auto row = (p - 1) / cols;
      plate_dx[p - 1] = ((p - 1) % cols) * pitch_w;
      plate_dy[p - 1] = -row * pitch_h;  // rows run along -Y (PartPlate grid)
    }
  }
  std::vector<std::array<double, 3>> shift_of(plate_count, {0.0, 0.0, 0.0});
  if (!plate_ok) {
    warnings.push_back("project_settings.printable_area is missing or unparseable, skipping plate-center relocation");
  } else {
    for (int p = 1; p <= plate_count; ++p) {
      if (plate_all[p - 1].empty) continue;
      double c[3];
      plate_all[p - 1].center(c);
      // Zero offsets are not added (x + 0.0 flips the -0.0 sign bit; the single-plate case must match the old formula bit for bit)
      double sx = plate_c[0] - c[0], sy = plate_c[1] - c[1];
      if (plate_dx[p - 1] != 0.0) sx += plate_dx[p - 1];
      if (plate_dy[p - 1] != 0.0) sy += plate_dy[p - 1];
      shift_of[p - 1] = {sx, sy, 0.0};
    }
  }
  shift[0] = shift_of[0][0];
  shift[1] = shift_of[0][1];
  shift[2] = shift_of[0][2];
  std::vector<std::string> item_tf(groups.size());
  for (size_t g = 0; g < groups.size(); ++g) {
    double item_m[12];
    std::memcpy(item_m, kIdent12, sizeof item_m);
    const std::array<double, 3>& sh = shift_of[group_plate[g] - 1];
    item_m[9] = sh[0];
    item_m[10] = sh[1];
    item_m[11] = sh[2];
    item_tf[g] = fmt12(item_m);
  }

  std::string main_xml = build_main_xml(sc, groups, info, stems, displays, item_tf, n);
  std::string rels_xml = build_rels_xml(stems);

  // Toolhead count taken from the machine chain's nozzle_diameter array
  // length (same source as remap_model_settings); filament_maps = output
  // slot -> toolhead (1-based) rotation
  int toolheads = 4;
  {
    const Json* nd = jget(res.machine.config, "nozzle_diameter");
    if (!(nd && nd->is_array() && !nd->empty())) nd = jget(template_cfg, "nozzle_diameter");
    if (nd && nd->is_array() && !nd->empty()) toolheads = static_cast<int>(nd->size());
  }
  std::string filament_maps;
  for (int i = 0; i < plan.out_count; ++i) {
    if (i) filament_maps += ' ';
    filament_maps += std::to_string((i % toolheads) + 1);
  }

  // Multiple plates: wipe_tower_x/y become per-plate arrays (same semantics
  // as the migration pipeline); the template's single element is replicated
  // to the plate count
  if (plate_count > 1) {
    for (const char* k : {"wipe_tower_x", "wipe_tower_y"}) {
      if (!out_cfg.contains(k)) continue;
      Json& wt = out_cfg.at(k);
      if (wt.is_array() && !wt.empty()) {
        Json first = wt.at(0);
        Json arr = Json::array();
        for (int p = 0; p < plate_count; ++p) arr.push_back(first);
        wt = std::move(arr);
      }
    }
  }
  std::string ms_xml = build_model_settings_xml(MsInputs{
      groups, info, displays, parsed, src_to_out, model_color_slot, item_tf, group_plate,
      std::move(filament_maps), plate_count, n, !sc.plate_thumbnail_png.empty()});

  // 8. Packaging (fixed entry order; the OPC skeleton as generated
  //    constants, zero template zip entries carried directly);
  ThreemfDoc doc;
  doc.set_text("[Content_Types].xml", kContentTypesXml);
  // Source thumbnail migrated directly (generic 3MF path; always empty for
  // stl/mesh and not carried -- Orca regenerates it itself on save/slice);
  // entry position aligned with the template layout (skeleton -> thumbnail
  // -> 3D -> metadata)
  if (!sc.plate_thumbnail_png.empty())
    doc.set_text("Metadata/plate_1.png", sc.plate_thumbnail_png);
  doc.set_text(MODEL, std::move(main_xml));
  doc.set_text("3D/_rels/3dmodel.model.rels", std::move(rels_xml));
  for (size_t i = 0; i < n; ++i)
    doc.set_text("3D/Objects/" + stems[i] + ".model", std::move(obj_xml[i]));
  doc.set_json(PROJECT_SETTINGS, out_cfg);
  doc.set_text(MODEL_SETTINGS, std::move(ms_xml));
  // Platform provenance block: carried only when given (including the empty
  // object); entry position at the end of the template's Metadata section
  if (sc.settings.space_info) doc.set_json(SPACE_INFO, *sc.settings.space_info);
  doc.set_text("_rels/.rels", kRootRelsXml);
  if (auto delivered = output.write(std::move(doc)); !delivered) {
    return fail(delivered.error());
  }

  // 9. Report
  Json rep = Json::object();
  if (!source_path.empty()) rep["source"] = source_path;  // source key name aligned with glb/generic
  rep["output"] = output.label();
  rep["unit"] = sc.unit;
  {
    Json sj = Json::object();
    sj["nozzle"] = res.machine.nozzle;
    sj["machine_id"] = res.machine.id;
    sj["filament_preset"] = res.filament_id;
    sj["process_preset"] = res.process->id;
    sj["layer_height"] = base_cfg.at("layer_height");  // selected process preset baseline
    // Flat process-key echo (verbatim after validation; a user-supplied
    // layer_height overwrites the baseline value here)
    for (const auto& kv : sc.settings.overrides) sj[kv.first] = kv.second;
    rep["settings"] = std::move(sj);
  }
  std::vector<int> instance_count(n, 0);
  for (const ObjectGroup& g : groups)
    for (const PartPlace& p : g.parts) ++instance_count[p.model_ix];
  for (size_t i = 0; i < n; ++i) {
    Json row = Json::object();
    row["name"] = sc.assets[i].name;
    if (!source_path.empty()) {  // STL file exclusive facts; the in-memory mesh path has neither key
      row["binary"] = parsed[i].binary;
      row["bytes"] = parsed[i].bytes;
    }
    row["triangles"] = parsed[i].mesh.idx.size() / 3;
    row["vertices"] = parsed[i].mesh.pos.size() / 3;
    row["dropped_degenerate"] = parsed[i].dropped_degenerate;
    row["object_id"] = static_cast<int>(2 + i);
    row["object_name"] = displays[i];
    row["extruder"] = src_to_out[static_cast<size_t>(model_color_slot[i])];
    row["file"] = "3D/Objects/" + stems[i] + ".model";
    row["instances"] = instance_count[i];
    if (paints[i].tri)  // painted assets only (key absent = unpainted, old shape)
      row["paint_colors"] = paint_color_count[i];
    models_rep.push_back(std::move(row));
  }
  rep["models"] = std::move(models_rep);
  if (!info.groups.empty()) {
    // Emit the group name order whenever groups exist (preorder, nested
    // included); flat requests do not emit it (old contract unchanged)
    Json asms = Json::array();
    for (const TreeInfo::GroupSlot& g : info.groups) asms.push_back(g.name);
    rep["assemblies"] = std::move(asms);
  }
  {  // On-plate objects (container/standalone) and part membership; extruder is 1-based (0 = default)
    Json objs = Json::array();
    for (size_t g = 0; g < groups.size(); ++g) {
      const ObjectGroup& grp = groups[g];
      Json row = Json::object();
      row["object_id"] = static_cast<int>(2 + n + g);
      row["kind"] = grp.is_assembly ? "assembly" : "model";
      row["name"] = grp.is_assembly ? info.groups[grp.asm_ix].name
                                    : displays[grp.model_ix];
      if (plate_count > 1) row["plate"] = group_plate[g];  // echoed only with multiple plates (old shape unchanged)
      if (!grp.property.empty()) row["property"] = grp.property;  // object-level property (emitted only when non-empty)
      Json parts = Json::array();
      for (const PartPlace& p : grp.parts) {
        Json pr = Json::object();
        pr["model"] = sc.assets[p.model_ix].name;
        pr["part_id"] = static_cast<int>(2 + p.model_ix);
        pr["instance_id"] = p.instance_id;
        pr["extruder"] =
            src_to_out[static_cast<size_t>(model_color_slot[p.model_ix])] + 1;
        if (!p.property.empty()) pr["property"] = p.property;  // part-level property (emitted only when non-empty)
        parts.push_back(std::move(pr));
      }
      row["parts"] = std::move(parts);
      objs.push_back(std::move(row));
    }
    rep["objects"] = std::move(objs);
  }
  {  // Plate-center relocation (object group bounding-box center -> printable_area center, XY only)
    Json pl = Json::object();
    if (plate_ok) {
      pl["plate_center"] = Json::array({plate_c[0], plate_c[1]});
    } else {
      pl["plate_center"] = nullptr;
    }
    if (!all.empty) {
      double c[3];
      all.center(c);
      pl["group_center"] = Json::array({c[0], c[1]});
    } else {
      pl["group_center"] = nullptr;
    }
    pl["shift"] = Json::array({shift[0], shift[1], shift[2]});
    if (plate_count > 1) {  // per-plate detail (the existing three keys keep their old semantics = main plate/plate 1)
      Json plates_rep = Json::array();
      for (int p = 1; p <= plate_count; ++p) {
        Json prow = Json::object();
        prow["plate"] = p;
        if (plate_ok)
          prow["center"] =
              Json::array({plate_c[0] + plate_dx[p - 1], plate_c[1] + plate_dy[p - 1]});
        else
          prow["center"] = nullptr;
        const BBox& u = plate_all[p - 1];
        if (!u.empty) {
          double c[3];
          u.center(c);
          prow["group_center"] = Json::array({c[0], c[1]});
          prow["shift"] = Json::array(
              {shift_of[p - 1][0], shift_of[p - 1][1], shift_of[p - 1][2]});
        } else {
          prow["group_center"] = nullptr;
          prow["shift"] = Json::array({0.0, 0.0, 0.0});
        }
        Json pobjs = Json::array();
        for (size_t g = 0; g < groups.size(); ++g)
          if (group_plate[g] == p) pobjs.push_back(static_cast<int>(2 + n + g));
        prow["objects"] = std::move(pobjs);
        plates_rep.push_back(std::move(prow));
      }
      pl["plates"] = std::move(plates_rep);
    }
    rep["placement"] = std::move(pl);
  }
  {
    Json slots_rep = Json::array();
    for (size_t o = 0; o < plan.slots.size(); ++o) {
      Json srow = Json::object();
      srow["output_slot"] = static_cast<int>(o);
      srow["color"] = plan.slots[o].color;
      srow["preset"] = preset_ids[o];
      Json mids = Json::array();
      for (size_t i = 0; i < n; ++i)
        if (src_to_out[static_cast<size_t>(model_color_slot[i])] == static_cast<int>(o))
          mids.push_back(sc.assets[i].name);
      srow["models"] = std::move(mids);
      Json srcs = Json::array();
      for (int s : plan.groups[o]) srcs.push_back(s);
      srow["source_indices"] = std::move(srcs);
      slots_rep.push_back(std::move(srow));
    }
    rep["filament_slots"] = std::move(slots_rep);
  }
  {
    Json ca = Json::object();
    ca["n_source"] = static_cast<int>(distinct_colors.size());
    ca["m_template"] = target_m;  // effective alignment target (template slot count; GLB = max_colors)
    ca["k_out"] = plan.out_count;
    ca["status"] = plan.status;
    ca["forced"] = plan.forced;
    ca["merges"] = plan.merges;
    rep["count_align"] = std::move(ca);
  }
  if (has_paint) {  // face-paint summary (painted GLB assets; absent otherwise)
    Json pa = Json::object();
    pa["assets"] = static_cast<int>(std::count_if(
        paints.begin(), paints.end(), [](const ObjectPaint& p) { return p.tri != nullptr; }));
    pa["palette"] = static_cast<int>(sc.paint_palette.size());
    Json used = Json::array();
    for (int s : paint_used_slots) used.push_back(s);
    pa["used_slots"] = std::move(used);
    pa["clamped"] = plan.forced;  // forced merges beyond the ΔE threshold hit the slot cap
    rep["paint"] = std::move(pa);
  }
  rep["total_triangles"] = total_triangles;
  rep["diff_to_system"] = std::move(diff);
  rep["events"] = std::move(events);
  Json warns = Json::array();
  for (const std::string& w : warnings) warns.push_back(w);
  rep["warnings"] = std::move(warns);
  return rep;
}

}  // namespace u1c::conv::detail
