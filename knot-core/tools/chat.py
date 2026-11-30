#!/usr/bin/env python3
"""One window, one board: a question typed, an answer that streams in.

    ./chat.py                            # the first USB serial port
    ./chat.py -p /dev/cu.usbserial-XXXX
    ./chat.py -p 192.168.1.20:7373       # over the network link, once a board serves one

The rows are `ask` up and `delta`, `say` and `err` down, which is `doc/link.md`
and nothing else. `state` rows and the board's own log lines are read and not
drawn: what a person wants from this window is the conversation, and the
diagnostics already have `ask.py` and `status.py`.

Needs tkinter, which the system Python ships with. On macOS that Python carries
Tk 8.5; `/opt/homebrew/bin/python3.11` carries 8.6 and draws a cleaner window.
"""

import argparse
import os
import queue
import sys
import threading
import time
import tkinter as tk
from tkinter import font as tkfont

from _runtime import install

install()

from knotlink import Link, LinkError, PortError

# A delta is a token or two, so the drain has to run far more often than a person
# types; it is one queue read when nothing is waiting.
POLL_MS = 30

# A board reboots, a router drops it, a lid closes. The window outlives all three
# rather than making the person restart it.
RETRY_MS = 5000

# The answers are usually Chinese, and a font without CJK draws boxes instead.
# First one present wins; `TkDefaultFont` is the fallback that always exists.
CHAT_FAMILIES = ("PingFang SC", "Hiragino Sans GB", "Heiti SC", "Microsoft YaHei",
                 "Noto Sans CJK SC", "Helvetica")


def palette(root):
    """The colours the text needs, chosen for the appearance in force.

    Tk hands over the window colour the system chose, so one luminance test
    covers light and dark on every platform without asking the OS anything. That
    colour is also resolved to a literal here: the frames accept the system's own
    symbolic name and follow it, but a Text given that name draws black.

    The widgets themselves are left native - macos ignores a background set on an
    Entry or a Button, and a window that mixes an enforced colour with a native
    one is the mismatch this avoids.
    """
    red, green, blue = (value >> 8 for value in root.winfo_rgb(root.cget("background")))
    page = "#%02x%02x%02x" % (red, green, blue)
    dark = 0.299 * red + 0.587 * green + 0.114 * blue < 128

    return {
        "page": page,
        "ink": "#e6e6e6" if dark else "#202020",
        "mine": "#8ab4f8" if dark else "#0d47a1",
        "alarm": "#ff8a80" if dark else "#c62828",
        "quiet": "#9a9a9a" if dark else "#8a8a8a",
        "up": "#81c784" if dark else "#2e7d32",
    }


class Reader:
    """The link on its own thread, so a stalled turn never freezes the window.

    Nothing here touches Tk: rows leave through one queue, and the main thread
    drains it on a timer. A socket and a widget do not share a thread safely, and
    a window that blocks on a read is a window a person calls dead.
    """

    def __init__(self, spec, events):
        self.spec = spec
        self.events = events
        self.outbox = queue.Queue()
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, name="link", daemon=True)

    def start(self):
        self._thread.start()

    def stop(self):
        self._stop.set()

    def send(self, t, v=""):
        # Queued rather than written: the socket belongs to the thread above, and
        # a write from the main thread would be two writers on one stream.
        self.outbox.put((t, v))

    def _run(self):
        while not self._stop.is_set():
            try:
                link = Link(self.spec)
            except (PortError, LinkError) as err:
                self.events.put(("down", str(err)))
                self._stop.wait(RETRY_MS / 1000.0)
                continue

            self.events.put(("up", link.name))
            self._pump(link)
            link.close()

            if not self._stop.is_set():
                self.events.put(("down", "the link ended"))

    def _pump(self, link):
        """Send what was typed, then read what arrived, until the link breaks."""
        while not self._stop.is_set():
            while True:
                try:
                    t, v = self.outbox.get_nowait()
                except queue.Empty:
                    break

                try:
                    link.send(t, v, k="c0")
                except (PortError, LinkError) as err:
                    self.events.put(("down", str(err)))
                    return

            try:
                rows = link.read(0.1)
            except (PortError, LinkError) as err:
                self.events.put(("down", str(err)))
                return

            for row in rows:
                self.events.put(("row", row))


