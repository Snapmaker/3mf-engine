# 内核 10 目标自管理——根 CMakeLists.txt 在 third_party 之后 add_subdirectory(src)
# 挂载。功能开关（U1C_FEATURE_*）与逐产物开关默认值的推导在根上；分层裁剪
# 在这：conv_mesh 随 STL/MESH/GLB、conv_stl 随 STL、conv_glb 随 GLB、
# conv_threemf/engine 随 CONVERT、mesh.cpp 随 MESH。
# 分层（依赖自下而上；同级互不链接）：
#   u1c_base ── assets/threemf/labels + util（U1C_VERSION_STRING 住这层）
#   u1c_preset_reader ── rules/presets/machine_presets/process_presets
#   u1c_template_gen ⟂ u1c_config_modifier ── 两个组件平级
#   u1c_conv_mesh ── 组装核心（Scene 场景树→3MF；STL/MESH/GLB 共用，mesh.cpp 随 MESH）
#   u1c_conv_stl ── STL 文件前端（链 conv_mesh；后续 obj 等格式同形态）
#   u1c_conv_glb ── GLB 文件/内存前端（链 conv_mesh；解析层 vendored cgltf 单头，
#                  #define CGLTF_IMPLEMENTATION 编入本目标，不建独立三方目标）
#   u1c_conv_threemf ── 3MF→3MF 迁移管道（与 stl/mesh 平级不互链）
#   u1c_converters ── 注册表（集中 switch）
#   u1c_engine ── api/sessions（会话；STL_ONLY 下不建）
# STL_ONLY 裁剪依据 = stl_to_3mf 的链接闭包：u1c_engine 是唯一可裁层
#（api/sessions 仅被 pyd 与 CLI 的迁移路径引用）。
function(u1c_target t)
  # 函数体在调用方作用域求值——PROJECT_SOURCE_DIR 依赖内核作用域（本仓根
  # project(u1c)），仅限本目录及子目录内调用，挂载方不得跨作用域引用
  target_include_directories(${t}
    PUBLIC ${PROJECT_SOURCE_DIR}/include
           ${PROJECT_SOURCE_DIR}/third_party  # <nlohmann/json.hpp>
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
  if(MSVC)
    target_compile_options(${t} PRIVATE /utf-8 /W4 /permissive- /wd4996)
  endif()
endfunction()

# ── base：资产面（u1c::init/version）+ 3mf 容器 + 标签 + util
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
target_link_libraries(u1c_base PUBLIC pugixml miniz yaml-cpp)

# ── preset_reader：YAML 规则 + 预设快照（机型/工艺/耗材）+ 工艺键白名单表
add_library(u1c_preset_reader STATIC
  components/preset_reader/machine_presets.cpp
  components/preset_reader/override_fields.cpp
  components/preset_reader/presets.cpp
  components/preset_reader/process_presets.cpp
  components/preset_reader/rules.cpp)
u1c_target(u1c_preset_reader)
target_link_libraries(u1c_preset_reader PUBLIC u1c_base)

# ── template_gen：默认模板/装载/机型工艺覆盖（去 ctx 化）
add_library(u1c_template_gen STATIC components/template_gen/template_gen.cpp)
u1c_target(u1c_template_gen)
target_link_libraries(u1c_template_gen PUBLIC u1c_preset_reader)

# ── config_modifier：diff-to-system/对象挤出机重映射/工艺键迁移/耗材计划
add_library(u1c_config_modifier STATIC
  components/config_modifier/config_modifier.cpp
  components/config_modifier/filament.cpp
  components/config_modifier/migrate.cpp)
u1c_target(u1c_config_modifier)
target_link_libraries(u1c_config_modifier PUBLIC u1c_preset_reader)

# ── conv_mesh：组装核心（conv::detail::assemble；STL/MESH/GLB/CONVERT 共用
#    基础设施，任一开即建——通用 3MF 路径 generic.cpp 亦经此组装）——
#    mesh_to_3mf 内存网格入口（mesh.cpp）仅随 U1C_FEATURE_MESH 编入；内头
#    converters/mesh/assemble.h
# ── conv_stl：STL 零件 → 3MF 的 manifest/STL 文件前端（stl_to_3mf；随
#    U1C_FEATURE_STL，链组装核心）
# ── conv_glb：GLB → 3MF 的文件/内存前端（glb_to_3mf / glb_to_3mf_buffer；
#    随 U1C_FEATURE_GLB，链组装核心；cgltf v1.14 单头经 u1c_target 的 PUBLIC
#    third_party include 可见，CGLTF_IMPLEMENTATION 编入 glb.cpp 唯一 TU）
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

# ── conv_threemf：3MF→3MF 管道（会话/单发双路径共用 apply_overrides；
#    generic.cpp = 纯模型 3MF 的场景解析前端，组装侧链 conv_mesh——与
#    conv_stl 同形态的第三个 assemble 消费者）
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

# ── converters：注册表（集中 switch；Kind::Stl/Threemf 的统一分发）。
# 恒建（桥的统一挂点）；switch case 按功能 #if——功能宏唯一内核侧落点。
add_library(u1c_converters STATIC converters/converters.cpp)
u1c_target(u1c_converters)
target_compile_definitions(u1c_converters PRIVATE
  U1C_FEATURE_STL=$<BOOL:${U1C_FEATURE_STL}>
  U1C_FEATURE_GLB=$<BOOL:${U1C_FEATURE_GLB}>
  U1C_FEATURE_CONVERT=$<BOOL:${U1C_FEATURE_CONVERT}>)
if(U1C_FEATURE_MESH)
  target_link_libraries(u1c_converters PUBLIC u1c_conv_mesh)  # mesh 直调面不经 conv_stl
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

# ── engine：12 会话函数（api/sessions；桥只链接到这里）
if(U1C_FEATURE_CONVERT)
  add_library(u1c_engine STATIC
    engine/api.cpp
    engine/sessions.cpp)
  u1c_target(u1c_engine)
  target_link_libraries(u1c_engine PUBLIC u1c_converters)
endif()
