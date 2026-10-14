# u1c-kernel 构建说明

## 构建

CMake ≥ 3.24，C++17，无其他外部依赖（三方全 vendored）。

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

- standalone 时测试 exe 落 `bin/`，静态库落 `build/lib/`；
- 被宿主仓 `add_subdirectory` 挂载时不设输出目录，产物落挂载方约定位置；
- MSVC 下 `/utf-8 /W4 /permissive- /wd4996`（见 `src/CMakeLists.txt` 的
  `u1c_target`）。

## 预设快照（自测前置）

presets 由消费方自备、本仓永不入库。standalone 跑测试前把宿主仓的快照临时
放到缺省路径（`.gitignore` 已忽略 `presets/`）：

```powershell
Copy-Item -Recurse ..\snapmaker-3mf-agent\presets presets
```

未放置时：不依赖预设的用例照常，预设相关用例在首次使用处报
`ErrKind::Init`（预期行为）。

## 功能开关

四个可独立 cmake 配置、独立发布的功能单元（默认全 ON）：

| 开关 | 控制目标 | 关闭效果 |
|---|---|---|
| `U1C_FEATURE_STL` | `u1c_conv_stl` | 不建 conv_stl；u1c_stl_tests 默认不建 |
| `U1C_FEATURE_MESH` | conv_mesh 的 `mesh.cpp` | 组装核心仍随 STL/GLB 建；u1c_mesh_tests 默认不建 |
| `U1C_FEATURE_GLB` | `u1c_conv_glb` | 不建 conv_glb；u1c_glb_tests 默认不建 |
| `U1C_FEATURE_CONVERT` | `u1c_conv_threemf` + `u1c_engine` | 不建迁移管道与会话引擎；u1c_tests 默认不建 |

- 功能 #ifdef 红线只允许三处：注册表 switch case（`src/converters/converters.cpp`）、
  桥导出面（宿主仓 bindings）、CLI 子命令分发（宿主仓）——内核函数体零 ifdef；
- 废弃垫片 `U1C_STL_ONLY=ON` 等价 `STL=ON MESH=ON CONVERT=OFF`；
- 至少开一个功能，否则配置期 FATAL；
- `U1C_BUILD_TESTS`（默认随功能面推导）控制 4 个白盒测试 exe。

## Emscripten

Emscripten 工具链（emcmake）下内核树自动 `-fexceptions`——内核懒装载/
nlohmann/yaml-cpp 的抛点跨 TU，只在外层开异常表不完整，最终链接后 throw
路径会全成 abort。WASM 静态库制品线在宿主仓 snapmaker-3mf-agent。

## C++ 宿主对接

取三样：`include/u1c/`（7 个公开头）、内核静态库、
`third_party/nlohmann/json.hpp`（公开头 `u1c/json.hpp` 的依赖，头文件自洽）。
链接序（依赖在前）：

```
u1c_engine u1c_converters u1c_conv_threemf u1c_conv_stl u1c_conv_glb
u1c_conv_mesh u1c_config_modifier u1c_template_gen u1c_preset_reader u1c_base
pugixml miniz yaml-cpp
```

（`u1c_engine` 随 CONVERT；裁剪后的实际目标集按功能面取。）
运行期先 `u1c::init(asset_root, presets_dir)`——见 README「资产契约与 init」。

## 测试

4 个无框架 assert 式 exe（`tests/`），资产根/预设根自动探测：`bin/..` 有
`rules/` 即 standalone 仓根，否则试 `bin/../u1c-kernel`（宿主挂载布局）；
预设探 `bin/../presets/snapmaker`。m2_dump（`u1c_tests.exe`）是白盒对照
dumper，golden 回放由宿主仓 `tests/replay.py` 驱动（本仓 exe 落宿主 `bin/`）。

## 目录

```
u1c-kernel/
├─ CMakeLists.txt        根构建（standalone 判定/功能开关/third_party 挂载）
├─ include/u1c/          公开头（对外唯一面，7 个）
├─ src/                  纯 C++ 内核（零绑定代码；10 目标自管理见 src/CMakeLists.txt）
│  ├─ base/              资产面（init/version）+ 3mf 容器 + 标签
│  ├─ util/              et/fmt/fsio/html/scan/text
│  ├─ components/        preset_reader / template_gen / config_modifier
│  ├─ converters/        mesh（组装核心）/ stl / glb / threemf / 注册表
│  │  └─ obj/            预留（一格式一目录扩展约定）
│  └─ engine/            12 会话函数（api/sessions）
├─ rules/                u1_craft_migration.yaml + orca 全键表（资产权威）
├─ template/             snapmaker-u1-template.3mf（资产权威）
├─ third_party/          pugixml / miniz / yaml-cpp / nlohmann / cgltf
└─ tests/                4 个白盒测试 exe（presets 由消费方自备）
```

presets/ 预设快照**不在本仓**——消费方自备（见上「预设快照」）。