class Chat:
    """The window: one turn at a time, because the board allows one.

    The client tracks the turn itself so the input can close while the answer
    arrives. The board would refuse a second `ask` with `busy`, but a window that
    lets a person type into a refusal is a window that looks broken.
    """

    IDLE, OPEN = range(2)

    def __init__(self, root, spec):
        self.root = root
        self.events = queue.Queue()
        self.reader = Reader(spec, self.events)
        self.colour = palette(root)
        self.state = self.IDLE
        self.streamed = False      # a delta has been drawn for this turn
        self.started = 0.0
        self.online = False
        self.where = spec or "the first USB serial port"

        self._build()
        self.root.protocol("WM_DELETE_WINDOW", self._quit)
        self.reader.start()
        self._tick = self.root.after(POLL_MS, self._drain)

    # ---- the window ----

    def _build(self):
        self.root.title("knot")
        self.root.geometry("580x640")
        self.root.minsize(420, 360)

        self.font = self._font(14)
        self.note_font = self._font(11)

        bar = tk.Frame(self.root, padx=14, pady=9)
        bar.pack(fill="x")

        self.status = tk.Label(bar, text=self.where, anchor="w", font=self.note_font,
                               foreground=self.colour["quiet"])
        self.status.pack(fill="x")

        body = tk.Frame(self.root)
        body.pack(fill="both", expand=True)

        bar_scroll = tk.Scrollbar(body)
        bar_scroll.pack(side="right", fill="y")

        # The page is the window's own colour, so the transcript reads as part of
        # the window rather than as a sheet laid on top of it.
        self.text = tk.Text(body, wrap="word", state="disabled", borderwidth=0,
                            highlightthickness=0, padx=16, pady=6, cursor="arrow",
                            background=self.colour["page"],
                            foreground=self.colour["ink"], font=self.font,
                            yscrollcommand=bar_scroll.set)
        self.text.pack(side="left", fill="both", expand=True)
        bar_scroll.configure(command=self.text.yview)

        # A question is the person's, so it sits on the right margin the way it
        # would in any messenger. `rmargin` is what keeps an answer off that edge.
        self.text.tag_configure("me", justify="right", foreground=self.colour["mine"],
                                spacing1=14, spacing3=3, lmargin1=80)
        self.text.tag_configure("board", foreground=self.colour["ink"],
                                lmargin2=0, rmargin=80, spacing1=3, spacing3=8)
        self.text.tag_configure("err", foreground=self.colour["alarm"],
                                spacing1=3, spacing3=8)
        self.text.tag_configure("meta", foreground=self.colour["quiet"],
                                font=self.note_font, spacing3=6)

        foot = tk.Frame(self.root, padx=14, pady=12)
        foot.pack(fill="x")

        self.entry = tk.Entry(foot, font=self.font)
        self.entry.pack(side="left", fill="x", expand=True, ipady=4)
        self.entry.bind("<Return>", lambda _event: self._ask())

        tk.Button(foot, text="ask", command=self._ask).pack(side="right", padx=(8, 0))

        self.entry.focus_set()

    def _font(self, size):
        families = set(tkfont.families(self.root))

        for name in CHAT_FAMILIES:
            if name in families:
                return (name, size)
        return ("TkDefaultFont", size)

    def _quit(self):
        self.reader.stop()
        # The timer is cancelled rather than left to fire at a destroyed window:
        # shutting down would otherwise end in a traceback nobody can act on.
        self.root.after_cancel(self._tick)
        self.root.destroy()

    # ---- drawing ----

    def _append(self, chunk, tag):
        self.text.configure(state="normal")
        self.text.insert("end", chunk, tag)
        self.text.configure(state="disabled")
        self.text.see("end")

    def _say_status(self, text, colour):
        self.status.configure(text=text, foreground=colour)

    # ---- one turn ----

    def _ask(self):
        question = self.entry.get().strip()

        if not question or self.state != self.IDLE:
            return

        if not self.online:
            self._append("\n! the board is not on the link yet", "err")
            return

        self.entry.delete(0, "end")
        self._append("\n" + question, "me")

        self.streamed = False
        self.said = False
        self.whole = False
        self.started = time.monotonic()
        self.state = self.OPEN
        self._say_status("waiting for the board", self.colour["quiet"])
        self.reader.send("ask", question)

    def _row(self, row):
        if row.t == "delta":
            if not self.streamed:
                self._append("\n", "board")
                self.streamed = True
                self._say_status("answering", self.colour["quiet"])
            self._append(row.v, "board")
            return

        if row.t == "say":
            # The whole answer, in chunks, and an empty one ends it: drawn only
            # when no delta came, so a turn is never said twice, and never cut at
            # its first frame when the answer runs past a chunk.
            if not self.streamed and row.v:
                self._append(("" if self.said else "\n") + row.v, "board")
                self.said = True

            self.whole = not row.v
            return

        if row.t == "state":
            # `idle` after the answer is whole is the turn written down: the core
            # still holds the old question while the record lands, so the next one
            # is refused `busy` before this row.
            if self.whole and row.v.startswith("idle"):
                self._close()
            return

        if row.t == "err":
            # The board refuses a turn it cannot start, and `say` never comes for
            # one, so a refusal is also the end of it.
            self._append("\n! " + row.v, "err")
            self._close()
            return

        # `mic` and `play` are the board's own announcements, not the conversation.

    def _close(self):
        if self.state == self.OPEN:
            self._append("   %.1fs" % (time.monotonic() - self.started), "meta")

        self.state = self.IDLE
        if self.online:
            self._say_status(self.where, self.colour["up"])
        self.entry.focus_set()

    # ---- the queue ----

    def _drain(self):
        try:
            while True:
                kind, payload = self.events.get_nowait()

                if kind == "up":
                    self.online = True
                    self.where = payload
                    self._say_status(self.where, self.colour["up"])
                elif kind == "down":
                    self.online = False
                    self.state = self.IDLE
                    self._say_status("%s  -  %s" % (self.where, payload),
                                     self.colour["alarm"])
                else:
                    self._row(payload)
        except queue.Empty:
            pass

        self._tick = self.root.after(POLL_MS, self._drain)


def main(argv):
    parser = argparse.ArgumentParser(description="A chat window over the Knot link.")
    parser.add_argument("-p", "--port", default=os.environ.get("KNOT_PORT"),
                        help="serial device, or host:port for the network link "
                             "(default: the first USB serial port)")
    args = parser.parse_args(argv)

    try:
        root = tk.Tk()
    except tk.TclError as err:
        print("chat: no window: %s" % err, file=sys.stderr)
        print("chat: /opt/homebrew/bin/python3.11 carries a Tk that draws one",
              file=sys.stderr)
        return 2

    Chat(root, args.port or "")
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
