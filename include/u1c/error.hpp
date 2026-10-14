// u1c 错误类型 —— 两级错误模型的载荷：
// - 业务判断级错误（校验/解析/容器/会话等用户侧可预期失败）经 result.hpp 的
//   Result<T> 显式返回，Error 即失败载荷（kind 分类 + message，文案即数据，
//   UI 会直接展示）；
// - 资产懒装载 Init 等残余路径仍以 throw Error(...) 抛出，由公开入口的
//   guarded() 漏斗兜成 Result（内核对外不抛）。
// Error 为纯值类型（不继承 std::exception）；各语言绑定的宿主异常映射归
// binding 所有（Python 侧见 u1cext.cpp 的 raise_py），内核不承载宿主契约。
#pragma once

#include <string>
#include <utility>

namespace u1c {

enum class ErrKind {
  InvalidArgument,  // 无效参数（未知机型 / 未知预设 / 长度不符…）
  Session,          // 无效会话句柄（"invalid session: N"）
  Threemf,          // 3mf 容器/条目级错误（坏 zip / 条目缺失…）
  Parse,            // 用户数据解析失败（非法 JSON/YAML/STL…）
  NotFound,         // 文件不存在 / 清单引用缺失
  Init,             // 资产缺失/装载失败（部署级；保留异常形态，漏斗兜底）
  Io,               // 读写输出失败
  Internal,         // 内部错误（漏斗捕获的 std::exception 等兜底归类）
};

struct Error {
  ErrKind kind;
  std::string message;

  Error(ErrKind k, std::string msg) : kind(k), message(std::move(msg)) {}
};

}  // namespace u1c
