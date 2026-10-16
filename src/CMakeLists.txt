# Kernel 10 targets self-managed - the root CMakeLists.txt mounts this file via
# add_subdirectory(src) after third_party. Feature toggles (U1C_FEATURE_*) and the
# derivation of per-artifact toggle defaults live at the root; layered trimming
# lives here: conv_mesh with STL/MESH/GLB, conv_stl with STL, conv_glb with GLB,
# conv_threemf/engine with CONVERT, mesh.cpp with MESH.
# Layers (dependencies bottom-up; siblings never link each other):
#   u1c_base ── assets/threemf/labels + util (U1C_VERSION_STRING lives on this layer)
#   u1c_preset_reader ── rules/presets/machine_presets/process_presets
#   u1c_template_gen ⟂ u1c_config_modifier ── two peer components
#   u1c_conv_mesh ── assembly core (Scene scene-tree→3MF; shared by STL/MESH/GLB, mesh.cpp with MESH)
#   u1c_conv_stl ── STL file front end (links conv_mesh; future formats like obj follow the same shape)
#   u1c_conv_glb ── GLB file/in-memory front end (links conv_mesh; parser layer is the vendored cgltf single header,
#                  #define CGLTF_IMPLEMENTATION compiled into this target, no separate third-party target)
#   u1c_conv_threemf ── 3MF→3MF migration pipeline (peer of stl/mesh, no cross-links)
#   u1c_converters ── registry (centralized switch)
#   u1c_engine ── api/sessions (sessions; not built under STL_ONLY)
# STL_ONLY trimming basis = link closure of stl_to_3mf: u1c_engine is the only
# trimmable layer (api/sessions is referenced only by the pyd and CLI migration
# paths).
function(u1c_target t)
  # The function body is evaluated in the caller's scope - PROJECT_SOURCE_DIR
  # depends on the kernel scope (this repo's root project(u1c)); call it only
  # within this directory and its subdirectories, mounting repos must not
  # reference it across scopes
  target_include_directories(${t}
    PUBLIC ${PROJECT_SOURCE_DIR}/include
           ${PROJECT_SOURCE_DIR}/third_party  # <nlohmann/json.hpp>
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
  if(MSVC)
    target_compile_options(${t} PRIVATE /utf-8 /W4 /permissive- /wd4996)
  endif()
endfunction()

# ── base: asset surface (u1c::init/version) + 3mf container + labels + util
add_library(u1c_base STATIC
  base/assets.cpp
  base/labels.cpp
  base/threemf.cpp
  util/et.cpp
  util/fmt.cpp
  util/fsio.cpp
  util/html.cpp
  util/scan.cpp
  util/text.cpp)
u1c_target(u1c_base)
target_compile_definitions(u1c_base PRIVATE U1C_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(u1c_base PUBLIC u1c_pugixml u1c_miniz yaml-cpp)

# ── preset_reader: YAML rules + preset snapshots (machine/process/filament) + process-key allowlist table
add_library(u1c_preset_reader STATIC
  components/preset_reader/machine_presets.cpp
  components/preset_reader/override_fields.cpp
  components/preset_reader/presets.cpp
  components/preset_reader/process_presets.cpp
  components/preset_reader/rules.cpp)
u1c_target(u1c_preset_reader)
target_link_libraries(u1c_preset_reader PUBLIC u1c_base)

# ── template_gen: default template / loading / machine-process overrides (ctx-free)
add_library(u1c_template_gen STATIC components/template_gen/template_gen.cpp)
u1c_target(u1c_template_gen)
target_link_libraries(u1c_template_gen PUBLIC u1c_preset_reader)

# ── config_modifier: diff-to-system / object-extruder remapping / process-key migration / filament planning
add_library(u1c_config_modifier STATIC
  components/config_modifier/config_modifier.cpp
  components/config_modifier/filament.cpp
  components/config_modifier/migrate.cpp)
u1c_target(u1c_config_modifier)
target_link_libraries(u1c_config_modifier PUBLIC u1c_preset_reader)

# ── conv_mesh: assembly core (conv::detail::assemble; shared infrastructure for
#    STL/MESH/GLB/CONVERT, built when any is on - the generic 3MF path generic.cpp
#    also assembles through it) - the mesh_to_3mf in-memory mesh entry (mesh.cpp)
#    is compiled in only with U1C_FEATURE_MESH; internal header
#    converters/mesh/assemble.h
# ── conv_stl: manifest/STL file front end for STL part → 3MF (stl_to_3mf; with
#    U1C_FEATURE_STL, links the assembly core)
# ── conv_glb: file/in-memory front end for GLB → 3MF (glb_to_3mf / glb_to_3mf_buffer;
#    with U1C_FEATURE_GLB, links the assembly core; the cgltf v1.14 single header
#    is visible via u1c_target's PUBLIC third_party include, CGLTF_IMPLEMENTATION
#    is compiled into glb.cpp as the only TU)
if(U1C_FEATURE_STL OR U1C_FEATURE_MESH OR U1C_FEATURE_GLB OR U1C_FEATURE_CONVERT)
  add_library(u1c_conv_mesh STATIC converters/mesh/assemble.cpp)
  u1c_target(u1c_conv_mesh)
  target_link_libraries(u1c_conv_mesh PUBLIC u1c_template_gen u1c_config_modifier)
  if(U1C_FEATURE_MESH)
    target_sources(u1c_conv_mesh PRIVATE converters/mesh/mesh.cpp)
  endif()
endif()
if(U1C_FEATURE_STL)
  add_library(u1c_conv_stl STATIC converters/stl/stl.cpp)
  u1c_target(u1c_conv_stl)
  target_link_libraries(u1c_conv_stl PUBLIC u1c_conv_mesh)
endif()
if(U1C_FEATURE_GLB)
  add_library(u1c_conv_glb STATIC converters/glb/glb.cpp)
  u1c_target(u1c_conv_glb)
  target_link_libraries(u1c_conv_glb PUBLIC u1c_conv_mesh)
endif()

# ── conv_threemf: 3MF→3MF pipeline (session/single-shot paths share
#    apply_overrides; generic.cpp = the scene-parsing front end for pure-model
#    3MF, assembly side links conv_mesh - a third assemble consumer shaped like
#    conv_stl)
if(U1C_FEATURE_CONVERT)
  add_library(u1c_conv_threemf STATIC
    converters/threemf/apply_overrides.cpp
    converters/threemf/generic.cpp
    converters/threemf/geometry.cpp
    converters/threemf/pipeline.cpp
    converters/threemf/single_shot.cpp)
  u1c_target(u1c_conv_threemf)
  target_link_libraries(u1c_conv_threemf
    PUBLIC u1c_conv_mesh u1c_template_gen u1c_config_modifier)
endif()

# ── converters: registry (centralized switch; unified dispatch of Kind::Stl/Threemf).
# Always built (the bridge's unified mount point); switch cases #if per feature -
# the feature macros' only kernel-side landing spot.
add_library(u1c_converters STATIC converters/converters.cpp)
u1c_target(u1c_converters)
target_compile_definitions(u1c_converters PRIVATE
  U1C_FEATURE_STL=$<BOOL:${U1C_FEATURE_STL}>
  U1C_FEATURE_GLB=$<BOOL:${U1C_FEATURE_GLB}>
  U1C_FEATURE_CONVERT=$<BOOL:${U1C_FEATURE_CONVERT}>)
if(U1C_FEATURE_MESH)
  target_link_libraries(u1c_converters PUBLIC u1c_conv_mesh)  # mesh direct-call surface bypasses conv_stl
endif()
if(U1C_FEATURE_STL)
  target_link_libraries(u1c_converters PUBLIC u1c_conv_stl)
endif()
if(U1C_FEATURE_GLB)
  target_link_libraries(u1c_converters PUBLIC u1c_conv_glb)
endif()
if(U1C_FEATURE_CONVERT)
  target_link_libraries(u1c_converters PUBLIC u1c_conv_threemf)
endif()

# ── engine: 12 session functions (api/sessions; the bridge links only here)
if(U1C_FEATURE_CONVERT)
  add_library(u1c_engine STATIC
    engine/api.cpp
    engine/sessions.cpp)
  u1c_target(u1c_engine)
  target_link_libraries(u1c_engine PUBLIC u1c_converters)
endif()
