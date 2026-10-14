// Python formatting semantics (internal) — byte-level stability is part of the output contract.
#pragma once

#include <string>

#include "u1c/json.hpp"

namespace u1c::fmt {

// f"{x:g}" semantics: same rules as printf %g, except leading zeros in the
// exponent field are stripped (MSVC "1e-005" → "1e-05"). inf/nan as in C
// ("inf"/"nan").
std::string g(double v);

// json.dumps(obj, indent=2, ensure_ascii=False) semantics (no trailing newline)
std::string json_dump_py(const u1c::Json& j);

// str(v) (scalars): bool→True/False, float→shortest repr, null→"None"
std::string py_str(const u1c::Json& v);

// repr(v) (for f"{x!r}" / note messages): strings quoted (' preferred),
// elements inside containers also go through repr. The current data domain
// (scalars + shallow containers) matches CPython output.
std::string py_repr(const u1c::Json& v);

// repr(of an already str()-converted string) — in f"{raw!r}" raw is a str
// variable; whatever the original type was, repr always adds quotes
std::string py_repr_string(const std::string& s);

// dict.get(key) derivative: returns a pointer to the value on hit, nullptr when missing
const u1c::Json* jget(const u1c::Json& obj, std::string_view key);

// JSON text parsing (tolerates a utf-8-sig BOM); returns false on bad text, no throw
bool parse_json_text(std::string_view text, u1c::Json& out);

// round(x, 3) semantics (FE_TONEAREST ≈ banker's; binary floats almost never land on exact halves)
double round3(double x);

}  // namespace u1c::fmt
