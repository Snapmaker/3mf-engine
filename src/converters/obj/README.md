# obj/（预留）

OBJ→3MF 转换器（第三个功能单元）的预留目录，当前为空——占位以表明
converters/ 下「一格式一目录」的扩展约定。

实现时的接入点（对齐现有转换器的形态）：

- 本目录成 `u1c_conv_obj` 目标（CMakeLists 的功能块）+ 独立功能开关
  `U1C_FEATURE_OBJ`；文件面解析完直调下沉的组装核心
  `u1c_conv_mesh`（[../mesh/assemble.h](../mesh/assemble.h) 的
  `conv::detail::assemble`——stl 同形态，无需复制组装管线）；
- 注册表 `src/converters/converters.cpp` 补 `Kind::Obj` 的 switch case
  （功能 #ifdef 三允许位置之一）；`include/u1c/converters.hpp` 的 `Kind`
  枚举同步登记；
- 桥导出面（pyd m.def / cabi dllexport / CLI 子命令）随功能裁。
