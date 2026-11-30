"""Push and pull whole files through the board fs tool."""

from __future__ import annotations

import json
import time
from typing import TYPE_CHECKING

from knotlink import frame

from .fstool_text import (
    fstool_accepts_text,
    largest_fstool_text_prefix,
    utf8_decode_strict,
    utf8_whole_prefix,
)

if TYPE_CHECKING:
    from knotlink import Link

def fs_call(link: Link, payload: dict, timeout: float) -> str:
    wire = "fs " + json.dumps(payload, ensure_ascii=False)
    link.send("call", wire)

    parts: list[str] = []
    deadline = time.monotonic() + timeout

    while True:
        left = deadline - time.monotonic()
        if left <= 0:
            raise SystemExit("fs call timed out or failed")

        for row in link.read(min(left, 0.2)):
            if row.t == "err":
                raise SystemExit(row.v.strip() if row.v else "fs call refused")
            if row.t != "tool":
                continue
            if row.v == "":
                text = "".join(parts)
                if (
                    "refused" in text
                    or "stopped short" in text
                    or "text is over" in text
                ):
                    raise SystemExit(text.strip())
                op = payload.get("op")
                if op in ("write", "append") and "wrote" not in text and "appended" not in text:
                    raise SystemExit(text.strip() or "fs write failed")
                return text
            parts.append(row.v)


def _fits_frame(path: str, op: str, chunk: str) -> bool:
    wire = "fs " + json.dumps({"op": op, "path": path, "text": chunk}, ensure_ascii=False)
    return len(frame.escape(wire)) <= frame.MAX_VALUE


def _next_chunk_bytes(data: bytes, off: int, path: str, op: str) -> bytes:
    """Largest UTF-8 prefix from `off` that fits fstool and the cable frame."""
    chunk = largest_fstool_text_prefix(data, off)
    if not chunk:
        raise SystemExit(
            f"cannot send even one byte of {path!r}: frame or fstool limit"
        )
    text = utf8_decode_strict(chunk)
    if not _fits_frame(path, op, text):
        end = len(chunk)
        while end > 0:
            end = utf8_whole_prefix(data[off:], end - 1)
            if end == 0:
                break
            text = utf8_decode_strict(data[off : off + end])
            if fstool_accepts_text(text) and _fits_frame(path, op, text):
                return data[off : off + end]
        raise SystemExit(
            f"cannot send even one byte of {path!r}: frame or fstool limit"
        )
    return chunk


def push_bytes(
    link: Link,
    volume_path: str,
    data: bytes,
    timeout: float,
    *,
    verify: bool = True,
) -> None:
    if len(data) == 0:
        fs_call(link, {"op": "write", "path": volume_path, "text": ""}, timeout)
        return

    off = 0
    first = True
    while off < len(data):
        op = "write" if first else "append"
        chunk = _next_chunk_bytes(data, off, volume_path, op)
        fs_call(
            link,
            {"op": op, "path": volume_path, "text": utf8_decode_strict(chunk)},
            timeout,
        )
        off += len(chunk)
        first = False

    # A write stays buffered until a non-writing fs op settles the card; without
    # this, a shorter file can leave the old tail on the volume.
    parent = volume_path.rsplit("/", 1)[0] or ""
    fs_call(link, {"op": "ls", "path": parent + "/"}, timeout)

    if verify:
        got = pull_file(link, volume_path, timeout)
        if got != data:
            raise SystemExit(
                f"{volume_path!r} on card is {len(got)} B after push, "
                f"expected {len(data)} B (truncated or partial write)"
            )


def parse_read_page(text: str) -> tuple[bytes, int]:
    marker = "\n["
    idx = text.rfind(marker)
    if idx < 0:
        raise SystemExit(f"unexpected fs read shape: {text[:120]!r}")

    payload = text[:idx].encode("utf-8")
    tail = text[idx + 1 :].strip()
    next_from = None
    for token in tail.strip("[]").split(","):
        token = token.strip()
        if token.startswith("next from="):
            next_from = int(token.split("=", 1)[1])
    if next_from is None:
        raise SystemExit(f"cannot parse fs read footer: {tail!r}")
    return payload, next_from


def pull_file(link: Link, volume_path: str, timeout: float) -> bytes:
    out = bytearray()
    start = 0
    while True:
        text = fs_call(
            link,
            {"op": "read", "path": volume_path, "from": start},
            timeout,
        )
        if not text or text.startswith("no ") or "refused" in text:
            if start == 0:
                raise SystemExit(text.strip() if text else "read failed")
            break
        payload, next_from = parse_read_page(text)
        out += payload
        if next_from <= start or len(payload) == 0:
            break
        start = next_from
    return bytes(out)
