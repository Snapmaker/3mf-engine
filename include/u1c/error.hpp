// u1c error type — payload of the two-level error model:
// - Business-level errors (user-side expected failures: validation/parsing/container/
//   session) are returned explicitly via result.hpp's Result<T>; Error is the failure
//   payload (kind classification + message, message text is data, displayed directly by
//   the UI);
// - Residual paths such as lazy loading of assets (Init) still throw Error(...), funneled
//   into a Result by guarded() at the public entry points (the kernel never throws
//   outward).
// Error is a pure value type (does not inherit std::exception); mapping to host
// exceptions for each language binding belongs to the binding (Python side: raise_py in
// u1cext.cpp), the kernel carries no host contract.
#pragma once

#include <string>
#include <utility>

namespace u1c {

enum class ErrKind {
  InvalidArgument,  // Invalid argument (unknown machine / unknown preset / length mismatch...)
  Session,          // Invalid session handle ("invalid session: N")
  Threemf,          // 3mf container/entry-level error (bad zip / missing entry...)
  Parse,            // User-data parse failure (malformed JSON/YAML/STL...)
  NotFound,         // File does not exist / manifest reference missing
  Init,             // Assets missing/load failure (deployment level; stays in throw form, caught by the funnel)
  Io,               // Output read/write failure
  Internal,         // Internal error (catch-all for std::exception etc. caught by the funnel)
  GlbColorLimitExceeded,  // GLB input contains more than 64 distinct sampled RGB colors
};

struct Error {
  ErrKind kind;
  std::string message;

  Error(ErrKind k, std::string msg) : kind(k), message(std::move(msg)) {}
};

}  // namespace u1c
