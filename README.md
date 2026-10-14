# u1c-kernel

Bambu 3mf → Snapmaker U1 **工艺参数迁移** C++ 内核（u1c）——纯内核仓：源码 +
规则/模板资产 + vendored 三方。供 snapmaker-3mf-agent 等宿主仓以 submodule
挂载集成，也支持 standalone 构建自测。

这不是格式转换器：U1 官方模板提供身份与硬件字段，内核只迁移**工艺白名单 +
几何 + 耗材**。115 个白名单字段（action: copy / remap_enum / enum_guard /
fix_zero / fix_negative / collapse_then_copy / skip）定义在
`rules/u1_craft_migration.yaml`——本仓核心资产。

## 四大能力

- **STL → 3MF 组装**：`u1c::conv::stl_to_3mf`（manifest v2 树形协议；内存字节版
  `stl_to_3mf_buffer`）；
- **内存网格 → 3MF**：`mesh_to_3mf` / `mesh_to_3mf_buffer`（免落盘直传；
  `MeshRequest` 资源表 + `SceneNode` 场景图）；
- **GLB → 3MF 组装**：`glb_to_3mf` / `glb_to_3mf_buffer`（glTF 2.0 二进制，
  纯内存进出，天然适配 wasm）；
- **3MF → 3MF 迁移**：`convert_3mf_to_3mf`（工程 3MF 工艺迁移 / 纯模型 3MF
  组装双模式单入口，`probe_3mf` 探测源形态）+ 会话引擎 `u1c::engine`（12
  会话函数）。

详细协议与边界见 `include/u1c/` 各头注释。桥接（pyd / CLI / DLL / embind）、
宿主示例、e2e 与 golden 回放、WASM 制品线在宿主仓 snapmaker-3mf-agent。

## 资产契约与 init

`u1c::init(asset_root, presets_dir = "")`（[include/u1c/u1c.hpp](include/u1c/u1c.hpp)）：

- `asset_root`：资产根，含 `rules/` 与 `template/`（随本仓携带）；
- `presets_dir`：预设快照目录（machine/filament/process 的父目录），
  **由消费方自备，本仓永不入库 presets**——空 = 缺省
  `<asset_root>/presets/snapmaker`（standalone 自测把快照临时放该路径即可，
  .gitignore 已忽略），非空须绝对路径；幂等、懒装载，缺资产在首次使用时报错。

资产权威：`rules/`、`template/` 以本仓为权威（与 u1-convert 双副本对拍口径）；
`presets/` 快照由各宿主仓维护（snapmaker-3mf-agent 仓根持权威副本）。

## standalone 构建与自测

```powershell
# 预设快照外借（不入库；来源：宿主仓仓根 presets/）
Copy-Item -Recurse ..\snapmaker-3mf-agent\presets presets

cmake -S . -B build -A x64
cmake --build build --config Release

bin\u1c_mesh_tests.exe
bin\u1c_glb_tests.exe
bin\u1c_stl_tests.exe
bin\u1c_tests.exe machines   # 逼出资产装载（rules/presets/template）
```

功能开关 `U1C_FEATURE_{STL,MESH,GLB,CONVERT}`（四个可独立配置、独立发布的
功能单元）与 `U1C_BUILD_TESTS` 详见 BUILD.md。golden 回放与四桥 e2e 由宿主仓
驱动，本仓测试 exe 是白盒对照层。

## 被挂载集成（submodule）

宿主仓挂载（参考 snapmaker-3mf-agent 根 CMakeLists）：

```cmake
set(U1C_KERNEL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/u1c-kernel" CACHE PATH "")
add_subdirectory("${U1C_KERNEL_DIR}")
```

- 内核自带 `project(u1c VERSION x.y.z)`，版本经缓存变量 `U1C_KERNEL_VERSION`
  对挂载方可见；
- 功能开关是普通 option 缓存：宿主要改默认值须在 `add_subdirectory` 之前
  `set(... CACHE BOOL ... FORCE)`；
- 被挂载时内核**不设任何输出目录变量**——产物落挂载方约定位置
  （目录属性在目标创建期取值）；
- Emscripten 构建下内核树自动加 `-fexceptions`（异常跨 TU，消费方依赖
  C++ 异常支持）；
- C++ 宿主对接：取 `include/u1c/` + 内核静态库 + `third_party/nlohmann/json.hpp`，
  链接序见 BUILD.md。

## 目录

见 BUILD.md 末尾的目录树。
