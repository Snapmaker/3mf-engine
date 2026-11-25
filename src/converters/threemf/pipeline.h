// Conversion orchestration (template loading → filament generation → process
// migration → geometry carry-over/relocation → packaging).
// For the headless CLI see src/cli/u1c_cli.cpp.
#pragma once

#include <set>
#include <string>
#include <vector>

#include "converters/threemf/context.h"
#include "converters/threemf/geometry.h"
#include "components/config_modifier/config_modifier.h"
#include "components/config_modifier/filament.h"
#include "components/template_gen/template_gen.h"
#include "u1c/converters.hpp"
#include "u1c/json.hpp"
#include "u1c/result.hpp"

namespace u1c::pipe {

struct SettingsPlan {
  tgen::Overlays overlays;
  Json system_base;
  fil::FilamentPlan filaments;
  std::vector<std::string> preset_ids;
  std::vector<int> mapping_tiers;
  bool manual_presets = false;
};

struct EntryPlan {
  SettingsPlan settings;
  std::set<std::string> plate_ids;
  std::optional<geo::Bed> bed;
  geo::Placement placement;
  std::vector<std::string> geometry_warnings;
  std::optional<geo::Memberships> memberships;
  bool geometry_pending = false;
  std::string application;
};

/** @brief Reads source settings and producer metadata directly from borrowed entries. */
Result<void> open_source_entries(ConversionContext& ctx, const conv::ProjectInput& source);

/** @return Shared preset and placement analysis for on-demand entry conversion. */
Result<EntryPlan> prepare_entry_plan(ConversionContext& ctx, const conv::ProjectInput& source);

/** @brief Completes deferred placement using bounds supplied by the host. */
Result<void> finish_entry_geometry(const ConversionContext& ctx, EntryPlan& plan,
                                   const std::vector<conv::InstanceBounds>& instances);

Result<conv::ProjectSettingsEdit> convert_project_entry(const ConversionContext& ctx, const EntryPlan& plan,
                                                        std::string_view source);
Result<conv::EntryEdit> convert_model_settings_entry(const ConversionContext& ctx, const EntryPlan& plan,
                                                     std::string_view source);

Result<conv::EntryEdit> convert_project_metadata_entry(const ConversionContext& ctx, const EntryPlan& plan,
                                                       conv::EntryView source);

// Parse the source 3mf: filament slots + machine (nozzle detection) + process
// suggestion. Failure (container/config read, no recognizable filament slot) →
// err; no recognizable filament slot = InvalidArgument("source file has no
// recognizable filament slots")
Result<void> open_source(ConversionContext& ctx);

// Load-stripped version of open_source: the caller already holds a
// ThreemfDoc (the single-shot path pre-reads via load_raw and then dispatches,
// avoiding a second zip read; error texts and order are exactly identical to
// open_source)
Result<void> open_source_doc(ConversionContext& ctx, ThreemfDoc doc);

// Build the filament plan 1:1 from source slots (applies type_overrides to
// slots in place, shared by later calls)
fil::FilamentPlan build_plan(ConversionContext& ctx);

// Run the full migration: writes the 3mf; returns the report dict on success,
// err on failure (filament generation/geometry parsing/packaging). out_buf !=
// nullptr → in-memory pack instead of disk write (report output = "<memory>")
Result<Json> convert(ConversionContext& ctx, const std::string& out_path,
                     std::vector<uint8_t>* out_buf = nullptr);

/** @return Migration report after delivery to the selected output destination. */
Result<Json> convert(ConversionContext& ctx, const ThreemfOutput& output);

}  // namespace u1c::pipe
