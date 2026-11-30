#!/usr/bin/env python3
"""The repository's prose is English.

The board still speaks Chinese: the page-command lexicon and the tests that
exercise it carry Chinese string data, and those are allowed. Everything a
reader reads as prose - documentation, comments, log text, page copy - is
English, so a Chinese sentence that slips back in is caught here rather than in
review.

The rule is deliberately blunt:

- a Chinese character anywhere in a text file fails, except
- `knot-core/tests/` (fixtures for the Chinese input path), and
- `knot-core/src/app/pagecmd.c`, where the Chinese words are string data and
  only the text outside string literals is checked.

Binary assets, certificates and generated bitmap data are not text and are
skipped by extension.
"""

import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

HAN = re.compile(r"[\u4e00-\u9fff]")
STRING = re.compile(r'"(?:\\.|[^"\\])*"')

TEXT_EXT = {
    ".c", ".h", ".py", ".md", ".html", ".css", ".js", ".sh", ".yml",
    ".yaml", ".txt", ".csv", ".toml", ".cmake", ".defaults", ".example",
}
SKIP_DIRS = {
    ".git", ".work", "build", "managed_components", "__pycache__",
    ".ruff_cache", ".pytest_cache", "assets", "certs", "patches",
}
# Chinese string data is expected here and only here.
ALLOW_PREFIX = ("knot-core/tests/",)
ALLOW_FILE = {"knot-core/src/app/pagecmd.c"}


def tracked_files():
    try:
        out = subprocess.run(["git", "-C", str(ROOT), "ls-files"],
                             capture_output=True, text=True, check=True).stdout
        return [ROOT / line for line in out.splitlines() if line]
    except (OSError, subprocess.CalledProcessError):
        found = []
        for directory, dirs, files in os.walk(ROOT):
            dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
            for name in files:
                found.append(Path(directory) / name)
        return found


def main() -> int:
    bad = []

    for path in tracked_files():
        rel = path.relative_to(ROOT).as_posix()
        if not path.is_file() or path.suffix not in TEXT_EXT:
            continue
        if rel.startswith(ALLOW_PREFIX) or any(f"/{d}/" in f"/{rel}" for d in SKIP_DIRS):
            continue

        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue

        for number, line in enumerate(text.splitlines(), 1):
            if rel in ALLOW_FILE:
                line = STRING.sub('""', line)
            if HAN.search(line):
                bad.append(f"  {rel}:{number}: {line.strip()[:120]}")

    if not bad:
        print("english: every page, comment and label outside the zh fixtures is English")
        return 0

    print("these lines contain Chinese outside the allowed fixtures:", file=sys.stderr)
    for line in bad:
        print(line, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
