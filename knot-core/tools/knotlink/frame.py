"""One Knot Link frame: the bytes, and nothing about their meaning.

`doc/link.md` is the contract and this module is the host's half of it. It is
deliberately ignorant of vocabulary: `t` is a string here, and only the layer
above knows that `ask` opens a turn. A reader that policed the types would drop
a row a newer board invented, and a dropped row cannot be told apart from a
board that stayed silent.
"""

import json

# The firmware's fields are `char t[16]`, `char k[32]`, `char id[32]` and
# `char v[768]`, and `copy_field` needs room for the terminating NUL. A payload
# is therefore one byte shorter than the field, and it is bytes, not characters:
# a value of 767 UTF-8 bytes fits, 768 does not, and neither does 300 Chinese
# characters (900 bytes) even though a character count says 300.
MAX_TYPE = 15      # UTF-8 bytes of `t`
MAX_CHANNEL = 31   # UTF-8 bytes of `k`
MAX_ID = 31        # UTF-8 bytes of `id`
MAX_VALUE = 767    # UTF-8 bytes of `v`
MAX_LINE = 1024    # the whole line, newline included


class FrameError(ValueError):
    """Not a frame, or a value that could not become one."""


# The spec escapes exactly these five and strips every other control character,
# so `json.dumps` is not used to produce the line: it would keep a control
# character as a six-byte `\u00XX` against the line budget, and the board is not
# supposed to receive one at all.
_ESCAPES = {
    "\\": "\\\\",
    '"': '\\"',
    "\n": "\\n",
    "\t": "\\t",
    "\r": "\\r",
}


def escape(text):
    out = []
    for ch in text:
        if ch in _ESCAPES:
            out.append(_ESCAPES[ch])
        elif ch < " " or ch == "\x7f":
            continue
        else:
            out.append(ch)
    return "".join(out)


def encode(t, v="", k=None, id=None):
    """One canonical line, newline included. Order is `t`, `k`, `id`, `v`.

    The order is not required on the way in - the board accepts any - but a
    producer that fixes it makes two transcripts comparable line by line, which
    is most of what reading this cable is for.
    """
    if not t:
        raise FrameError("a frame needs a type")
    # The limits are on the decoded value, which is what the board's
    # `copy_field` copies; escaping is the line's problem, checked below.
    if len(t.encode()) > MAX_TYPE:
        raise FrameError(f"t is {len(t.encode())} bytes, the limit is {MAX_TYPE}")

    line = '{"t":"' + escape(t) + '"'
    for key, value, limit in (("k", k, MAX_CHANNEL), ("id", id, MAX_ID)):
        if value is not None:
            size = len(value.encode())

            if size > limit:
                raise FrameError(f"{key} is {size} bytes, the limit is {limit}")
            line += f',"{key}":"{escape(value)}"'

    size = len(v.encode())

    if size > MAX_VALUE:
        raise FrameError(f"v is {size} bytes, the limit is {MAX_VALUE}")
    line += ',"v":"' + escape(v) + '"}\n'

    # The board's line buffer is 1024 bytes, newline included. The field limits
    # leave room for a worst-case escaped row, but a value of 767 UTF-8 bytes is
    # already over the line limit even though its field fits, so the line is
    # checked here as well.
    raw = line.encode()
    if len(raw) > MAX_LINE:
        raise FrameError(f"the line is {len(raw)} bytes, the limit is {MAX_LINE}")
    return raw


class Frame:
    """One decoded row. `k` and `id` are empty when the board left them out."""

    __slots__ = ("t", "v", "k", "id")

    def __init__(self, t, v="", k="", id=""):
        self.t = t
        self.v = v
        self.k = k
        self.id = id

    def __repr__(self):
        parts = [f"t={self.t!r}", f"v={self.v!r}"]
        if self.k:
            parts.append(f"k={self.k!r}")
        if self.id:
            parts.append(f"id={self.id!r}")
        return f"Frame({', '.join(parts)})"

    def __eq__(self, other):
        return (isinstance(other, Frame) and self.t == other.t and self.v == other.v
                and self.k == other.k and self.id == other.id)

    def __hash__(self):
        return hash((self.t, self.v, self.k, self.id))


def decode(line):
    """Any canonical or non-canonical row the board would accept.

    Order of keys is not checked, unknown keys are ignored and unknown types are
    returned like any other: every one of those is a frame the board can send,
    and refusing it here would hide it from the caller.
    """
    if isinstance(line, bytes):
        try:
            raw = line.decode("utf-8")
        except UnicodeDecodeError as err:
            raise FrameError(f"not UTF-8: {err}") from None
    else:
        raw = line

    raw = raw.strip("\r\n")
    if not raw:
        raise FrameError("an empty line is not a frame")
    if len(raw.encode()) + 1 > MAX_LINE:
        raise FrameError(f"the line is {len(raw.encode()) + 1} bytes, "
                         f"the limit is {MAX_LINE}")

    try:
        # strict=False keeps a raw control character from voiding a whole row.
        obj = json.loads(raw, strict=False)
    except json.JSONDecodeError as err:
        raise FrameError(f"not JSON: {err}") from None

    if not isinstance(obj, dict):
        raise FrameError("the row must be a JSON object")
    if not isinstance(obj.get("t"), str) or not obj["t"]:
        raise FrameError("the row needs a string `t`")

    out = Frame(obj["t"], v=_text(obj, "v"), k=_text(obj, "k"), id=_text(obj, "id"))
    for name, value, limit in (("t", out.t, MAX_TYPE), ("v", out.v, MAX_VALUE),
                               ("k", out.k, MAX_CHANNEL), ("id", out.id, MAX_ID)):
        size = len(value.encode())

        if size > limit:
            raise FrameError(f"{name} is {size} bytes, the limit is {limit}")
    return out


def _text(obj, key):
    value = obj.get(key, "")
    if not isinstance(value, str):
        raise FrameError(f"`{key}` must be a string")
    return value
