# Native 3mf_engine shared library, mounted by the root U1C_BUILD_DLL switch.
# C ABI shim (cabi.cpp) for dynamic-loading hosts (Orca's U1Converter
# LoadLibrary usage, the mounting repo's LoadLibrary examples, other-language
# FFI). The kernel is not touched here: only serialization and
# error-to-message translation. Export surface = u1c_version / u1c_init /
# u1c_free + feature-trimmed u1c_stl_to_3mf (STL) / u1c_mesh_to_3mf (MESH)
# / u1c_glb_to_3mf (GLB) / u1c_threemf_to_3mf (CONVERT, request-JSON
# single-shot path) + u1c_probe_3mf (CONVERT, 0=Project / 1=GenericModel)
# + u1c_make_threemf_engine (CONVERT, C++ ThreemfEngine vtable face,
# include/u1c/threemf_engine.hpp, file and uncompressed-document conversion);
# no session API - front-end surface only, builds in single-feature configs.
#
# Two shapes, chosen by the root's U1C_MONOLITH switch:
#   layered (default) - thin shim linking the feature-trimmed conv front ends
#                       (wasm artifact keeps its per-target .a contract);
#   monolith          - the whole kernel plus the vendored deps (pugixml /
#                       miniz / yaml-cpp, same file sets as third_party)
#                       compiled straight into this one target, so a host
#                       tree's solution sees exactly one extra project.

# WebAssembly hosts use their own embind bridge instead of native shared libraries.
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  message(FATAL_ERROR "Native 3mf_engine libraries are not for Emscripten: pass -DU1C_BUILD_DLL=OFF (wasm surface: the mounting repo's bindings/emscripten)")
endif()

add_library(3mf_engine SHARED cabi.cpp)
target_link_libraries(3mf_engine PRIVATE u1c_threads)
set_target_properties(3mf_engine PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  C_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN YES)
if(MSVC)
  target_compile_options(3mf_engine PRIVATE /utf-8 /W4 /permissive- /wd4996)
endif()
target_compile_definitions(3mf_engine PRIVATE
  U1C_SHARED_EXPORTS
  U1C_FEATURE_STL=$<BOOL:${U1C_FEATURE_STL}>
  U1C_FEATURE_MESH=$<BOOL:${U1C_FEATURE_MESH}>
  U1C_FEATURE_GLB=$<BOOL:${U1C_FEATURE_GLB}>
  U1C_FEATURE_CONVERT=$<BOOL:${U1C_FEATURE_CONVERT}>)

