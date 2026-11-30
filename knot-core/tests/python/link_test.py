"""The library's own suite. No board, no cable, no pyserial.

    python3 knot-core/tests/python/link_test.py

What is proved here is the half that would otherwise be re-proved by hand every
time a board is plugged in: that a row survives the round trip, that the limits
match the ones the firmware enforces, and that the reader keeps what it cannot
interpret instead of dropping it.
"""

import os
import socket
import sys
import threading
import unittest

# The link library is a system tool: it stays in `tools/`, and the tester borrows
# it rather than carrying a copy of the protocol.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))

import knotlink
from knotlink import Frame, FrameError, LineReader, Link, decode, encode


def over_socketpair():
    """A Link on one end of a socket, and the raw far end to play the board."""
    near, far = socket.socketpair()
    return Link(knotlink.port.VirtualPort.from_socket(near)), far


class Dying_port(knotlink.Port):
    """Bytes once, then a transport that is gone: the read path's worst case."""

    def __init__(self, data):
        self.data = data

    def write(self, data):
        pass

    def read(self, size, timeout):
        if self.data:
            chunk, self.data = self.data, b""
            return chunk
        raise knotlink.PortError("the socket closed")

    def close(self):
        pass


class A_row_is_the_bytes_it_says(unittest.TestCase):
    def test_canonical_shape(self):
        self.assertEqual(encode("ask", "几点？", k="c0"),
                         b'{"t":"ask","k":"c0","v":"\xe5\x87\xa0\xe7\x82\xb9\xef\xbc\x9f"}\n')

    def test_key_order_is_t_k_id_v(self):
        line = encode("state", "idle 3", k="c0", id="c0:7")
        self.assertTrue(line.startswith(b'{"t":"state","k":"c0","id":"c0:7","v":'))
        self.assertTrue(line.endswith(b'"}\n'))

    def test_the_four_escapes(self):
        self.assertEqual(encode("ask", 'a"b\\c\nd\te'),
                         b'{"t":"ask","v":"a\\"b\\\\c\\nd\\te"}\n')

    def test_other_control_characters_are_stripped(self):
        # The spec strips them; keeping them as \u00XX would spend six bytes of
        # the line budget on a character the board is not meant to receive.
        self.assertNotIn(b"\\u", encode("ask", "a\x07b\x1bc\x7f"))
        self.assertEqual(decode(encode("ask", "a\x07b")), Frame("ask", "ab"))

    def test_a_value_of_exactly_the_limit_fits(self):
        self.assertEqual(len(decode(encode("say", "x" * 767)).v), 767)
        with self.assertRaises(FrameError):
            encode("say", "x" * 768)

    def test_a_type_of_exactly_the_limit_fits(self):
        encode("t" * 15, "")
        with self.assertRaises(FrameError):
            encode("t" * 16, "")

    def test_the_widest_legal_row_still_fits_a_line(self):
        # Every field at its own limit: the field limits are what keep a row
        # inside the line limit, and this is the arithmetic that says so.
        widest = encode("t" * 15, "x" * 767, k="k" * 31, id="i" * 31)
        self.assertLessEqual(len(widest), knotlink.MAX_LINE)

    def test_the_limit_is_bytes_not_characters(self):
        # 255 Chinese characters are 765 UTF-8 bytes and fit; 256 are 768 and do
        # not. A character count would pass both, and the board would drop the
        # second whole.
        self.assertEqual(len(decode(encode("say", "中" * 255)).v), 255)
        with self.assertRaises(FrameError):
            encode("say", "中" * 256)
        with self.assertRaises(FrameError):
            encode("say", "中" * 300)

    def test_an_escaped_value_is_limited_by_the_line_not_the_field(self):
        # Quotes are one byte in the field and two in the line; the board's
        # `copy_field` sees the decoded value, so the field test must not count
        # the backslashes.
        with self.assertRaises(FrameError):
            encode("say", '"' * 767)          # 1534 bytes on the line

    def test_a_frame_needs_a_type(self):
        with self.assertRaises(FrameError):
            encode("", "")


