cmake_minimum_required(VERSION 3.24)

project(u1c VERSION 0.1.0 LANGUAGES C CXX)

# Kernel version is externally visible (read by the WASM artifact manifest of mounting repos such as snapmaker-3mf-agent)
set(U1C_KERNEL_VERSION "${PROJECT_VERSION}" CACHE INTERNAL "u1c kernel version")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static layers may also be embedded into a host's shared library.
add_library(u1c_threads INTERFACE)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  set(THREADS_PREFER_PTHREAD_FLAG ON)
  find_package(Threads REQUIRED)
  target_link_libraries(u1c_threads INTERFACE Threads::Threads)
endif()

# ---------------------------------------------------------------- output directory
# Set only in standalone builds: test exes land in this repo's bin/, static
# libraries in build/lib. Never set when mounted via add_subdirectory: output
# directories are directory properties captured at target creation, so setting
# them here would override the mounting repo's output conventions (bin/ or the
# WASM artifact lib).
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(U1C_BIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/bin")
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${U1C_BIN_DIR}")
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${U1C_BIN_DIR}")
  foreach(_cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${_cfg} "${U1C_BIN_DIR}")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_${_cfg} "${U1C_BIN_DIR}")
  endforeach()
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
endif()

# ---------------------------------------------------------------- build configuration
# Feature assembly (R1): STL→3MF / in-memory mesh→3MF / GLB→3MF / u1-convert 3MF
# migration are four feature units that can be cmake-configured and released
# independently. Feature #ifdefs are allowed in only two places (red line):
# the bridge export surface (the mounting repo's bindings) / CLI subcommand
# dispatch (mounting repo) - zero ifdef anywhere in the kernel tree.
# Assembly results:
# - CONVERT=OFF → u1c_conv_threemf/u1c_engine not built; u1c_tests (migrate/
#   geometry comparison) flips OFF by default (with MESH/GLB on, u1c_mesh_tests/
#   u1c_glb_tests are still built)
# - STL=OFF → u1c_conv_stl not built, u1c_stl_tests not built by default
# - MESH=OFF → conv_mesh compiles without mesh.cpp (the assembly core still
#   builds with STL/GLB), u1c_mesh_tests not built by default
# - GLB=OFF → u1c_conv_glb not built, u1c_glb_tests not built by default
option(U1C_FEATURE_STL     "STL→3MF feature (conv_stl + bridge/CLI STL surface; independently released unit)" ON)
option(U1C_FEATURE_MESH    "in-memory mesh→3MF feature (mesh_to_3mf direct-call surface; independently released unit)" ON)
option(U1C_FEATURE_GLB     "GLB→3MF feature (conv_glb + bridge/CLI GLB surface + embind in-memory surface; independently released unit)" ON)
option(U1C_FEATURE_CONVERT "u1-convert 3MF migration feature (conv_threemf + session engine + bridge migration surface; independently released unit)" ON)

# Deprecated compatibility toggle: U1C_STL_ONLY=ON → (STL=ON, MESH=ON, CONVERT=OFF)
if(U1C_STL_ONLY)
  set(U1C_FEATURE_STL ON CACHE BOOL "" FORCE)
  set(U1C_FEATURE_MESH ON CACHE BOOL "" FORCE)
  set(U1C_FEATURE_CONVERT OFF CACHE BOOL "" FORCE)
  message(DEPRECATION "U1C_STL_ONLY is deprecated: equivalent to -DU1C_FEATURE_STL=ON -DU1C_FEATURE_MESH=ON -DU1C_FEATURE_CONVERT=OFF")
endif()

if(NOT U1C_FEATURE_STL AND NOT U1C_FEATURE_MESH AND NOT U1C_FEATURE_GLB AND NOT U1C_FEATURE_CONVERT)
  message(FATAL_ERROR "at least one of U1C_FEATURE_STL/U1C_FEATURE_MESH/U1C_FEATURE_GLB/U1C_FEATURE_CONVERT must be enabled")
endif()

# ---------------------------------------------------------------- tests
# Test exes are self-managed (tests/CMakeLists.txt; u1c_tests follows CONVERT,
# u1c_mesh_tests follows MESH, u1c_glb_tests follows GLB, u1c_stl_tests follows
# STL - an exe is not built when its feature is off).
# Preset snapshots are supplied by the consumer: running tests standalone
# requires placing presets/ temporarily (see README).
if(U1C_FEATURE_CONVERT OR U1C_FEATURE_MESH OR U1C_FEATURE_GLB OR U1C_FEATURE_STL)
  set(U1C_DEF_TESTS ON)
else()
  set(U1C_DEF_TESTS OFF)
endif()
option(U1C_BUILD_TESTS "build test exes (the u1c_tests comparison dump needs CONVERT; the three buffer_test exes each follow their feature)" ${U1C_DEF_TESTS})

