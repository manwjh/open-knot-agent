"""The host side of Knot Link: `doc/link.md`, in three layers.

    frame.py   one row, encoded or decoded; knows no vocabulary
    port.py    bytes over a cable or a socket
    link.py    cutting, sending, and waiting for a board to finish booting

The point of the split is that only `frame.py` knows the wire. Anything built on
top - a one-shot provisioner, an editor panel - sends and receives rows, so a
field limit or a key order changes in exactly one file.
"""

from .frame import MAX_ID, MAX_LINE, MAX_VALUE, Frame, FrameError, decode, encode
from .link import LineReader, Link, LinkError, answers, setting_of
from .port import DEFAULT_BAUD, Port, PortError, TcpPort, open_port

__all__ = [
    "DEFAULT_BAUD", "Frame", "FrameError", "LineReader", "Link", "LinkError",
    "MAX_ID", "MAX_LINE", "MAX_VALUE", "Port", "PortError", "TcpPort", "answers",
    "decode", "encode", "open_port", "setting_of",
]