class Reading_accepts_what_the_board_would_send(unittest.TestCase):
    def test_any_key_order(self):
        # The board's own decoder scans keys, and so must ours: refusing a
        # reordered row would refuse something the board accepts.
        row = decode('{"v":"idle 3","id":"c0:1","t":"state"}')
        self.assertEqual((row.t, row.v, row.id), ("state", "idle 3", "c0:1"))

    def test_an_unknown_type_is_still_a_frame(self):
        # A newer board's vocabulary must not look like silence.
        self.assertEqual(decode('{"t":"expr","v":"happy"}').t, "expr")

    def test_unknown_keys_are_ignored(self):
        self.assertEqual(decode('{"t":"say","v":"hi","extra":"x"}').v, "hi")

    def test_an_absent_value_is_empty(self):
        self.assertEqual(decode('{"t":"ready"}').v, "")

    def test_a_crlf_row_reads_like_an_lf_one(self):
        self.assertEqual(decode(b'{"t":"say","v":"hi"}\r\n'), Frame("say", "hi"))

    def test_what_is_not_a_frame(self):
        for bad in (b"", b"   ", b"I (447) boot: done", b"[1,2]", b'{"v":"no type"}',
                    b'{"t":7,"v":"x"}', b'{"t":"say","v":7}'):
            with self.subTest(bad=bad), self.assertRaises(FrameError):
                decode(bad)


class Cutting_is_the_cable_s_problem(unittest.TestCase):
    def test_a_row_arriving_in_pieces(self):
        reader = LineReader()
        self.assertEqual(reader.feed(b'{"t":"sa'), [])
        self.assertEqual(reader.feed(b'y","v":"hi"}\n'), [b'{"t":"say","v":"hi"}'])

    def test_several_rows_in_one_read(self):
        reader = LineReader()
        self.assertEqual(len(reader.feed(b'{"t":"a","v":""}\n{"t":"b","v":""}\n')), 2)

    def test_an_overlong_row_is_dropped_whole(self):
        reader = LineReader()
        self.assertEqual(reader.feed(b"x" * 2000 + b"\n"), [])
        self.assertEqual(reader.overlong, 1)
        # And the reader recovers: the next row is still read.
        self.assertEqual(reader.feed(b'{"t":"say","v":"after"}\n'),
                         [b'{"t":"say","v":"after"}'])

    def test_the_tail_of_an_overlong_row_is_dropped_too(self):
        # The limit is crossed before the newline arrives, so the reader has to
        # remember the drop: the rest of that line must not become a row.
        reader = LineReader()
        self.assertEqual(reader.feed(b"x" * 1100), [])
        self.assertEqual(reader.feed(b'{"t":"say","v":"fake"}\n'), [])
        self.assertEqual(reader.overlong, 1)
        self.assertEqual(reader.feed(b'{"t":"say","v":"after"}\n'),
                         [b'{"t":"say","v":"after"}'])

    def test_blank_rows_are_not_rows(self):
        self.assertEqual(LineReader().feed(b"\n \n"), [])


