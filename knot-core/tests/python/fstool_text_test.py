"""Host-side UTF-8 / fstool limits must match src/text/text.c and fstool.c."""

import sys
import unittest
from pathlib import Path

KNOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(KNOT / "tools"))

from knotlib.fstool_text import (  # noqa: E402
    fstool_accepts_text,
    json_text_token_bytes,
    largest_fstool_text_prefix,
    utf8_whole_prefix,
)
from knotlib.fs_remote import _next_chunk_bytes  # noqa: E402
from knotlib.paths import SEED_DIR  # noqa: E402


class Utf8WholePrefixTest(unittest.TestCase):
    def test_empty(self):
        self.assertEqual(utf8_whole_prefix(b"", 5), 0)

    def test_ascii(self):
        self.assertEqual(utf8_whole_prefix(b"hello", 3), 3)

    def test_cuts_before_split_character(self):
        data = "\u4e2d".encode("utf-8")
        self.assertEqual(len(data), 3)
        self.assertEqual(utf8_whole_prefix(data, 1), 0)
        self.assertEqual(utf8_whole_prefix(data, 2), 0)
        self.assertEqual(utf8_whole_prefix(data, 3), 3)

    def test_mixed_tail(self):
        data = b"ab" + "\u6587".encode("utf-8")
        self.assertEqual(utf8_whole_prefix(data, 4), 2)


class JsonTokenBytesTest(unittest.TestCase):
    def test_newlines_expand_token(self):
        text = "a\n" * 200
        self.assertGreater(json_text_token_bytes(text), len(text.encode("utf-8")))

    def test_agents_prefix_511_rejected_by_fstool(self):
        raw = (SEED_DIR / "AGENTS.md").read_bytes()
        end = utf8_whole_prefix(raw, 511)
        text = raw[:end].decode("utf-8")
        self.assertGreaterEqual(json_text_token_bytes(text), 512)
        self.assertFalse(fstool_accepts_text(text))

    def test_pure_ascii_511_accepted(self):
        self.assertTrue(fstool_accepts_text("a" * 511))
        self.assertFalse(fstool_accepts_text("a" * 512))


class ChunkReassemblyTest(unittest.TestCase):
    def _check_file(self, name: str) -> None:
        data = (SEED_DIR / name).read_bytes()
        off = 0
        parts = bytearray()
        n = 0
        while off < len(data):
            chunk = _next_chunk_bytes(
                data,
                off,
                "prompt/" + name,
                "write" if n == 0 else "append",
            )
            text = chunk.decode("utf-8")
            self.assertTrue(fstool_accepts_text(text))
            parts += chunk
            off += len(chunk)
            n += 1
        self.assertEqual(bytes(parts), data)

    def test_notes_chunk_reassembly(self):
        data = b"# note\nline two\n"
        off = 0
        parts = bytearray()
        n = 0
        while off < len(data):
            chunk = _next_chunk_bytes(data, off, "notes/test.md", "write" if n == 0 else "append")
            text = chunk.decode("utf-8")
            self.assertTrue(fstool_accepts_text(text))
            parts += chunk
            off += len(chunk)
            n += 1
        self.assertEqual(bytes(parts), data)

    def test_largest_prefix_matches_policy(self):
        data = (SEED_DIR / "AGENTS.md").read_bytes()
        chunk = largest_fstool_text_prefix(data, 0)
        self.assertLess(len(chunk), 511)
        self.assertTrue(fstool_accepts_text(chunk.decode("utf-8")))


if __name__ == "__main__":
    unittest.main()
