#!/usr/bin/env python3
"""A stand-in for an OpenAI-compatible endpoint, shaped like the real one.

The board's own turn has two halves: getting there (DNS, TCP, TLS, a chunked
request body) and reading what comes back (chunked transfer, an SSE stream, tool
calls). The first half can be proven against any endpoint, because a 401 is
still a handshake; the second needs a 200, and renting one costs a key.

This serves the 200. It answers on a raw socket so the response is chunked the
way a real gateway sends it - one `data:` frame per chunk, `[DONE]` last - which
is what the board's parser has to survive.

    python3 tools/sse_stub.py --port 8099
    python3 tools/sse_stub.py --port 8099 --body prompt.json
    python3 tools/sse_stub.py --port 8099 --long
    python3 tools/sse_stub.py --port 8099 --mode stall --stall 90
    python3 tools/sse_stub.py --port 8099 --mode status --status 500
    python3 tools/sse_stub.py --port 8099 --mode junk
    python3 tools/provision.py --port /dev/tty.usbserial-* \\
        set llm.base http://192.168.1.10:8099/chat/completions

`--body` keeps what the board sent. The answer is a fixture; the request is the
subject, and a prompt is only worth checking byte for byte if the bytes survive.

`--mode` is the other half of that: a turn that ends badly has to end visibly,
and `tester/l1/stub.py` drives all four modes against the board so "a stalled
stream is not an answer" is a test rather than a claim.
"""

import argparse
import json
import socket
import sys
import time

CHUNKS = [
    "What you asked today",
    " is an SSE stream",
    ", and receiving it means the path works.",
]

# One delta far larger than the board's 512 B read buffer, so a single frame has
# to survive being split across reads.
LONG = "The weather is sunny today, twenty-two degrees, good for going out. " * 30

REASONS = {200: b"OK", 404: b"Not Found", 500: b"Internal Server Error",
           503: b"Service Unavailable"}


def read_request(conn):
    """Drain the head and the chunked body, so the answer is not written into a
    socket the client is still shouting into."""
    buf = b""
    while b"\r\n\r\n" not in buf:
        more = conn.recv(4096)
        if not more:
            return buf, b""
        buf += more

    head, _, body = buf.partition(b"\r\n\r\n")

    if b"transfer-encoding: chunked" in head.lower():
        while not body.endswith(b"0\r\n\r\n"):
            more = conn.recv(4096)
            if not more:
                break
            body += more
    return head, body


def unchunk(body):
    """The request body as the board wrote it: the chunks are the transport's,
    and a prompt is what the board meant to say."""
    out = b""

    while body:
        line, _, rest = body.partition(b"\r\n")

        try:
            size = int(line.split(b";")[0], 16)
        except ValueError:
            return out if out else body

        if size == 0:
            break
        out += rest[:size]
        body = rest[size + 2:]
    return out


def frame(text_or_done):
    if text_or_done == "[DONE]":
        return "data: [DONE]\n\n"

    payload = {
        "choices": [{"index": 0, "delta": {"content": text_or_done}, "finish_reason": None}],
    }
    return "data: " + json.dumps(payload, ensure_ascii=False) + "\n\n"


def send_head(conn, status=200):
    conn.sendall(b"HTTP/1.1 %d %s\r\n"
                 b"Content-Type: text/event-stream\r\n"
                 b"Cache-Control: no-cache\r\n"
                 b"Transfer-Encoding: chunked\r\n"
                 b"Connection: close\r\n\r\n"
                 % (status, REASONS.get(status, b"Error")))


def send_chunk(conn, text):
    body = frame(text).encode("utf-8")
    conn.sendall(b"%x\r\n" % len(body) + body + b"\r\n")


def send_end(conn):
    conn.sendall(b"0\r\n\r\n")


def answer(conn, long=False):
    send_head(conn)
    pieces = ([LONG] if long else []) + CHUNKS

    for piece in pieces:
        send_chunk(conn, piece)
    send_end(conn)
    print(f"-> {len(pieces)} deltas and [DONE]", flush=True)


def stall(conn, seconds):
    """One delta, then silence with the socket still open: the peer that thinks
    for ever, which is the failure the board's stall timer exists for."""
    send_head(conn)
    send_chunk(conn, CHUNKS[0])
    print(f"-> one delta, then {seconds:.0f} s of nothing", flush=True)
    time.sleep(seconds)


def status(conn, code):
    body = b'{"error":"refused by the stub"}\n'
    conn.sendall(b"HTTP/1.1 %d %s\r\n"
                 b"Content-Type: application/json\r\n"
                 b"Content-Length: %d\r\n"
                 b"Connection: close\r\n\r\n" % (code, REASONS.get(code, b"Error"), len(body)))
    conn.sendall(body)
    print(f"-> {code} and {len(body)} B", flush=True)


def junk(conn):
    """A 200 that carries nothing an SSE parser can use, and ends cleanly: the
    board has to call that an empty answer rather than a silent success."""
    send_head(conn)
    for line in ("<html><body>gateway</body></html>", "event: message",
                 "data: not json at all"):
        body = (line + "\n\n").encode("utf-8")
        conn.sendall(b"%x\r\n" % len(body) + body + b"\r\n")
    send_end(conn)
    print("-> 3 unusable frames and a clean end", flush=True)


def serve(conn, args):
    head, body = read_request(conn)
    line = head.split(b"\r\n", 1)[0].decode("utf-8", "replace")
    print(f"<- {line}", flush=True)

    # What the board actually said, kept for the reader who has to check a prompt
    # byte for byte: the answer above is a fixture, the question is the subject.
    if args.body:
        said = unchunk(body)

        with open(args.body, "wb") as f:
            f.write(said)
        print(f"= {len(said)} B of request body in {args.body}", flush=True)
    elif body:
        print(f"= {len(unchunk(body))} B of request body dropped "
              f"(pass --body to keep it)", flush=True)

    if args.mode == "answer":
        answer(conn, args.long)
    elif args.mode == "stall":
        stall(conn, args.stall)
    elif args.mode == "status":
        status(conn, args.status)
    else:
        junk(conn)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=8099)
    parser.add_argument("--once", action="store_true", help="answer one request and exit")
    parser.add_argument("--body", help="write the request body here, de-chunked")
    parser.add_argument("--long", action="store_true",
                        help="one delta of about 1.7 KB before the short ones")
    parser.add_argument("--mode", choices=("answer", "stall", "status", "junk"),
                        default="answer",
                        help="what the wire does: answer, go quiet, refuse, or "
                             "carry nothing an SSE parser can use")
    parser.add_argument("--status", type=int, default=500,
                        help="with --mode status, the code to answer")
    parser.add_argument("--stall", type=float, default=90.0,
                        help="with --mode stall, how long to say nothing")
    args = parser.parse_args(argv)

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server:
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind(("0.0.0.0", args.port))
        server.listen(1)
        print(f"listening on {args.port} ({args.mode})", flush=True)

        while True:
            conn, peer = server.accept()
            with conn:
                print(f"= {peer[0]}", flush=True)
                try:
                    serve(conn, args)
                except OSError as why:
                    print(f"! {why}", flush=True)
            if args.once:
                return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