# ---------------------------------------------------------------- monolith
# Compile the whole kernel AND the vendored deps (pugixml/miniz/yaml-cpp)
# straight into the single 3mf_engine dll - one project in a host tree's
# solution, no per-layer static libs. Opt-in for DLL hosts (Orca); the layered
# default stays because the wasm artifact needs the per-target .a outputs.
option(U1C_MONOLITH "compile kernel + vendored deps into the single 3mf_engine target (DLL hosts; the layered default stays for wasm per-layer .a)" OFF)
if(U1C_MONOLITH)
  if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
    message(FATAL_ERROR "U1C_MONOLITH is not for the Emscripten toolchain: the wasm artifact needs the layered per-target .a outputs")
  endif()
  set(U1C_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(U1C_BUILD_DLL ON CACHE BOOL "" FORCE)
endif()

# ---------------------------------------------------------------- Emscripten
# WASM whole-tree exception tables (JS EH): static-library consumers depend on
# C++ exception support; without the tables every throw path becomes abort after
# the final link. Must come before third_party and kernel targets are created.
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  add_compile_options(-fexceptions)
endif()

# ---------------------------------------------------------------- third_party
# Vendored targets carry the u1c_ prefix so a consumer tree that vendors the
# same library (Orca's deps miniz, for one) never collides on target names.
# Skipped under U1C_MONOLITH - cabi compiles the vendored sources straight
# into the dll instead (same file sets).
if(NOT U1C_MONOLITH)
  # pugixml v1.14 (read-only XML parsing; write paths always do string surgery, never XML serialization)
  add_library(u1c_pugixml STATIC third_party/pugixml/pugixml.cpp)
  target_include_directories(u1c_pugixml PUBLIC third_party/pugixml)

  # miniz v3.0.2 (zip container + deflate; 3.x split-source layout: miniz.c is the common utility layer)
  add_library(u1c_miniz STATIC
    third_party/miniz/miniz.c
    third_party/miniz/miniz_tdef.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_zip.c)
  target_include_directories(u1c_miniz PUBLIC third_party/miniz)

  # yaml-cpp v0.8.0
  set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_FORMAT_SOURCE OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_INSTALL OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/yaml-cpp EXCLUDE_FROM_ALL)
endif()

# ---------------------------------------------------------------- layered build
# Kernel targets are self-managed (src/CMakeLists.txt; the u1c_target helper,
# layered assembly and feature trimming all live there). The root only mounts
# them - must come after third_party (u1c_base links third-party libs directly).
# Skipped under U1C_MONOLITH - cabi compiles the same source lists straight
# into the dll (src/sources.cmake is shared between the two shapes).
if(NOT U1C_MONOLITH)
  add_subdirectory(src)

  # ── consumer aggregate: single link target embedding the whole kernel (full
  #  closure under the current feature switches). Mounting repos should link
  #  projectcore::engine instead of referencing the ten internal targets by name.
  add_library(projectcore_engine INTERFACE)
  add_library(projectcore::engine ALIAS projectcore_engine)
  set(U1C_AGGREGATE_LIBS u1c_pugixml u1c_miniz yaml-cpp)
  if(U1C_FEATURE_STL)
    list(APPEND U1C_AGGREGATE_LIBS u1c_conv_stl)
  endif()
  if(U1C_FEATURE_GLB)
    list(APPEND U1C_AGGREGATE_LIBS u1c_conv_glb)
  endif()
  if(U1C_FEATURE_MESH)
    list(APPEND U1C_AGGREGATE_LIBS u1c_conv_mesh)
  endif()
  if(U1C_FEATURE_CONVERT)
    list(APPEND U1C_AGGREGATE_LIBS u1c_conv_threemf u1c_engine)
  endif()
  target_link_libraries(projectcore_engine INTERFACE ${U1C_AGGREGATE_LIBS})
endif()

# ---------------------------------------------------------------- 3mf_engine (.dll)
# C ABI shim (bindings/cabi): dynamic-loading delivery channel for hosts such
# as Orca (runtime LoadLibrary) and other-language FFI; self-managed target.
option(U1C_BUILD_DLL "build the native 3mf_engine shared library (.dll/.dylib/.so)" ON)
if(U1C_BUILD_DLL)
  add_subdirectory(bindings/cabi)
endif()

# yaml-cpp 0.8.0 relies on the transitive <cstdint> include dropped by GCC 15.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "15")
  if(U1C_MONOLITH)
    set(_u1c_yaml_target 3mf_engine)
  else()
    set(_u1c_yaml_target yaml-cpp)
  endif()
  set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/yaml-cpp/src/emitterutils.cpp"
    TARGET_DIRECTORY ${_u1c_yaml_target}
    APPEND PROPERTY COMPILE_OPTIONS -include cstdint)
  unset(_u1c_yaml_target)
endif()

# ---------------------------------------------------------------- tests mounting
if(U1C_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
