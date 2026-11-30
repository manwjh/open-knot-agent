#!/usr/bin/env python3
"""Push or pull the boot mark on a board's LittleFS volume.

The file is `logo.hex`: 128 lines of 32 hex digits, one row of the 128x128
mark, the leftmost pixel in the high bit. The next boot draws it. Until the
volume is mounted, and whenever the file is missing or does not parse, the
panel draws the mark compiled into the firmware.

    python3 tools/logo-sync.py push --port /dev/cu.usbserial-*
    python3 tools/logo-sync.py push --port /dev/cu.usbserial-* --png path/to/mark.png
    python3 tools/logo-sync.py pull --port /dev/cu.usbserial-* --out logo.hex
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from _runtime import install

install()

from knotlib.fs_remote import pull_file, push_bytes
from knotlib.splash_logo import LOGO_VOLUME, SOURCE, from_png, hex_text
from knotlink import Link, LinkError


def cmd_push(args: argparse.Namespace) -> int:
    png = Path(args.png) if args.png else SOURCE
    if not png.is_file():
        raise SystemExit(f"missing artwork {png}")
    try:
        text = hex_text(from_png(png))
    except ImportError:
        raise SystemExit("logo-sync: pip install pillow")
    data = text.encode("ascii")
    try:
        with Link(args.port, baud=args.baud) as link:
            push_bytes(link, LOGO_VOLUME, data, args.timeout)
    except LinkError as err:
        print(f"link: {err}", file=sys.stderr)
        return 2
    print(f"pushed {LOGO_VOLUME} ({len(data)} B); the next boot draws it")
    return 0


def cmd_pull(args: argparse.Namespace) -> int:
    dest = Path(args.out)
    try:
        with Link(args.port, baud=args.baud) as link:
            data = pull_file(link, LOGO_VOLUME, args.timeout)
    except LinkError as err:
        print(f"link: {err}", file=sys.stderr)
        return 2
    dest.write_bytes(data)
    print(f"pulled {LOGO_VOLUME} -> {dest} ({len(data)} B)")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="serial device")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=30.0)

    sub = parser.add_subparsers(dest="cmd", required=True)

    push = sub.add_parser("push", help="fit a PNG and write logo.hex")
    push.add_argument("--png", help=f"artwork (default {SOURCE.name})")
    push.set_defaults(func=cmd_push)

    pull = sub.add_parser("pull", help="read logo.hex off the board")
    pull.add_argument("--out", default="logo.hex")
    pull.set_defaults(func=cmd_pull)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
