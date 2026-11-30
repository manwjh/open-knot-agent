#!/usr/bin/env python3
"""Every `knot_log` message starts with a module tag.

The sink can default a line to `knot`, but a line that reaches the page
without its own tag is a line a debugger cannot filter. This scan checks the
format literals: a literal that carries a `%s` payload may start with `%`
(the caller's text carries the tag), every other literal starts with
`lowercase-tag:`.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
ROOTS = (
    ROOT / "knot-core" / "src",
    ROOT / "knot-core" / "platform",
    ROOT / "knot-core" / "port",
    ROOT / "boards" / "k10" / "main",
)
PATTERN = re.compile(
    r'\bknot_log\s*\(\s*KNOT_LOG_\w+\s*,\s*"((?:[^"\\]|\\.)*)"', re.S)
TAG = re.compile(r"^[a-z0-9_.-]+:")


def main() -> int:
    bad = []
    for root in ROOTS:
        for path in sorted(root.rglob("*")):
            if path.suffix not in (".c", ".h"):
                continue
            try:
                text = path.read_text(encoding="utf-8")
            except OSError:
                continue
            for match in PATTERN.finditer(text):
                literal = match.group(1)
                if literal.startswith("%"):
                    continue
                if not TAG.match(literal):
                    line = text.count("\n", 0, match.start()) + 1
                    rel = path.relative_to(ROOT)
                    bad.append(f"{rel}:{line}: {literal[:100]}")
    if bad:
        print("knot_log messages must begin with a module tag:")
        for item in bad:
            print("  " + item)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
