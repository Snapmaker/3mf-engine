# 3mf_engine.dll self-managed - mounted by the root U1C_BUILD_DLL switch.
# C ABI shim (cabi.cpp) for dynamic-loading hosts (Orca's U1Converter
# LoadLibrary usage, the mounting repo's LoadLibrary examples, other-language
# FFI). The kernel is not touched here: only serialization and
# error-to-message translation. Export surface = u1c_version / u1c_init /
# u1c_free + feature-trimmed u1c_stl_to_3mf (STL) / u1c_mesh_to_3mf (MESH)
# / u1c_glb_to_3mf (GLB) / u1c_convert_3mf_to_3mf (CONVERT, request-JSON
# single-shot path) + u1c_probe_3mf (CONVERT, 0=Project / 1=GenericModel);
# no session API - registry-surface layer, builds in single-feature configs.

# Not applicable under Emscripten (__declspec/__cdecl are the MSVC surface;
# wasm hosts use the mounting repo's embind bridge) - fail with a clear
# message instead of a __declspec syntax error.
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  message(FATAL_ERROR "3mf_engine.dll is not for the Emscripten toolchain: pass -DU1C_BUILD_DLL=OFF (wasm surface: the mounting repo's bindings/emscripten)")
endif()

add_library(3mf_engine SHARED cabi.cpp)
if(MSVC)
  target_compile_options(3mf_engine PRIVATE /utf-8 /W4 /permissive- /wd4996)
endif()
target_compile_definitions(3mf_engine PRIVATE
  U1C_FEATURE_STL=$<BOOL:${U1C_FEATURE_STL}>
  U1C_FEATURE_MESH=$<BOOL:${U1C_FEATURE_MESH}>
  U1C_FEATURE_GLB=$<BOOL:${U1C_FEATURE_GLB}>
  U1C_FEATURE_CONVERT=$<BOOL:${U1C_FEATURE_CONVERT}>)
target_link_libraries(3mf_engine PRIVATE u1c_converters)
