"""Text and UTF-8 limits for the board `fs` tool (fstool.c + args.c + json.c).

Host tools must match the firmware, not Python's usual string rules:
- File bytes are UTF-8; chunks are cut on UTF-8 boundaries (knot_text_whole).
- `text` in JSON is measured as raw token *bytes* before unescape (j.len >= cap).
- After unescape, at most 511 UTF-8 bytes fit in fstool's TEXT_LEN buffer.
"""

from __future__ import annotations

import json

from .paths import FS_PAGE, FSTOOL_JSON_TEXT_CAP

FS_TEXT_BYTES = FS_PAGE


def utf8_whole_prefix(buf: bytes, length: int) -> int:
    """Longest prefix of buf[:length] that ends on a UTF-8 character boundary.

    Same algorithm as src/text/text.c knot_text_whole.
    """
    if length <= 0 or not buf:
        return 0

    n = min(length, len(buf))
    lead = n

    while lead > 0 and (buf[lead - 1] & 0xC0) == 0x80:
        lead -= 1

    if lead == 0:
        return 0

    b = buf[lead - 1]
    if b < 0x80:
        width = 1
    elif (b & 0xE0) == 0xC0:
        width = 2
    elif (b & 0xF0) == 0xE0:
        width = 3
    elif (b & 0xF8) == 0xF0:
        width = 4
    else:
        width = 1

    ends = (lead - 1) + width
    return n if ends <= n else lead - 1


def utf8_decode_strict(data: bytes) -> str:
    return data.decode("utf-8")


def utf8_encode(text: str) -> bytes:
    return text.encode("utf-8")


def json_text_token_bytes(text: str) -> int:
    """Byte length of the JSON string token body for `text`, as fstool parses it."""
    body = json.dumps(text, ensure_ascii=False)[1:-1]
    return len(body.encode("utf-8"))


def fstool_accepts_text(text: str) -> bool:
    if len(utf8_encode(text)) > FS_TEXT_BYTES:
        return False
    return json_text_token_bytes(text) < FSTOOL_JSON_TEXT_CAP


def largest_fstool_text_prefix(data: bytes, offset: int) -> bytes:
    """Largest UTF-8 slice from data[offset:] that fstool will accept as `text`."""
    rest = data[offset:]
    if not rest:
        return b""

    end = min(len(rest), FS_TEXT_BYTES)
    end = utf8_whole_prefix(rest, end)

    while end > 0:
        text = utf8_decode_strict(rest[:end])
        if fstool_accepts_text(text):
            return rest[:end]
        end = utf8_whole_prefix(rest, end - 1)

    return b""
