// Converter registry (centralized switch) — deliberately no virtual base
// class / self-registration: the source-file-level enumeration makes the
// entry point for adding formats obvious at a glance, and it avoids
// cross-translation-unit static initialization order issues. The single
// kernel-side landing point for feature switches = the switch cases here
// (red line #8: no feature #ifdef may appear outside the bridge export
// surface / CLI dispatch; a trimmed case's Kind falls to default returning
// fail "unknown converter type"; in the MESH-only config every case is
// trimmed and the whole switch is #if'd away with them — still the same
// single landing point).
#include "u1c/converters.hpp"
#include "u1c/error.hpp"

namespace u1c::conv {

Result<Json> convert(Kind kind, const ThreemfRequest& req) {
#if U1C_FEATURE_CONVERT || U1C_FEATURE_STL || U1C_FEATURE_GLB
  switch (kind) {
#if U1C_FEATURE_CONVERT
    case Kind::Threemf:
      return threemf_to_3mf(req);
#endif
#if U1C_FEATURE_STL
    case Kind::Stl:
      return stl_to_3mf(req.source, req.output);
#endif
#if U1C_FEATURE_GLB
    case Kind::Glb:
      return glb_to_3mf(req.source, req.output);
#endif
    default:
      break;
  }
#else
  (void)kind;
  (void)req;  // MESH-only config: the registry has no cases (the two parameters remain only for the error path), fall straight through below
#endif
  return fail(ErrKind::InvalidArgument, "unknown converter type");
}

}  // namespace u1c::conv
