"""Provenance gate: keep this repo free of slicer-upstream (AGPL/GPL) code.

Scans tracked text files (third_party/ and binaries excluded) for two
signals and exits 1 on any finding:

  1. GPL/AGPL license boilerplate (2+ distinct marker phrases in one file);
  2. #include lines pointing at slicer-upstream headers (libslic3r/,
     Format/3mf, Format/bbs_3mf, slic3r/).

Behavior-alignment comments that merely mention Orca/Bambu by name are
legitimate and never flagged. Run: python tools/check_provenance.py
"""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]

# Directories and tracked files that are not kernel-owned prose/code.
# The detector itself legitimately contains the marker phrases it scans for.
SKIP_PREFIXES = ("third_party/",)
SKIP_FILES = {"LICENSE", "NOTICE", "tools/check_provenance.py"}
TEXT_SUFFIXES = {".cpp", ".cc", ".cxx", ".hpp", ".h", ".c", ".py", ".yaml",
                 ".yml", ".json", ".md", ".txt", ".cmake", ".gitattributes"}

# GPL/AGPL boilerplate marker phrases; a file counts as a hit only when at
# least two distinct markers appear (single benign mentions stay silent).
BOILERPLATE_MARKERS = (
    "GNU General Public License",
    "GNU Lesser General Public License",
    "GNU Affero General Public License",
    "This program is free software",
    "Free Software Foundation",
    "WITHOUT ANY WARRANTY; without even the implied warranty",
    "Copyright (C) 19",
    "terms of the GPL",
)

# Slicer-upstream include roots; hitting one means code was pasted from an
# upstream tree (this repo vendors nothing from the slicer lineage).
UPSTREAM_INCLUDES = (
    "libslic3r/", "format/3mf", "format/bbs_3mf",
    "slic3r/gui", "slic3r/utils", "prusa/", "bambu/",
)

def tracked_files() -> list[Path]:
    """Return git-tracked text files relative paths under the repo."""
    out = subprocess.run(["git", "ls-files"], cwd=REPO, capture_output=True,
                         check=True).stdout.decode("utf-8")
    return [Path(line) for line in out.splitlines()
            if line and Path(line).suffix.lower() in TEXT_SUFFIXES]


def scan(rel: Path) -> list[str]:
    """Check one tracked file; return human-readable findings."""
    findings: list[str] = []
    if any(rel.parts[0] == p.rstrip("/") for p in SKIP_PREFIXES):
        return findings
    if rel.as_posix() in SKIP_FILES:
        return findings
    text = (REPO / rel).read_text(encoding="utf-8", errors="replace")

    hits = {m for m in BOILERPLATE_MARKERS if m.lower() in text.lower()}
    if len(hits) >= 2:
        findings.append(f"license boilerplate markers: {', '.join(sorted(hits))}")

    for i, line in enumerate(text.splitlines(), 1):
        s = line.strip()
        if s.startswith("#include") and any(
                u in s.lower() for u in UPSTREAM_INCLUDES):
            findings.append(f"upstream include L{i}: {s}")

    return findings


def main() -> int:
    """Scan all tracked text files; print grouped findings, exit 0/1."""
    bad = 0
    for rel in tracked_files():
        found = scan(rel)
        if found:
            bad += 1
            print(f"{rel.as_posix()}")
            for f in found:
                print(f"  - {f}")
    if bad:
        print(f"\nprovenance check FAILED: {bad} file(s) need review")
        return 1
    print("provenance check OK: no upstream code markers")
    return 0


if __name__ == "__main__":
    sys.exit(main())
