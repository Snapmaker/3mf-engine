# Kernel layer source lists, shared by the two build shapes:
#   layered (default)  - src/CMakeLists.txt builds one static lib per layer;
#   monolith (U1C_MONOLITH) - the root collects the same lists into the
#   single 3mf_engine target. Paths are absolute via CMAKE_CURRENT_LIST_DIR so
# the file can be included from the root scope as well.
set(U1C_SRC_BASE
  ${CMAKE_CURRENT_LIST_DIR}/base/assets.cpp
  ${CMAKE_CURRENT_LIST_DIR}/base/labels.cpp
  ${CMAKE_CURRENT_LIST_DIR}/base/threemf.cpp
  ${CMAKE_CURRENT_LIST_DIR}/util/et.cpp
  ${CMAKE_CURRENT_LIST_DIR}/util/fmt.cpp
  ${CMAKE_CURRENT_LIST_DIR}/util/fsio.cpp
  ${CMAKE_CURRENT_LIST_DIR}/util/html.cpp
  ${CMAKE_CURRENT_LIST_DIR}/util/scan.cpp
  ${CMAKE_CURRENT_LIST_DIR}/util/text.cpp)

set(U1C_SRC_PRESET_READER
  ${CMAKE_CURRENT_LIST_DIR}/components/preset_reader/machine_presets.cpp
  ${CMAKE_CURRENT_LIST_DIR}/components/preset_reader/override_fields.cpp
  ${CMAKE_CURRENT_LIST_DIR}/components/preset_reader/presets.cpp
  ${CMAKE_CURRENT_LIST_DIR}/components/preset_reader/process_presets.cpp
  ${CMAKE_CURRENT_LIST_DIR}/components/preset_reader/rules.cpp)

set(U1C_SRC_TEMPLATE_GEN
  ${CMAKE_CURRENT_LIST_DIR}/components/template_gen/template_gen.cpp)

set(U1C_SRC_CONFIG_MODIFIER
  ${CMAKE_CURRENT_LIST_DIR}/components/config_modifier/config_modifier.cpp
  ${CMAKE_CURRENT_LIST_DIR}/components/config_modifier/filament.cpp
  ${CMAKE_CURRENT_LIST_DIR}/components/config_modifier/migrate.cpp)

# Assembly core (built when any feature is on) + the mesh in-memory entry
# (MESH only, compiled into the same layer).
set(U1C_SRC_CONV_MESH_CORE
  ${CMAKE_CURRENT_LIST_DIR}/converters/mesh/assemble.cpp)
set(U1C_SRC_CONV_MESH_INMEM
  ${CMAKE_CURRENT_LIST_DIR}/converters/mesh/mesh.cpp)

set(U1C_SRC_CONV_STL
  ${CMAKE_CURRENT_LIST_DIR}/converters/stl/stl.cpp)

set(U1C_SRC_CONV_GLB
  ${CMAKE_CURRENT_LIST_DIR}/converters/glb/glb.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/glb/image.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/glb/paint.cpp)

set(U1C_SRC_CONV_THREEMF
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/apply_overrides.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/generic.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/geometry.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/layer_gcode.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/material_check.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/mixed_filament.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/object_metadata.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/pipeline.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/project_identity.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/source_validation.cpp
  ${CMAKE_CURRENT_LIST_DIR}/converters/threemf/single_shot.cpp)

set(U1C_SRC_ENGINE
  ${CMAKE_CURRENT_LIST_DIR}/engine/api.cpp
  ${CMAKE_CURRENT_LIST_DIR}/engine/sessions.cpp)