if(U1C_MONOLITH)
  # Kernel source lists shared with the layered build (src/sources.cmake);
  # conv_mesh core is always in, the front ends follow their features.
  include(${PROJECT_SOURCE_DIR}/src/sources.cmake)
  set(U1C_MONO_SOURCES
    ${U1C_SRC_BASE}
    ${U1C_SRC_PRESET_READER}
    ${U1C_SRC_TEMPLATE_GEN}
    ${U1C_SRC_CONFIG_MODIFIER}
    ${U1C_SRC_CONV_MESH_CORE})
  if(U1C_FEATURE_MESH)
    list(APPEND U1C_MONO_SOURCES ${U1C_SRC_CONV_MESH_INMEM})
  endif()
  if(U1C_FEATURE_STL)
    list(APPEND U1C_MONO_SOURCES ${U1C_SRC_CONV_STL})
  endif()
  if(U1C_FEATURE_GLB)
    list(APPEND U1C_MONO_SOURCES ${U1C_SRC_CONV_GLB})
  endif()
  if(U1C_FEATURE_CONVERT)
    list(APPEND U1C_MONO_SOURCES ${U1C_SRC_CONV_THREEMF} ${U1C_SRC_ENGINE})
  endif()
  # Vendored deps compiled in (mirrors the third_party targets' file sets;
  # yaml-cpp globs follow upstream's src/*.cpp + src/contrib/*.cpp)
  list(APPEND U1C_MONO_SOURCES
    ${PROJECT_SOURCE_DIR}/third_party/pugixml/pugixml.cpp
    ${PROJECT_SOURCE_DIR}/third_party/miniz/miniz.c
    ${PROJECT_SOURCE_DIR}/third_party/miniz/miniz_tdef.c
    ${PROJECT_SOURCE_DIR}/third_party/miniz/miniz_tinfl.c
    ${PROJECT_SOURCE_DIR}/third_party/miniz/miniz_zip.c)
  file(GLOB U1C_MONO_YAML_CPP_SRC
    ${PROJECT_SOURCE_DIR}/third_party/yaml-cpp/src/*.cpp)
  file(GLOB U1C_MONO_YAML_CPP_CONTRIB
    ${PROJECT_SOURCE_DIR}/third_party/yaml-cpp/src/contrib/*.cpp)
  list(APPEND U1C_MONO_SOURCES ${U1C_MONO_YAML_CPP_SRC} ${U1C_MONO_YAML_CPP_CONTRIB})

  # Header browsing surface (listed in the IDE, never compiled): kernel
  # public + internal headers and the vendor headers the kernel includes
  # (yaml-cpp's public tree only - its src/ internals stay out).
  file(GLOB_RECURSE U1C_MONO_HEADERS CONFIGURE_DEPENDS
    ${PROJECT_SOURCE_DIR}/include/*.h
    ${PROJECT_SOURCE_DIR}/include/*.hpp
    ${PROJECT_SOURCE_DIR}/src/*.h
    ${PROJECT_SOURCE_DIR}/third_party/pugixml/*.hpp
    ${PROJECT_SOURCE_DIR}/third_party/miniz/*.h
    ${PROJECT_SOURCE_DIR}/third_party/nlohmann/*.hpp
    ${PROJECT_SOURCE_DIR}/third_party/cgltf/*.h)
  file(GLOB_RECURSE U1C_MONO_HEADERS_YAML
    ${PROJECT_SOURCE_DIR}/third_party/yaml-cpp/include/*.h)
  list(APPEND U1C_MONO_SOURCES ${U1C_MONO_HEADERS} ${U1C_MONO_HEADERS_YAML})

  target_sources(3mf_engine PRIVATE ${U1C_MONO_SOURCES})
  # VS solution explorer: mirror the repo layout (src/<layer>/...,
  # third_party/<lib>/...) instead of dumping every file into the flat
  # default "Source Files" filter; cabi.cpp stays at the project root.
  source_group(TREE "${PROJECT_SOURCE_DIR}" FILES ${U1C_MONO_SOURCES})
  target_include_directories(3mf_engine PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/third_party                # <nlohmann/json.hpp>
    ${PROJECT_SOURCE_DIR}/third_party/pugixml
    ${PROJECT_SOURCE_DIR}/third_party/miniz
    ${PROJECT_SOURCE_DIR}/third_party/yaml-cpp/include)
  target_compile_definitions(3mf_engine PRIVATE
    U1C_VERSION_STRING="${PROJECT_VERSION}"
    YAML_CPP_STATIC_DEFINE)
else()
  if(U1C_FEATURE_MESH)
    target_link_libraries(3mf_engine PRIVATE u1c_conv_mesh)
  endif()
  if(U1C_FEATURE_STL)
    target_link_libraries(3mf_engine PRIVATE u1c_conv_stl)
  endif()
  if(U1C_FEATURE_GLB)
    target_link_libraries(3mf_engine PRIVATE u1c_conv_glb)
  endif()
  if(U1C_FEATURE_CONVERT)
    target_link_libraries(3mf_engine PRIVATE u1c_conv_threemf)
  endif()
endif()

# Optional post-build deploy for host trees: Orca points this at resources/u1c
# so the dll lands beside the runtime assets without a host-side custom target.
set(U1C_DLL_DEPLOY_DIR "" CACHE PATH "post-build copy destination for the native shared library (empty = no copy)")
if(U1C_DLL_DEPLOY_DIR)
  add_custom_command(TARGET 3mf_engine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${U1C_DLL_DEPLOY_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:3mf_engine> ${U1C_DLL_DEPLOY_DIR}
    COMMENT "Copying 3mf_engine shared library to ${U1C_DLL_DEPLOY_DIR}"
    VERBATIM)
endif()
