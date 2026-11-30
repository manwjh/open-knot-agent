"""The link: cutting a byte stream into rows, and the session start.

Two things live here rather than above it. Cutting, because a line arriving in
halves or three at a time is a property of the cable, not of the protocol. And
the start of a session, because a board that is still booting must be waited
for, and waiting is the transport's business.
"""

import time

from . import frame
from .port import DEFAULT_BAUD, PortError, open_port


class LinkError(Exception):
    """The link could not start, or the board stopped answering."""


def answers(row, k):
    """Whether this row can be the answer to the question asked about `k`.

    The board names the setting in `k` on a `cfg`, so that is exact. A refusal
    carries no `k` and puts the name at the front of its words instead - `console.c`
    writes `<key>: <why>` - so it is read from there. A refusal that names no key
    at all ("bad frame") answers nobody, and is taken by everybody: skipping it
    would turn a refusal into silence.
    """
    if row.k:
        return row.k == k

    named, sep, _ = row.v.partition(": ")

    return not sep or named == k


def setting_of(t, v):
    """The setting a request names, or None when the request names none.

    `get` carries the name alone; `set` carries `name=value`, and only the first
    `=` separates, because a token may hold one. Anything else (`ap`, `fs`,
    `board`) answers in its own shape and is matched by type alone.
    """
    if t == "get":
        return v or None
    if t == "set":
        name, sep, _ = v.partition("=")

        return name if sep and name else None
    return None


# What a person asks a board on a desk when something is wrong, in the order the
# answers are read: can it reach anything, does it know the hour, has it room.
STATUS_KEYS = (
    "settings.status",
    "wifi.status",
    "clock.status",
    "clock.now",
    "ram.status",
)

# A `cfg` the board sends without being asked. It arrives at boot and on every
# socket attach, so a request that names no key - `ap`, `wipe`, `format` - has to
# skip it rather than report the prompt's state as its answer.
UNSOLICITED = ("prompt.boot",)


class LineReader:
    """Bytes in, whole lines out. An overlong line is dropped whole.

    Dropping is the spec's rule, not an optimisation: a half line is never
    interpreted, because interpreting half a frame is how a value becomes a
    different value. The drop outlives the read that noticed it, because the rest
    of the line arrives later and would otherwise be read as a row of its own.
    """

    def __init__(self, limit=frame.MAX_LINE):
        self.limit = limit
        self._buffer = bytearray()
        self._dropping = False
        self.overlong = 0    # lines thrown away for being past the limit

    def feed(self, data):
        self._buffer += data
        lines = []

        while True:
            end = self._buffer.find(b"\n")

            if end < 0:
                if not self._dropping and len(self._buffer) + 1 > self.limit:
                    self._dropping = True
                    self.overlong += 1
                if self._dropping:
                    self._buffer.clear()
                break

            if self._dropping:
                self._dropping = False
                del self._buffer[:end + 1]
                continue

            line = bytes(self._buffer[:end])
            del self._buffer[:end + 1]

            if len(line) + 1 > self.limit:
                self.overlong += 1
                continue
            if line.strip():
                lines.append(line)

        return lines


