#!/usr/bin/env python3
"""Export prompt files from a board (fs read of on-flash paths)."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from _runtime import install

install()

from knotlib.fs_remote import pull_file
from knotlib.prompt_parts import ALIASES, PARTS, hardware_seed_path, resolve_parts, seed_path
from knotlink import Link, LinkError


def cmd_list(_args: argparse.Namespace) -> int:
    for key, meta in PARTS.items():
        seed = seed_path(key)
        size = seed.stat().st_size if seed.is_file() else 0
        extra = ""
        if key == "env":
            board_half = hardware_seed_path()
            size = board_half.stat().st_size if board_half.is_file() else 0
            extra = f" + board {size} B"
        print(
            f"{key:8}  {meta['kind']:8}  {meta['volume']:22}  "
            f"seed {size:5} B{extra}  {seed.name}"
        )
    return 0


def cmd_export(args: argparse.Namespace) -> int:
    parts = resolve_parts(args.parts) if args.parts else list(PARTS.keys())
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    try:
        with Link(args.port, baud=args.baud) as link:
            for part in parts:
                meta = PARTS[part]
                data = pull_file(link, meta["volume"], args.timeout)
                dest = out_dir / meta["seed"]
                dest.write_bytes(data)
                print(f"exported {meta['volume']} -> {dest} ({len(data)} B)")
    except LinkError as err:
        print(f"link: {err}", file=sys.stderr)
        return 2
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="serial device (required for export)")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--timeout", type=float, default=30.0)

    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list").set_defaults(func=cmd_list)

    pull = sub.add_parser("export", help="pull prompt files from the board to a directory")
    pull.add_argument("--out", default="prompt-export")
    pull.add_argument(
        "parts",
        nargs="*",
        help=f"names or aliases (default: all); aliases: {', '.join(ALIASES)}",
    )
    pull.set_defaults(func=cmd_export)

    # Alias for muscle memory; same as export.
    legacy = sub.add_parser("pull", help=argparse.SUPPRESS)
    legacy.add_argument("--out", default="prompt-export")
    legacy.add_argument("parts", nargs="*")
    legacy.set_defaults(func=cmd_export)

    args = parser.parse_args(argv)
    if args.cmd != "list" and not args.port:
        parser.error(f"{args.cmd} needs --port")
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
