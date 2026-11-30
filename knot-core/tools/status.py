#!/usr/bin/env python3
"""What a board is doing, over the one cable it has.

A board on a desk has no shell: the serial line is the whole interface, and once
it is running the only questions anyone can ask arrive as frames. This is those
questions in the order a person asks them, printed wide enough to read:

    ./status.py                      # the default port, three lines
    ./status.py -p /dev/cu.usbserial-XXXX
    ./status.py -a                   # a scan of what the radio can hear
    ./status.py -c                   # also run the tools a turn would use

`-a` costs the association for a couple of seconds, which is why it is not part of
the default: a working link is worth more than a list of neighbours.

A cable read is taken from the board it finds: the S3's USB Serial/JTAG drops
through a reset as the port opens, so `-w` there is the frame of a board that is
still booting. A board on the network answers over TCP without resetting
anything (`-p HOST:7373`), which is how to read the panel as it stands.
"""

import argparse
import json
import sys

from _runtime import install

install()

from knotlink import Link, LinkError, PortError


def show(readings):
    for key, value in readings.items():
        print(f"{key:13} {value if value is not None else '-'}")


def run_tools(link):
    """The same tool a turn would call, so the answers are the ones a turn would get."""
    print("\ntools")
    for op in ("resources", "storage"):
        text = link.call("board", json.dumps({"op": op}))

        if text is None:
            print(f"board {op:7} unavailable")
            continue

        for line in text.rstrip("\n").split("\n"):
            print(f"board {op:7} {line}")


def main(argv):
    parser = argparse.ArgumentParser(description="Read a board's state over the serial link.")
    parser.add_argument("-p", "--port", default=None, help="serial device (default: the only one)")
    parser.add_argument("-a", "--scan", action="store_true", help="list the APs the radio can hear")
    parser.add_argument("-c", "--call", action="store_true", help="also run the board's tools")
    parser.add_argument("-w", "--window", action="store_true", help="dump the panel's text")
    args = parser.parse_args(argv)

    try:
        link = Link(args.port)
    except (PortError, LinkError) as err:
        print(f"status: {err}", file=sys.stderr)
        return 1

    with link:
        show(link.status())

        if args.scan:
            row = link.request("get", "wifi.scan", timeout=15.0)
            print("\nscan")
            print(row.v if row and row.t == "cfg" else "-")

        if args.call:
            run_tools(link)

        if args.window:
            text = link.window()
            print("\npanel")
            print(text if text is not None else "-")

    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
