# tests self-managed - mounted by the root CMakeLists.txt's U1C_BUILD_TESTS toggle
# (the default-value derivation from features lives at the root). Five
# framework-free assert-style exes each follow their feature; an exe is not built
# when its feature is off:
#   u1c_tests      - migrate/geometry layer comparison dump (needs CONVERT; golden
#                    replay is driven by the consumer repo - snapmaker-3mf-agent's
#                    tests/replay.py)
#   u1c_threemf_tests - document/buffer/file comparison (needs CONVERT; generic
#                    mode: buffer ≡ file entries + report alignment / determinism /
#                    exit mutual exclusion / negatives)
#   u1c_mesh_tests - mesh_to_3mf_buffer in-memory output comparison (needs MESH;
#                    pack ≡ save entry consistency / report alignment / archive
#                    openability / determinism / exit mutual exclusion)
#   u1c_glb_tests  - glb_to_3mf_buffer comparison + transform/geometry/material
#                    correctness (needs GLB; a built-in GLB byte builder
#                    synthesizes cases on the fly)
#   u1c_stl_tests  - stl_to_3mf_buffer comparison (needs STL; binary/ASCII byte
#                    builders synthesize on the fly; report shape / determinism /
#                    multi-plate / negative cases)
# Python-side end-to-end (e2e/golden replay) lives in the consumer repo, not this
# CMake.
set(U1C_TEST_ASSET_ROOT "${PROJECT_SOURCE_DIR}" CACHE PATH "asset root for conversion tests")
set(U1C_TEST_PRESETS_DIR "${U1C_TEST_ASSET_ROOT}/presets/snapmaker" CACHE PATH "preset root for conversion tests")

add_executable(u1c_platform_tests platform_test.cpp)
target_include_directories(u1c_platform_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(u1c_platform_tests PRIVATE u1c_base ${CMAKE_DL_LIBS})
if(MSVC)
  target_compile_options(u1c_platform_tests PRIVATE /utf-8 /W4 /permissive-)
endif()
set(U1C_PLATFORM_TEST_ARGS)
if(TARGET 3mf_engine)
  add_dependencies(u1c_platform_tests 3mf_engine)
  list(APPEND U1C_PLATFORM_TEST_ARGS "$<TARGET_FILE:3mf_engine>")
  if(U1C_FEATURE_CONVERT)
    list(APPEND U1C_PLATFORM_TEST_ARGS engine)
  endif()
endif()
add_test(NAME u1c_platform COMMAND u1c_platform_tests ${U1C_PLATFORM_TEST_ARGS})
set_tests_properties(u1c_platform PROPERTIES LABELS platform)

function(u1c_conversion_test name target)
  add_test(NAME ${name} COMMAND ${target} "${U1C_TEST_ASSET_ROOT}" "${U1C_TEST_PRESETS_DIR}" ${ARGN})
  set_tests_properties(${name} PROPERTIES LABELS assets)
endfunction()

if(U1C_FEATURE_CONVERT)
  add_executable(u1c_tests m2_dump.cpp)
  if(MSVC)
    target_compile_options(u1c_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(u1c_tests PRIVATE u1c_conv_threemf)  # migrate layer + geometry comparison dump

  add_executable(u1c_threemf_tests threemf_buffer_test.cpp)
  if(MSVC)
    target_compile_options(u1c_threemf_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_threemf_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(u1c_threemf_tests PRIVATE u1c_conv_threemf ${CMAKE_DL_LIBS})
  if(TARGET 3mf_engine)
    add_dependencies(u1c_threemf_tests 3mf_engine)
    u1c_conversion_test(u1c_threemf u1c_threemf_tests "$<TARGET_FILE:3mf_engine>")
  else()
    u1c_conversion_test(u1c_threemf u1c_threemf_tests)
  endif()
endif()

if(U1C_FEATURE_MESH)
  add_executable(u1c_mesh_tests mesh_buffer_test.cpp)
  if(MSVC)
    target_compile_options(u1c_mesh_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_mesh_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(u1c_mesh_tests PRIVATE u1c_conv_mesh)  # mesh_to_3mf(_buffer) + ThreemfDoc::load
  u1c_conversion_test(u1c_mesh u1c_mesh_tests)
endif()

if(U1C_FEATURE_GLB)
  add_executable(u1c_glb_tests glb_buffer_test.cpp)
  if(MSVC)
    target_compile_options(u1c_glb_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_glb_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  # glb_to_3mf(_buffer) + ThreemfDoc::load + pugixml (propagated via u1c_base PUBLIC)
  target_link_libraries(u1c_glb_tests PRIVATE u1c_conv_glb)
  u1c_conversion_test(u1c_glb u1c_glb_tests)
endif()

if(U1C_FEATURE_STL)
  add_executable(u1c_stl_tests stl_buffer_test.cpp)
  if(MSVC)
    target_compile_options(u1c_stl_tests PRIVATE /utf-8 /W4 /permissive-)
  endif()
  target_include_directories(u1c_stl_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
  # stl_to_3mf_buffer + ThreemfDoc::load (propagated via u1c_conv_mesh→u1c_base PUBLIC)
  target_link_libraries(u1c_stl_tests PRIVATE u1c_conv_stl)
  u1c_conversion_test(u1c_stl u1c_stl_tests)
endif()
