// u1c::Result — the value channel for business-level errors (upper half of the two-level
// error model): expected failures of user requests/user data (validation/parsing/
// container/session) are returned explicitly as Result, the failure payload being
// u1c::Error (typed code + diagnostic message, diagnostic text is data). Unexpected exceptions
// are converted by guarded() at public entry points when error allocation succeeds.
//
// The API aligns with std::expected<T, E> (C++23): has_value/value/error/value_or and
// Fail (≈ unexpected) correspond one-to-one. A future C++23 upgrade can replace this
// wholesale with
// `template <class T> using Result = std::expected<T, Error>;`, with fail() becoming a
// thin helper wrapping std::unexpected — call sites (if (!r) / r.value() / r.error() /
// return fail(...)) need zero changes. The only semantic difference: expected::value()
// throws bad_expected_access when there is no value, this implementation asserts — call
// sites always test has_value()/bool first.
// Monadic operations (and_then/or_else/transform) are not provided for now; the standard
// library fills them in at switch time.
#pragma once

#include <cassert>
#include <exception>
#include <optional>
#include <utility>
#include <variant>

#include "u1c/error.hpp"

namespace u1c {

// Failure carrier: implicitly convertible to any Result<T>, so that return fail(...)
// works under any Result return type (≈ std::unexpected<Error>)
struct Fail {
  Error error;
};

/** @return A failure with a stable code and diagnostic message. */
[[nodiscard]] inline Fail fail(ErrorCode code, std::string msg) { return Fail{make_error(code, std::move(msg))}; }

[[nodiscard]] inline Fail fail(Error e) { return Fail{std::move(e)}; }

template <class T>
class [[nodiscard]] Result {
 public:
  Result(T v) : v_(std::move(v)) {}            // success (implicit: return value;)
  Result(Fail f) : v_(std::move(f.error)) {}   // failure (entered only via Fail)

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

// Void specialization (for paths that only test success/failure, e.g. apply_*/save/open_source); ≈ expected<void, E>
template <>
class [[nodiscard]] Result<void> {
 public:
  Result() = default;                          // success
  Result(Fail f) : err_(std::move(f.error)) {}  // failure

  bool has_value() const { return !err_.has_value(); }
  explicit operator bool() const { return has_value(); }
  const Error& error() const { assert(!has_value()); return *err_; }

 private:
  std::optional<Error> err_;
};

// Public entry-point funnel: residual exceptions (bad_alloc /
// third-party escapes) → Result values. f()'s return type must already be Result<...>
// (write lambdas with an explicit -> Result<Json>, to prevent deduction failure when
// Fail and values are mixed). Explicit failures retain their code/message; std::exception is
// classified as Internal.
template <class F>
auto guarded(F&& f) -> decltype(f()) {
  try {
    return f();
  } catch (const std::exception& e) {
    return fail(u1c::ErrorCode::UnexpectedException, e.what());
  } catch (...) {
    return fail(u1c::ErrorCode::UnknownException, "unknown internal error");
  }
}

}  // namespace u1c
