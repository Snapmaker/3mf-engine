# Contributing

## License

This project is licensed under the Apache License 2.0 (see LICENSE). By
submitting a contribution you license it under Apache-2.0 as well.

## Provenance rules (important)

This codebase is an original, clean-room implementation. It must never
contain code copied from AGPL/GPL-lineage slicer sources — OrcaSlicer,
Bambu Studio, PrusaSlicer or Slic3r. Reading those sources to learn file
formats or field semantics is fine; copying code, comments or verbatim
data tables is not. Run `python tools/check_provenance.py` before
submitting — it flags upstream license boilerplate and upstream header
includes.

## Asset discipline

- `presets/` is never committed: preset snapshots are supplied by the
  consumer at runtime (see README).
- `rules/orca_field_labels.json` and `template/` are consumer-supplied
  the same way; the remaining `rules/` files are tracked here.
