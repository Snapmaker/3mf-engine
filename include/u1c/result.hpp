// u1c::Result —— 业务级错误的值通道（两级错误模型的上半层）：
// 用户请求/用户数据的可预期失败（校验/解析/容器/会话）以 Result 显式返回，
// 失败载荷为 u1c::Error（kind + message，文案即数据）；资产懒装载 Init 与
// bad_alloc 等残余异常仍为异常形态，由公开入口的 guarded() 漏斗兜成 Result。
//
// API 对齐 std::expected<T, E>（C++23）：has_value/value/error/value_or 与
// Fail(≈ unexpected) 一一对应。将来升 C++23 可整体替换为
// `template <class T> using Result = std::expected<T, Error>;`，fail() 改为
// 包 std::unexpected 的薄助手——调用点（if (!r) / r.value() / r.error() /
// return fail(...)）零改动。唯一语义差异：expected::value() 无值时抛
// bad_expected_access，本实现为断言——调用点一律先判 has_value()/bool。
// monadic（and_then/or_else/transform）暂不提供，切换时由标准库补齐。
#pragma once

#include <cassert>
#include <exception>
#include <optional>
#include <utility>
#include <variant>

#include "u1c/error.hpp"

namespace u1c {

// 失败载体：可隐式转换为任意 Result<T>，使 return fail(...) 在任何
// Result 返回型下成立（≈ std::unexpected<Error>）
struct Fail {
  Error error;
};

[[nodiscard]] inline Fail fail(ErrKind k, std::string msg) {
  return Fail{Error(k, std::move(msg))};
}
[[nodiscard]] inline Fail fail(Error e) { return Fail{std::move(e)}; }

template <class T>
class [[nodiscard]] Result {
 public:
  Result(T v) : v_(std::move(v)) {}            // 成功（隐式：return 值;）
  Result(Fail f) : v_(std::move(f.error)) {}   // 失败（仅经 Fail 进入）

  bool has_value() const { return v_.index() == 0; }
  explicit operator bool() const { return has_value(); }

  const T& value() const& { assert(has_value()); return std::get<T>(v_); }
  T& value() & { assert(has_value()); return std::get<T>(v_); }
  T&& value() && { assert(has_value()); return std::get<T>(std::move(v_)); }

  const Error& error() const { assert(!has_value()); return std::get<Error>(v_); }

  template <class U>
  T value_or(U&& d) const& {
    return has_value() ? std::get<T>(v_) : static_cast<T>(std::forward<U>(d));
  }
  template <class U>
  T value_or(U&& d) && {
    return has_value() ? std::move(std::get<T>(v_)) : static_cast<T>(std::forward<U>(d));
  }

 private:
  std::variant<T, Error> v_;
};

// 无值版（apply_*/save/open_source 等只判成败的路径）；≈ expected<void, E>
template <>
class [[nodiscard]] Result<void> {
 public:
  Result() = default;                          // 成功
  Result(Fail f) : err_(std::move(f.error)) {}  // 失败

  bool has_value() const { return !err_.has_value(); }
  explicit operator bool() const { return has_value(); }
  const Error& error() const { assert(!has_value()); return *err_; }

 private:
  std::optional<Error> err_;
};

// 公共入口漏斗：残余异常（Init 懒装载 / bad_alloc / 第三方逃逸）→ Result 值。
// f() 的返回型必须已是 Result<...>（lambda 写显式 -> Result<Json>，防
// Fail 与值混排推导失败）。Error 原样保留 kind/message；std::exception 归为
// Internal。
template <class F>
auto guarded(F&& f) -> decltype(f()) {
  try {
    return f();
  } catch (Error& e) {
    return fail(std::move(e));
  } catch (std::exception& e) {
    return fail(ErrKind::Internal, e.what());
  } catch (...) {
    return fail(ErrKind::Internal, "未知内部错误");
  }
}

}  // namespace u1c
