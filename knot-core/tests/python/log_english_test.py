#!/usr/bin/env python3
"""Log messages are English.

A log line's message is the format literal a sink writes; a payload a `%s`
carries (a speech transcript, a model answer, a meeting sentence) is data and
keeps whatever language it was said in. This scan checks the literals, not the
payload: a `knot_log(..., "%s", transcript)` is fine; a format literal that
contains non-ASCII text is not.

The scan covers the core, the platforms, the port and the K10's main. It is a
source check, so it runs on the host with the rest of L0.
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

# The first string after the level/stream: the message, not its payload.
PATTERNS = (
    re.compile(r'\bknot_log\s*\(\s*KNOT_LOG_\w+\s*,\s*"((?:[^"\\]|\\.)*)"', re.S),
    re.compile(r'\bESP_LOG[EIWD]\s*\(\s*[^,]+,\s*"((?:[^"\\]|\\.)*)"', re.S),
    re.compile(r'\bknot_view_note\s*\(\s*"((?:[^"\\]|\\.)*)"', re.S),
    re.compile(r'\bsay\s*\(\s*"((?:[^"\\]|\\.)*)"', re.S),
    re.compile(r'\bprintf\s*\(\s*"((?:[^"\\]|\\.)*)"', re.S),
    re.compile(r'\bfprintf\s*\(\s*[^,]+,\s*"((?:[^"\\]|\\.)*)"', re.S),
)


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
            for pattern in PATTERNS:
                for match in pattern.finditer(text):
                    literal = match.group(1)
                    if any(ord(ch) > 127 for ch in literal):
                        line = text.count("\n", 0, match.start()) + 1
                        rel = path.relative_to(ROOT)
                        bad.append(f"{rel}:{line}: {literal[:100]}")
    if bad:
        print("log messages must be English; these format literals are not:")
        for item in bad:
            print("  " + item)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
