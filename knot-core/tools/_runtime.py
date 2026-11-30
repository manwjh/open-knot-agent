"""Put `tools/` on sys.path so knotlink and knotlib import from any cwd."""

from __future__ import annotations

import sys
from pathlib import Path

_TOOLS = Path(__file__).resolve().parent


def install() -> None:
    root = str(_TOOLS)
    if root not in sys.path:
        sys.path.insert(0, root)