class Link:
    """One conversation with one board, over a `Port`."""

    def __init__(self, port=None, baud=DEFAULT_BAUD, virtual=False, on_text=None):
        try:
            self.port = open_port(port, baud=baud, virtual=virtual)
        except PortError as err:
            raise LinkError(str(err)) from None

        self.name = getattr(self.port, "path", self.port.name)
        self.on_text = on_text
        self._reader = LineReader()
        self._death = None


    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()

    def close(self):
        self.port.close()

    def send(self, t, v="", k=None, id=None):
        try:
            self.port.write(frame.encode(t, v, k=k, id=id))
        except PortError as err:
            raise LinkError(str(err)) from None
        except frame.FrameError as err:
            raise LinkError(str(err)) from None

    def read(self, timeout=0.2):
        """Every row that arrives within `timeout`. Text lines go to `on_text`.

        A transport that dies mid-read still hands back what it had already
        carried, and the failure is raised on the next call: the empty `say`
        that ends an answer is the row a caller can least afford to lose, and a
        socket close is the ordinary way a rebooting board ends a turn.
        """
        if self._death is not None:
            death, self._death = self._death, None
            raise LinkError(death)

        deadline = time.monotonic() + timeout
        rows = []

        while True:
            left = deadline - time.monotonic()
            try:
                chunk = self.port.read(4096, max(left, 0))
            except PortError as err:
                if not rows:
                    raise LinkError(str(err)) from None
                self._death = str(err)
                return rows

            if chunk:
                for line in self._reader.feed(chunk):
                    if not line.startswith(b"{"):
                        if self.on_text:
                            self.on_text(line.decode("utf-8", "replace"))
                        continue
                    try:
                        rows.append(frame.decode(line))
                    except frame.FrameError:
                        # A line that starts as a frame and is not one is a
                        # truncated or bare message; show it rather than hide it.
                        if self.on_text:
                            self.on_text(line.decode("utf-8", "replace"))

            if time.monotonic() >= deadline:
                return rows

    def wait_for(self, types, timeout=3.0, k=None, ignore=()):
        """The first row whose type is in `types`, or None when time runs out.

        `k` narrows the wait to the answer of one question. A board answers in
        the order it was asked, but a busy one answers late, and a row that turns
        up late is the answer to the *previous* question; a caller that took the
        first row of a type would count that value as its own. This is not
        hypothetical - a run of `l1/cut.py` read a stale row as a fresh one and
        reported a board that had not answered at all.

        `ignore` names the `k` of rows that are never an answer, so a request
        that names no key does not take an unsolicited `cfg` for its reply.
        """
        deadline = time.monotonic() + timeout

        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None

            for row in self.read(min(left, 0.2)):
                if row.t in types and row.k not in ignore and (
                        not k or answers(row, k)):
                    return row

    def cancel(self, timeout=1.0):
        """Stop the turn in flight, and return the board's `err` row.

        The board drops the words rather than holding them, so asking again after
        a stop will not resume what was stopped. Silence means nothing was open:
        a stop pressed twice is not a fault, so there is no refusal to read.
        """
        self.send("cancel")
        return self.wait_for(("err",), timeout)

    def request(self, t, v="", k=None, timeout=3.0):
        """One settings row out, its answer in: `cfg` or `err`, whichever is first.

        Both are answers, and a caller that waited only for `cfg` would hang on
        the refusal that explains what to fix.

        The reply is matched against the key that was asked for, not just its
        type: a request that timed out leaves its answer in flight, and that
        answer arrives while the next question is being asked. Two readings in a
        row are enough to see it.
        """
        asked = setting_of(t, v)
        self.send(t, v, k=k)
        return self.wait_for(("cfg", "err"), timeout, k=asked, ignore=UNSOLICITED)

    def window(self, timeout=3.0):
        """The panel's text, as the board draws it: one string, rows on `\\n`.

        The dump arrives in chunks and is closed by an empty one, so how the
        board splits it is the board's business and not this caller's. Each row
        arrives with the line break that ends it, which is what keeps a blank row
        from arriving as the empty chunk that closes the dump; the last break is
        framing rather than text, so it comes off here.
        """
        self.send("view")

        parts = []
        deadline = time.monotonic() + timeout

        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None

            for row in self.read(min(left, 0.2)):
                if row.t == "err":
                    return None
                if row.t != "view":
                    continue
                if row.v == "":
                    text = "".join(parts)
                    return text[:-1] if text.endswith("\n") else text
                parts.append(row.v)

    def call(self, name, args="", timeout=30.0):
        """Run one of the board's tools, the way the model would, and return its words.

        The line a person types and the call the model makes end in the same
        function on the board, so an answer here is the answer a turn would have
        had - which is the point: "the model says the file is missing" can be
        reproduced without spending a turn. `args` is the JSON object the model
        would have sent, and the board parses it exactly as it parses the model's.

        The deadline sits above the console's own bound: a cable call is answered
        in at most twenty-five seconds, and a client that gave up sooner would
        report a working station as a failure the first time a host has to be
        resolved and its certificate judged.
        """
        self.send("call", name if not args else name + " " + args)

        parts = []
        deadline = time.monotonic() + timeout

        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None

            for row in self.read(min(left, 0.2)):
                if row.t == "err":
                    return None
                if row.t != "tool":
                    continue
                if row.v == "":
                    return "".join(parts)
                parts.append(row.v)

    def meeting(self, action="status", timeout=5.0):
        """Read or change the meeting, returning its `meeting` row.

        `action` is `status`, `start`/`on`, `stop`/`off` or `toggle`. A start or
        stop is a request the loop takes on its next step; the row is the state
        after the request, and a caller that needs to see the page settled asks
        again. None when the board refused or did not answer.
        """
        self.send("meeting", action)

        deadline = time.monotonic() + timeout

        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None

            for row in self.read(min(left, 0.2)):
                if row.t == "err":
                    return None
                if row.t == "meeting":
                    return row

    def key(self, name, gesture, timeout=3.0):
        """One key gesture, as a finger would make it, returning its `key` row.

        `name` is `A` or `B` and `gesture` is `click`, `double` or `long`. The row
        is the gesture the board acted on; None when it refused or did not answer.
        """
        self.send("key", name + " " + gesture)

        deadline = time.monotonic() + timeout

        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None

            for row in self.read(min(left, 0.2)):
                if row.t == "err":
                    return None
                if row.t == "key":
                    return row

    def setting(self, name, value, timeout=3.0):
        """Write one setting. None when it landed, the board's reason when it did not.

        The wire carries `name=value` in one field, and a caller that puts the two
        halves in separate arguments gets a `set needs name=value` refusal and no
        write - which is easy to misread as a setting that will not take. So the
        join belongs here rather than in every caller.

        A refusal is returned as its words rather than raised: `err` names the
        setting and says why, and the caller decides what that means.
        """
        reply = self.request("set", "%s=%s" % (name, value), timeout=timeout)

        if reply is None:
            return None

        return None if reply.t == "cfg" else reply.v

    def read_setting(self, name, timeout=3.0):
        """One setting's value, or None when this build does not serve it."""
        row = self.request("get", name, timeout=timeout)

        return row.v if row is not None and row.t == "cfg" else None

    def ap(self, words="", timeout=5.0):
        """The saved networks, or a change to them.

        `words` is what follows the verb: empty reads the list (one name per
        line, in the order the board will try them), `add <name> <pass>` saves a
        network without having to join it first, `forget <name>` drops one.

        A refusal is raised rather than returned, because a save that was refused
        and a save that landed both answer in words: a caller comparing those
        words is a caller one wording away from reporting a network that is not
        there. A timeout sits above the others because an add makes the board
        rejoin, which is a couple of seconds.
        """
        row = self.request("ap", words, timeout=timeout)

        if row is None:
            return None
        if row.t == "err":
            raise LinkError(row.v)
        return row.v

    def status(self, keys=None, timeout=3.0):
        """The board's own readings, as a dict of key -> value.

        One `get` per key rather than a batch: the wire has no batch row, and
        three round trips on a 115200 cable are still under a tenth of a second.
        A key this build cannot serve comes back as None instead of raising, so a
        status dump survives a board built without the board port.
        """
        readings = {}

        for key in keys or STATUS_KEYS:
            row = self.request("get", key, timeout=timeout)

            if row is None:
                readings[key] = None
            elif row.t == "cfg":
                readings[key] = row.v
            else:
                readings[key] = None

        return readings

    def reset(self):
        """Ask the board for a fresh boot. Only a caller that wants one asks.

        An open port does not disturb a running board, so a tool that just wants
        to talk does not pay for a boot: no re-association, no second clock fix.
        """
        self.port.reset()

    def settle(self, timeout=25.0, quiet=0.5):
        """Wait for the board to finish booting, and say whether it did.

        For use after `reset()`. A row written while the chip is still coming up
        lands in the bootloader or in the middle of a boot line, and the answer
        to it is lost - so the wait is on the line falling quiet after a newline,
        not on a fixed delay, which would be both too long and not long enough.
        """
        deadline = time.monotonic() + timeout
        last = time.monotonic()
        aligned = True

        while time.monotonic() < deadline:
            try:
                chunk = self.port.read(256, 0.05)
            except PortError as err:
                raise LinkError(str(err)) from None

            if chunk:
                last = time.monotonic()
                aligned = chunk.endswith(b"\n")
            elif aligned and time.monotonic() - last >= quiet:
                return True

        return False
