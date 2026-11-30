#!/usr/bin/env python3
"""Provision a board over the cable that is already there.

The board serves settings as Knot Link Protocol rows on one serial line: `get`,
`set` and `reset` up, `cfg` and `err` down. This tool writes one row and prints
the answer, so a fresh board with no network can be given its network and its key
without a build, a config file or a second cable.

It deliberately knows no setting names. The table lives in the firmware, and a
copy here would drift from it in silence.

    python3 tools/provision.py --port /dev/tty.usbserial-0001 set wifi.ssid HomeWifi
    python3 tools/provision.py --port /dev/tty.usbserial-0001 get wifi.status
    python3 tools/provision.py --port /dev/tty.usbserial-0001 call skill '{"op":"list"}'
    python3 tools/provision.py --port /dev/tty.usbserial-0001 meeting toggle
    python3 tools/provision.py --port /dev/tty.usbserial-0001 wipe memory
    python3 tools/provision.py --port /dev/tty.usbserial-0001 format sd

`ap` is the list of networks the board will try:

    python3 tools/provision.py --port /dev/tty.usbserial-0001 ap
    python3 tools/provision.py --port /dev/tty.usbserial-0001 ap add Office 12345678
    python3 tools/provision.py --port /dev/tty.usbserial-0001 ap forget Office

A network added this way does not have to be joined first, which is what makes a
board whose remembered names are all out of range able to learn a new one. The
board is told to rejoin straight away, so nothing has to be rebooted.

`call` runs one of the board's tools the way a turn would - the same function, the
same parser - so a skill or a site can be examined over the cable without spending
a conversation on it.

`wipe` takes `settings`, `memory`, `card` or `all`, and is the one verb here that
destroys: it is what puts a board back to a known state before a run, which a
reboot cannot do because a boot only ever adopts.

`format sd` (or `format tf`) FAT-formats the removable card only; internal flash
(`knotfs`) is not touched. Everything on the TF card is erased.

Needs pyserial, which the ESP-IDF Python environment already ships.
"""

import argparse
import sys

from _runtime import install

install()

from knotlink import DEFAULT_BAUD, Link, LinkError


def value_is_negative(argv):
    """A value may legitimately start with a minus: `-05:00` is a zone offset. The
    parser would read it as an option, so the `--` separator goes in front of it -
    the one place the two-argument form needs help."""
    at = argv.index("set") if "set" in argv else -1

    if at < 0 or len(argv) < at + 3 or not argv[at + 2].startswith("-"):
        return argv
    return argv[:at + 2] + ["--"] + argv[at + 2:]


def row_for(args):
    """The one row this command sends. `set` carries `name=value`, `get` a name."""
    if args.command == "get":
        return ("get", args.first)
    if args.command == "set":
        return ("set", f"{args.first}={args.second}")
    if args.command == "wipe":
        return ("wipe", args.first)
    if args.command == "format":
        return ("format", args.first or "sd")
    if args.command == "ap":
        return ("ap", " ".join(w for w in [args.first, args.second, *args.rest] if w))
    return ("reset", args.first or "")


def call(args):
    """One tool, run the way the model would, and the words it answered with.

    A tool that outlives `--timeout` is still running on the board: the link turns
    that into a refusal here rather than a hang, because the cable is the only
    place a person can find out what happened."""
    try:
        with Link(args.port, baud=args.baud) as link:
            text = link.call(args.first, args.second or "")
    except LinkError as err:
        print(f"no link: {err}", file=sys.stderr)
        return 2

    if text is None:
        print("no answer: is the board running, and is the cable the right one?",
              file=sys.stderr)
        return 1

    print(text, end="" if text.endswith("\n") else "\n")
    return 0


def key_cmd(args):
    """One key gesture, as a finger would make it: `A double` takes a photo, `B
    click` interrupts, `A long` comes home. The gesture lands in the same action
    a real press answers to, so a script can drive the board without the buttons."""
    try:
        with Link(args.port, baud=args.baud) as link:
            row = link.key(args.first, args.second, timeout=args.timeout)
    except LinkError as err:
        print(f"no link: {err}", file=sys.stderr)
        return 2

    if row is None:
        print("no answer: is the board running, and is the cable the right one?",
              file=sys.stderr)
        return 1

    print(row.v)
    return 0

def meeting(args):
    """The meeting's switch over Knot Link: an empty action reads, the rest asks
    the loop to open or close the folder. The row is the state after the
    request, not a promise that the folder has already moved."""
    try:
        with Link(args.port, baud=args.baud) as link:
            row = link.meeting(args.first or "status", timeout=args.timeout)
    except LinkError as err:
        print(f"no link: {err}", file=sys.stderr)
        return 2

    if row is None:
        print("no answer: is the board running, and is the cable the right one?",
              file=sys.stderr)
        return 1

    print(row.v)
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", required=True, help="serial device")
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD)
    parser.add_argument("--timeout", type=float, default=3.0)
    parser.add_argument("command",
                        choices=["get", "set", "reset", "call", "wipe", "format", "ap",
                                 "meeting", "key"])
    parser.add_argument("first", nargs="?",
                        help="get/set: the setting; call: the tool; wipe: the scope; "
                             "ap: add, forget, or nothing to list")
    parser.add_argument("second", nargs="?",
                        help="set: the value; call: the JSON object the model would send; "
                             "ap add: the network name")
    parser.add_argument("rest", nargs="*", help="ap add: the password")
    args = parser.parse_args(value_is_negative(argv))

    if args.command == "get" and not args.first:
        parser.error("get needs a setting name")
    if args.command == "call" and not args.first:
        parser.error("call needs a tool name")
    if args.command == "meeting" and args.first not in (
            None, "status", "start", "stop", "toggle", "on", "off"):
        parser.error("meeting takes start, stop, toggle or nothing")
    if args.command == "key" and (args.first not in ("A", "B") or
                                  args.second not in ("click", "double", "long")):
        parser.error("key takes A or B, then click, double or long")
    if args.command == "wipe" and args.first not in ("settings", "memory", "card", "all"):
        parser.error("wipe needs a scope: settings, memory, card or all")
    if args.command == "format" and args.first not in (None, "sd", "tf"):
        parser.error("format needs sd or tf")
    if args.command == "set" and (not args.first or args.second is None):
        parser.error("set needs a setting name and a value")
    if args.command == "ap" and args.first and args.first not in ("add", "forget"):
        parser.error("ap takes add <name> [pass], forget <name>, or nothing to list")
    if args.command == "ap" and args.first and not args.second:
        parser.error(f"ap {args.first} needs a network name")

    if args.command == "call":
        return call(args)
    if args.command == "meeting":
        return meeting(args)
    if args.command == "key":
        return key_cmd(args)

    t, v = row_for(args)

    try:
        with Link(args.port, baud=args.baud) as link:
            reply = link.request(t, v, timeout=args.timeout)
    except LinkError as err:
        print(f"no link: {err}", file=sys.stderr)
        return 2

    if reply is None:
        print("no answer: is the board running, and is the cable the right one?",
              file=sys.stderr)
        return 1

    if reply.t == "err":
        print(f"refused: {reply.v}", file=sys.stderr)
        return 1

    if args.command == "ap":
        print(reply.v)
        return 0

    print(f"{reply.k} = {reply.v}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
