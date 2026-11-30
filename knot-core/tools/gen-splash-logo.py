#!/usr/bin/env python3
"""Build `src/view/splash_logo.c`: the built-in mark the boot picture draws
before the volume is mounted, and the bytes seeded into `logo.hex` when that
file is absent.

The source is `assets/logo/xknot-mark.png`. The mark is cropped to the pixels it
actually covers and fitted into the 128x128 square the boot layout reserves for
it, so the artwork may be drawn on any canvas and still land centred.

    python3 tools/gen-splash-logo.py

The output is what is committed; the build never reads the PNG. A mark for a
board already in the field is `tools/logo-sync.py`, which writes `logo.hex` on
the volume and leaves this table as the fallback.
"""

import sys

from _runtime import install

install()

from knotlib.splash_logo import SOURCE, c_source, from_png
from knotlib.paths import KNOT_ROOT

OUTPUT = KNOT_ROOT / "src" / "view" / "splash_logo.c"


def main() -> None:
    try:
        text = c_source(from_png(SOURCE))
    except ImportError:
        sys.exit("gen-splash-logo: pip install pillow")
    OUTPUT.write_text(text)
    print(f"gen-splash-logo: {OUTPUT.relative_to(KNOT_ROOT)}")


if __name__ == "__main__":
    main()
