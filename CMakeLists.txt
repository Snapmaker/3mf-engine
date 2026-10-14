cmake_minimum_required(VERSION 3.24)

project(u1c VERSION 0.1.0 LANGUAGES C CXX)

# 内核版本对外可见（挂载方如 snapmaker-3mf-agent 的 WASM 制品 manifest 读取）
set(U1C_KERNEL_VERSION "${PROJECT_VERSION}" CACHE INTERNAL "u1c 内核版本")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------- 输出目录
# 仅 standalone 构建时设：测试 exe 落本仓 bin/，静态库落 build/lib。
# 被 add_subdirectory 挂载时绝不设——输出目录是目录属性、目标创建期取值，
# 此处设置会覆盖挂载方（bin/ 或 WASM 制品 lib）的输出约定。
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

# ---------------------------------------------------------------- 构建面配置
# 功能装配（R1）：STL→3MF / 内存网格→3MF / GLB→3MF / u1-convert 3MF 迁移是
# 四个可独立 cmake 配置、独立发布的功能单元。功能 #ifdef 只允许三处（红线）：
# 注册表 switch case（converters.cpp）/ 桥导出面（挂载方 bindings）/ CLI
# 子命令分发（挂载方）——内核函数体零 ifdef。
# 装配结果：
# - CONVERT=OFF → 不建 u1c_conv_threemf/u1c_engine；u1c_tests（migrate/
#   geometry 对照）默认翻 OFF（MESH/GLB 开则 u1c_mesh_tests/u1c_glb_tests 仍建）
# - STL=OFF → 不建 u1c_conv_stl，u1c_stl_tests 默认不建
# - MESH=OFF → conv_mesh 不编 mesh.cpp（组装核心仍随 STL/GLB 建），
#   u1c_mesh_tests 默认不建
# - GLB=OFF → 不建 u1c_conv_glb，u1c_glb_tests 默认不建
option(U1C_FEATURE_STL     "STL→3MF 功能（conv_stl + 注册表/桥/CLI 的 STL 面；独立发布单元）" ON)
option(U1C_FEATURE_MESH    "内存网格→3MF 功能（mesh_to_3mf 直调面；独立发布单元）" ON)
option(U1C_FEATURE_GLB     "GLB→3MF 功能（conv_glb + 注册表/桥/CLI 的 GLB 面 + embind 内存面；独立发布单元）" ON)
option(U1C_FEATURE_CONVERT "u1-convert 3MF 迁移功能（conv_threemf + 会话 engine + 桥迁移面；独立发布单元）" ON)

# 兼容废弃开关：U1C_STL_ONLY=ON → (STL=ON, MESH=ON, CONVERT=OFF)
if(U1C_STL_ONLY)
  set(U1C_FEATURE_STL ON CACHE BOOL "" FORCE)
  set(U1C_FEATURE_MESH ON CACHE BOOL "" FORCE)
  set(U1C_FEATURE_CONVERT OFF CACHE BOOL "" FORCE)
  message(DEPRECATION "U1C_STL_ONLY 已废弃：等价于 -DU1C_FEATURE_STL=ON -DU1C_FEATURE_MESH=ON -DU1C_FEATURE_CONVERT=OFF")
endif()

if(NOT U1C_FEATURE_STL AND NOT U1C_FEATURE_MESH AND NOT U1C_FEATURE_GLB AND NOT U1C_FEATURE_CONVERT)
  message(FATAL_ERROR "U1C_FEATURE_STL/U1C_FEATURE_MESH/U1C_FEATURE_GLB/U1C_FEATURE_CONVERT 至少需要开一个")
endif()

# ---------------------------------------------------------------- tests
# 测试 exe 自管理（tests/CMakeLists.txt；u1c_tests 随 CONVERT、u1c_mesh_tests
# 随 MESH、u1c_glb_tests 随 GLB、u1c_stl_tests 随 STL，功能关即不建对应 exe）。
# 预设快照由消费方自备：standalone 跑测试需临时放置 presets/（见 README）。
if(U1C_FEATURE_CONVERT OR U1C_FEATURE_MESH OR U1C_FEATURE_GLB OR U1C_FEATURE_STL)
  set(U1C_DEF_TESTS ON)
else()
  set(U1C_DEF_TESTS OFF)
endif()
option(U1C_BUILD_TESTS "构建测试 exe（u1c_tests 对照 dump 依赖 CONVERT；三个 buffer_test 各随其功能）" ${U1C_DEF_TESTS})

# ---------------------------------------------------------------- Emscripten
# WASM 全树异常表（JS EH）：静态库消费方依赖 C++ 异常支持，缺异常表则
# 最终链接后 throw 路径全成 abort。须在 third_party 与内核目标创建之前。
if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
  add_compile_options(-fexceptions)
endif()

# ---------------------------------------------------------------- third_party
# pugixml v1.14（只读 XML 解析；写路径一律字符串手术，不经 XML 序列化）
add_library(pugixml STATIC third_party/pugixml/pugixml.cpp)
target_include_directories(pugixml PUBLIC third_party/pugixml)

# miniz v3.0.2（zip 容器 + deflate；3.x 拆分源形态：miniz.c 是公共工具层）
add_library(miniz STATIC
  third_party/miniz/miniz.c
  third_party/miniz/miniz_tdef.c
  third_party/miniz/miniz_tinfl.c
  third_party/miniz/miniz_zip.c)
target_include_directories(miniz PUBLIC third_party/miniz)

# yaml-cpp v0.8.0
set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_FORMAT_SOURCE OFF CACHE BOOL "" FORCE)
set(YAML_CPP_INSTALL OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/yaml-cpp EXCLUDE_FROM_ALL)

# ---------------------------------------------------------------- 内核 10 目标
# 内核目标自管理（src/CMakeLists.txt；u1c_target 辅助、分层装配与功能裁剪
# 都在那）。根部只做挂载——须在 third_party 之后（u1c_base 直链三方库）。
add_subdirectory(src)

# ---------------------------------------------------------------- tests 挂载
if(U1C_BUILD_TESTS)
  add_subdirectory(tests)
endif()
