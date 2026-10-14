# obj/ (reserved)

Reserved directory for the OBJ→3MF converter (the third feature unit),
currently empty — a placeholder marking the "one directory per format"
extension convention under converters/.

Entry points when implementing (aligned with the existing converters' shape):

- This directory becomes the `u1c_conv_obj` target (a CMakeLists feature
  block) + an independent feature switch `U1C_FEATURE_OBJ`; after file-surface
  parsing it calls straight into the sunk assembly core `u1c_conv_mesh`
  (`conv::detail::assemble` in [../mesh/assemble.h](../mesh/assemble.h) —
  same shape as stl, no need to duplicate the assembly pipeline);
- The registry `src/converters/converters.cpp` gains the `Kind::Obj` switch
  case (one of the three allowed #ifdef locations for features); the `Kind`
  enum in `include/u1c/converters.hpp` is registered in sync;
- The bridge export surfaces (pyd m.def / cabi dllexport / CLI subcommands)
  are trimmed with the feature.
