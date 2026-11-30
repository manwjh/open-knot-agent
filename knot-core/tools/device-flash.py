#!/usr/bin/env python3
"""Product flash workflow: firmware, NVS, and knotfs as separate steps.

    python3 tools/device-flash.py layout
    python3 tools/device-flash.py app --port /dev/cu.usbserial-*
    python3 tools/device-flash.py app --port /dev/cu.usbserial-* --verify
    python3 tools/device-flash.py knotfs stage /tmp/knotfs-tree
    python3 tools/device-flash.py knotfs flash --port ...
    python3 tools/device-flash.py factory --port ...

Requires ESP-IDF on PATH. Build the board once (`boards/$KNOT_BOARD`, k10
by default) so `build/knotfs.bin` exists.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

from _runtime import install

install()

from knotlib.factory_volume import stage_factory_tree
from knotlib.flash_layout import flash_regions, parse_partitions
from knotlib.paths import IDF_PROJECT, KNOT_ROOT

BAUD = "460800"


def _chip() -> str:
    """The target the board says it builds, read from the build's own declaration.

    A second board means a second chip, and `sdkconfig.defaults` is where the
    build already commits to one; repeating it in the tooling would be a second
    copy that can disagree.
    """
    defaults = IDF_PROJECT / "sdkconfig.defaults"
    for line in defaults.read_text(encoding="utf-8").splitlines():
        if line.startswith("CONFIG_IDF_TARGET="):
            return line.split("=", 1)[1].strip().strip('"')
    return "esp32"


def _run(cmd: list[str], *, cwd: Path | None = None) -> None:
    print("+", " ".join(cmd), file=sys.stderr)
    subprocess.run(cmd, cwd=cwd or IDF_PROJECT, check=True)


def _esptool(port: str, *args: str) -> list[str]:
    return [sys.executable, "-m", "esptool", "--chip", _chip(), "--port", port, "--baud", BAUD, *args]


def _idf(*args: str, port: str | None = None) -> list[str]:
    cmd = ["idf.py"]
    if port:
        cmd.extend(["-p", port])
    cmd.extend(args)
    return cmd


def _port(args: argparse.Namespace) -> str:
    if not args.port:
        raise SystemExit("--port is required")
    return args.port


def cmd_layout(_: argparse.Namespace) -> None:
    for part in parse_partitions():
        print(
            f"{part.name:10} {part.subtype:8} "
            f"offset 0x{part.offset:06x}  size 0x{part.size:06x}  ({part.size} B)"
        )
    regions = flash_regions()
    print("\nProduct regions:")
    print(f"  code   → {regions['app'].name} @ 0x{regions['app'].offset:x}")
    print(f"  nvs    → {regions['nvs'].name} @ 0x{regions['nvs'].offset:x}")
    print(f"  volume → {regions['knotfs'].name} @ 0x{regions['knotfs'].offset:x}")


def _verify(port: str) -> None:
    """L1 over the cable, now that the board has the code it was flashed with."""
    _run([sys.executable, str(KNOT_ROOT / "tester" / "l1" / "check.py"),
          "--port", port], cwd=KNOT_ROOT)


def cmd_app(args: argparse.Namespace) -> None:
    port = _port(args)
    _run(_idf("app-flash", port=port))

    # A flash is the one moment someone is standing at the board and expects it
    # to come back. L1 is the level that asks the board itself, so it runs here
    # rather than being remembered later: the board has just been shown new code
    # and these are the questions that say whether it is the board we meant.
    if args.verify:
        _verify(port)


def cmd_firmware(args: argparse.Namespace) -> None:
    _run(_idf("flash", port=_port(args)))


def cmd_knotfs_stage(args: argparse.Namespace) -> None:
    out = Path(args.out_dir).resolve()
    stage_factory_tree(out)
    print(out)


def cmd_knotfs_build(_: argparse.Namespace) -> None:
    _run(_idf("build"))


def cmd_knotfs_flash(args: argparse.Namespace) -> None:
    bin_path = IDF_PROJECT / "build" / "knotfs.bin"
    if not bin_path.is_file():
        raise SystemExit(f"missing {bin_path}; run: device-flash knotfs build")
    _run(_idf("knotfs-flash", port=_port(args)))


def _erase_region(args: argparse.Namespace, key: str) -> None:
    part = flash_regions()[key]
    _run(
        _esptool(_port(args), "erase_region", f"0x{part.offset:x}", f"0x{part.size:x}"),
        cwd=KNOT_ROOT,
    )


def cmd_nvs_build(args: argparse.Namespace) -> None:
    idf = os.environ.get("IDF_PATH")
    if not idf:
        raise SystemExit("IDF_PATH is not set; source ESP-IDF export.sh")
    gen = Path(idf) / "components" / "nvs_flash" / "nvs_partition_generator" / "nvs_partition_gen.py"
    if not gen.is_file():
        raise SystemExit(f"missing {gen}")
    csv_path = Path(args.csv).resolve()
    out = Path(args.out).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    part = flash_regions()["nvs"]
    _run([sys.executable, str(gen), str(csv_path), str(out), str(part.size)], cwd=KNOT_ROOT)
    print(out)


def cmd_nvs_flash(args: argparse.Namespace) -> None:
    bin_path = Path(args.bin).resolve()
    if not bin_path.is_file():
        raise SystemExit(f"missing {bin_path}")
    part = flash_regions()["nvs"]
    _run(
        _esptool(_port(args), "write_flash", f"0x{part.offset:x}", str(bin_path)),
        cwd=KNOT_ROOT,
    )


def cmd_factory(args: argparse.Namespace) -> None:
    port = _port(args)
    _run(_idf("build"))
    _run(_idf("flash", port=port))
    _run(_idf("knotfs-flash", port=port))
    print(
        "Factory flash done (firmware + knotfs). Provision NVS over the cable.",
        file=sys.stderr,
    )


def cmd_erase_all(args: argparse.Namespace) -> None:
    if not args.yes:
        raise SystemExit("refusing full chip erase without --yes")
    _run(_esptool(_port(args), "erase_flash"), cwd=KNOT_ROOT)


def main() -> None:
    parser = argparse.ArgumentParser(description="Split flash workflow for knot-core boards")
    # `--port` is accepted before or after the verb: a person types the verb first
    # and the port second, which is the order every example here is written in.
    # SUPPRESS keeps a subparser from erasing a port the top level already took.
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--port", "-p", default=argparse.SUPPRESS,
                        help="serial port for esptool / idf.py")

    parser.add_argument("--port", "-p", help="serial port for esptool / idf.py")
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("layout", parents=[common],
                   help="print partition table").set_defaults(func=cmd_layout)
    p_app = sub.add_parser("app", parents=[common],
                           help="application only (idf.py app-flash)")
    p_app.add_argument("--verify", action="store_true",
                       help="run the L1 scan once the board comes back")
    p_app.set_defaults(func=cmd_app)
    sub.add_parser("firmware", parents=[common],
                   help="bootloader + partition table + app").set_defaults(func=cmd_firmware)

    p_knot = sub.add_parser("knotfs", parents=[common], help="LittleFS volume image")
    ksub = p_knot.add_subparsers(dest="knotfs_cmd", required=True)
    kstage = ksub.add_parser("stage", help="write factory tree from seeds to a directory")
    kstage.add_argument("out_dir")
    kstage.set_defaults(func=cmd_knotfs_stage)
    ksub.add_parser("build", help="build knotfs.bin via idf.py build").set_defaults(func=cmd_knotfs_build)
    ksub.add_parser("flash", help="idf.py knotfs-flash").set_defaults(func=cmd_knotfs_flash)
    ksub.add_parser("erase", help="erase the knotfs region only").set_defaults(
        func=lambda a: _erase_region(a, "knotfs")
    )

    p_nvs = sub.add_parser("nvs", parents=[common], help="NVS settings partition")
    nsub = p_nvs.add_subparsers(dest="nvs_cmd", required=True)
    nsub.add_parser("erase", help="erase NVS region").set_defaults(func=lambda a: _erase_region(a, "nvs"))
    nbuild = nsub.add_parser("build", help="nvs_partition_gen from csv")
    nbuild.add_argument("--csv", default=str(IDF_PROJECT / "factory" / "nvs.csv"))
    nbuild.add_argument("--out", default=str(IDF_PROJECT / "build" / "nvs.bin"))
    nbuild.set_defaults(func=cmd_nvs_build)
    nflash = nsub.add_parser("flash", help="write a built nvs.bin")
    nflash.add_argument("bin", nargs="?", default=str(IDF_PROJECT / "build" / "nvs.bin"))
    nflash.set_defaults(func=cmd_nvs_flash)

    sub.add_parser("factory", parents=[common],
                   help="build + firmware + factory knotfs").set_defaults(func=cmd_factory)
    p_erase = sub.add_parser("erase-all", parents=[common], help="full chip erase")
    p_erase.add_argument("--yes", action="store_true")
    p_erase.set_defaults(func=cmd_erase_all)

    args = parser.parse_args()
    skip_idf = args.command == "layout" or (
        args.command == "knotfs" and args.knotfs_cmd == "stage"
    )
    if not skip_idf and not shutil.which("idf.py"):
        raise SystemExit("idf.py not on PATH; source ESP-IDF export.sh")
    args.func(args)


if __name__ == "__main__":
    main()
