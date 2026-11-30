#!/usr/bin/env python3
"""L0 host scans after the C health binary: the documentation's own invariants,
the link library, the fstool limits, the factory tree, and the two source scans
that hold log messages and tags to their shape."""

import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def main() -> int:
    # The docs first: it is the cheapest check here and it reads the tree the
    # others are described in.
    for name in ("docs_test.py", "link_test.py", "fstool_text_test.py",
                 "factory_prompt_test.py", "log_english_test.py",
                 "log_tag_test.py", "english_test.py"):
        path = HERE / name
        rc = subprocess.run([sys.executable, str(path)], check=False).returncode
        if rc != 0:
            return rc
    return 0


if __name__ == "__main__":
    sys.exit(main())