class The_link_sends_and_reads(unittest.TestCase):
    def setUp(self):
        self.link, self.peer = over_socketpair()
        self.peer.settimeout(1.0)

    def tearDown(self):
        self.link.close()
        self.peer.close()

    def test_send_writes_a_canonical_row(self):
        self.link.send("ask", "hi", k="c0")
        self.assertEqual(self.peer.recv(4096), b'{"t":"ask","k":"c0","v":"hi"}\n')

    def test_read_returns_rows_and_hands_text_to_the_callback(self):
        seen = []
        self.link.on_text = seen.append
        self.peer.sendall(b'I (447) boot: done\r\n{"t":"ready","v":"1.0"}\n')
        self.assertEqual([r.t for r in self.link.read(0.3)], ["ready"])
        self.assertEqual(seen, ["I (447) boot: done\r"])

    def test_a_malformed_row_is_shown_not_swallowed(self):
        seen = []
        self.link.on_text = seen.append
        self.peer.sendall(b'{"t":"say","v":\n')
        self.assertEqual(self.link.read(0.3), [])
        self.assertEqual(seen, ['{"t":"say","v":'])

    def test_request_returns_the_answer(self):
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"cfg","k":"log.level","v":"info"}\n')

        threading.Thread(target=answer, daemon=True).start()
        reply = self.link.request("get", "log.level", timeout=1.0)
        self.assertEqual((reply.t, reply.k, reply.v), ("cfg", "log.level", "info"))

    def test_request_returns_a_refusal_the_same_way(self):
        # Both are answers. A caller that waited only for `cfg` would hang on the
        # refusal that says what to fix.
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"err","v":"busy"}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertEqual(self.link.request("set", "x=1", timeout=1.0).v, "busy")

    def test_request_gives_up(self):
        self.assertIsNone(self.link.request("get", "x", timeout=0.2))

    def test_request_skips_a_late_answer_to_the_question_before_it(self):
        # A request that timed out leaves its answer in flight, and that answer
        # arrives while the next question is being asked. Taking it would report
        # one setting under another's name - which is exactly what a run of
        # `l1/cut.py` did before this row was matched.
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"cfg","k":"memory.seed","v":"10 nodes"}\n'
                              b'{"t":"cfg","k":"memory.journal","v":"9461 bytes"}\n')

        threading.Thread(target=answer, daemon=True).start()
        reply = self.link.request("get", "memory.journal", timeout=1.0)
        self.assertEqual(reply.k, "memory.journal")

    def test_an_unsolicited_cfg_does_not_answer_a_request(self):
        # `prompt.boot` is sent at boot and to every socket peer. A request that
        # names no key - `ap`, `wipe`, `format` - has no name to match it by, so
        # taking it would report the prompt's state as the answer.
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"cfg","k":"prompt.boot","v":"seeded"}\n'
                              b'{"t":"cfg","k":"ap","v":"Home"}\n')

        threading.Thread(target=answer, daemon=True).start()
        reply = self.link.request("ap", "", timeout=1.0)
        self.assertEqual((reply.k, reply.v), ("ap", "Home"))

    def test_request_skips_a_refusal_that_names_another_setting(self):
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"err","v":"agent.rounds: value refused"}\n'
                              b'{"t":"err","v":"memory.hits: value refused"}\n')

        threading.Thread(target=answer, daemon=True).start()
        reply = self.link.request("set", "memory.hits=9", timeout=1.0)
        self.assertEqual(reply.v, "memory.hits: value refused")

    def test_request_takes_a_refusal_that_names_no_setting(self):
        # `bad frame` belongs to no question. Skipping it would turn a refusal
        # into silence, which is the one reading a caller must never invent.
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"err","v":"bad frame"}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertEqual(self.link.request("get", "log.level", timeout=1.0).v,
                         "bad frame")

    def test_the_key_of_a_write_stops_at_the_first_equals(self):
        # A token may hold `=`; a setting name never does. Reading past the first
        # one would wait for an answer to a name the board never heard.
        self.assertEqual(knotlink.setting_of("set", "llm.key=sk-a=b"), "llm.key")
        self.assertEqual(knotlink.setting_of("get", "memory.journal"),
                         "memory.journal")
        self.assertIsNone(knotlink.setting_of("set", "no-equals-here"))
        self.assertIsNone(knotlink.setting_of("ap", "add net pass"))

    def test_cancel_sends_a_row_with_nothing_in_it(self):
        # The stop has no argument: which turn it ends is the board's to decide,
        # and a caller that named one would have to know the id first.
        self.link.send("cancel")
        self.assertEqual(self.peer.recv(4096), b'{"t":"cancel","v":""}\n')

    def test_cancel_returns_the_turn_it_ended(self):
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"err","id":"c0:4","v":"cancelled"}\n')

        threading.Thread(target=answer, daemon=True).start()
        reply = self.link.cancel(timeout=1.0)
        self.assertEqual((reply.t, reply.id, reply.v), ("err", "c0:4", "cancelled"))

    def test_a_cancel_with_nothing_open_is_silence(self):
        # A button pressed twice, or pressed at a board that had already answered.
        self.assertIsNone(self.link.cancel(timeout=0.2))

    def test_rows_survive_a_transport_that_dies_mid_read(self):
        # A socket close is the ordinary way a rebooting board ends a turn, and
        # an answer already on the wire is the row a caller can least afford to
        # lose - so the failure is reported on the next call, not this one.
        link = Link(Dying_port(b'{"t":"delta","v":"half"}\n'
                               b'{"t":"say","v":"half an answer"}\n'))

        self.assertEqual([r.v for r in link.read(0.5)], ["half", "half an answer"])
        with self.assertRaises(knotlink.LinkError):
            link.read(0.5)

    def test_setting_joins_the_two_halves_into_one_field(self):
        # The wire carries `name=value` in one field. A caller that sends them as
        # two gets `set needs name=value` and no write, which reads as a setting
        # that will not take - so the join cannot be left to the caller.
        def answer():
            self.assertEqual(self.peer.recv(4096), b'{"t":"set","v":"wifi.ssid=Home"}\n')
            self.peer.sendall(b'{"t":"cfg","k":"wifi.ssid","v":"Home"}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertIsNone(self.link.setting("wifi.ssid", "Home", timeout=1.0))

    def test_setting_returns_the_reason_it_was_refused(self):
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"err","v":"llm.key: too long"}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertEqual(self.link.setting("llm.key", "x", timeout=1.0),
                         "llm.key: too long")

    def test_read_setting_is_none_when_the_board_does_not_serve_it(self):
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"err","v":"no such setting"}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertIsNone(self.link.read_setting("place.status", timeout=1.0))

    def test_call_assembles_the_chunks_it_is_sent(self):
        # The board decides how many rows an answer takes; the caller only needs
        # the words, and the empty row that ends them.
        def answer():
            self.assertEqual(self.peer.recv(4096), b'{"t":"call","v":"clock"}\n')
            self.peer.sendall(b'{"t":"tool","v":"uptime "}\n')
            self.peer.sendall(b'{"t":"tool","v":"12 ms\\n"}\n')
            self.peer.sendall(b'{"t":"tool","v":""}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertEqual(self.link.call("clock"), "uptime 12 ms\n")

    def test_call_puts_the_arguments_on_the_same_row(self):
        def answer():
            self.assertEqual(self.peer.recv(4096),
                             b'{"t":"call","v":"fs {\\"op\\":\\"ls\\"}"}\n')
            self.peer.sendall(b'{"t":"tool","v":""}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertEqual(self.link.call("fs", '{"op":"ls"}'), "")

    def test_a_refused_call_returns_none(self):
        # A refusal is not an answer: handing the caller a partial string would
        # make "no such tool" look like a tool with nothing to say.
        def answer():
            self.peer.recv(4096)
            self.peer.sendall(b'{"t":"err","v":"nope: no such tool"}\n')

        threading.Thread(target=answer, daemon=True).start()
        self.assertIsNone(self.link.call("nope"))

    def test_status_reads_each_key_and_survives_a_missing_one(self):
        def answer():
            for value in (b'{"t":"cfg","v":"connected:10.0.0.7"}\n',
                          b'{"t":"err","v":"clock.status: not available"}\n'):
                self.peer.recv(4096)
                self.peer.sendall(value)

        threading.Thread(target=answer, daemon=True).start()
        readings = self.link.status(keys=("wifi.status", "clock.status"), timeout=1.0)
        self.assertEqual(readings, {"wifi.status": "connected:10.0.0.7",
                                    "clock.status": None})


class A_view_dump_arrives_one_row_per_chunk(unittest.TestCase):
    """The panel's text, framed the way the board sends it: a break per row.

    The empty chunk is the only terminator, so a blank row arrives as the break
    alone and has to survive as an empty line rather than close the dump early.
    """

    def setUp(self):
        self.link, self.peer = over_socketpair()
        self.peer.settimeout(1.0)

    def tearDown(self):
        self.link.close()
        self.peer.close()

    def window_of(self, *rows):
        """Play the board: one chunk per row, then the empty chunk that closes."""
        def answer():
            self.assertEqual(self.peer.recv(4096), b'{"t":"view","v":""}\n')
            for row in rows:
                self.peer.sendall(encode("view", row))
            self.peer.sendall(encode("view", ""))

        threading.Thread(target=answer, daemon=True).start()

        return self.link.window(timeout=1.0)

    def test_a_blank_row_is_a_line_not_the_end_of_the_dump(self):
        self.assertEqual(self.window_of("top\n", "\n", "bottom\n"), "top\n\nbottom")

    def test_the_break_that_ends_the_last_row_is_not_text(self):
        self.assertEqual(self.window_of("only row\n"), "only row")


class Starting_a_session_waits_for_the_board(unittest.TestCase):
    def test_settle_returns_once_the_line_has_gone_quiet(self):
        link, peer = over_socketpair()

        def boot():
            peer.sendall(b"boot: segment 0\r\nboot: segment 1\r\n")

        threading.Thread(target=boot, daemon=True).start()
        try:
            self.assertTrue(link.settle(timeout=3.0, quiet=0.2))
        finally:
            link.close()
            peer.close()

    def test_settle_waits_for_the_end_of_a_partial_line(self):
        link, peer = over_socketpair()

        # Half a line: the board is still talking, and a row sent now would land
        # in the middle of it.
        def boot():
            peer.sendall(b"I (447) esp_image: segm")

        threading.Thread(target=boot, daemon=True).start()
        try:
            self.assertFalse(link.settle(timeout=0.6, quiet=0.2))
        finally:
            link.close()
            peer.close()


class A_port_is_told_apart_by_its_shape(unittest.TestCase):
    """One `--port` argument covers a cable, a unix socket and a network address.

    The shapes cannot collide: an absolute path begins with `/`, which no host
    does, and the network form is the only one whose colon ends in digits.
    """

    def test_shapes(self):
        for spec in ("192.168.1.20:7373", "board.local:7373", "[::1]:7373"):
            self.assertTrue(knotlink.port.looks_like_net(spec), spec)

        for spec in ("/dev/cu.usbserial-1", "/tmp/knot.sock", "", None,
                     "abc", ":7373", "host:"):
            self.assertFalse(knotlink.port.looks_like_net(spec), spec)

    def test_a_network_address_opens_a_socket(self):
        server = socket.socket()
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        port = server.getsockname()[1]

        near = knotlink.open_port("127.0.0.1:%d" % port)
        far, _ = server.accept()
        server.close()

        try:
            self.assertIsInstance(near, knotlink.TcpPort)
            self.assertEqual(near.path, "127.0.0.1:%d" % port)

            near.write(b'{"t":"ask","v":"hi"}\n')
            self.assertEqual(far.recv(64), b'{"t":"ask","v":"hi"}\n')
        finally:
            near.close()
            far.close()

    def test_a_closed_socket_is_an_error_not_a_silence(self):
        # "nothing waiting" and "nobody there" look alike to a stream, and only
        # one of them is worth waiting on. Reporting the close as silence would
        # leave a caller polling a board that is no longer at the far end.
        server = socket.socket()
        server.bind(("127.0.0.1", 0))
        server.listen(1)
        port = server.getsockname()[1]

        near = knotlink.open_port("127.0.0.1:%d" % port)
        far, _ = server.accept()
        server.close()
        far.close()

        try:
            with self.assertRaises(knotlink.PortError):
                near.read(64, 0.5)
        finally:
            near.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
