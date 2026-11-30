"""The transport: bytes, with no idea that a frame exists.

`link.py` above it does the cutting and the decoding, so swapping the cable for
something else - a socket, a simulator, a network stream - is one class here and
no change above.
"""

import glob
import select
import socket
import time

# The board's answers fix the rate: KNOT_BOARD_CONSOLE_BAUD. The link shares UART0
# with the logs, and 460800 garbles on this bridge, so the default is the rate
# the firmware runs at.
DEFAULT_BAUD = 115200

# The port the board serves the link on, when it serves one. A fact of the
# board's own build (`KNOT_BOARD_LINK_PORT`), so the client's default has to be
# the same number.
DEFAULT_NET_PORT = 7373

DEFAULT_PORTS = ("/dev/cu.usbserial*", "/dev/cu.wchusbserial*",
                 "/dev/ttyUSB*", "/dev/ttyACM*")


class PortError(Exception):
    """The bytes could not move: no device, or a peer that stopped reading."""


class Port:
    """A byte stream. Every read and every write is bounded in time.

    An unbounded one on either side is what freezes a caller, and a frozen
    caller holding the port looks exactly like a dead board.
    """

    name = "port"

    def write(self, data):
        raise NotImplementedError

    def read(self, size, timeout):
        raise NotImplementedError

    def reset(self):
        """Ask the chip for a fresh boot, by pulsing the modem control lines."""

    def discard_input(self):
        """Throw away whatever is already waiting, without waiting for more."""

    def close(self):
        raise NotImplementedError

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()


class SerialPort(Port):
    name = "serial"

    def __init__(self, path, baud=DEFAULT_BAUD, send_timeout=1.0):
        # Imported late: only a real cable needs pyserial, and a virtual port has
        # to keep working on a machine that never installed it.
        import serial

        self.path = path
        self._serial = serial

        # A port that is not there is the ordinary mistyped-device case, and every
        # caller above already knows `PortError` as "the link cannot start": letting
        # the library's own exception through would make the one mistake a person
        # makes most often the one that prints a traceback.
        try:
            self._ser = serial.Serial(path, baud, timeout=0.05,
                                      write_timeout=send_timeout)
        except (serial.SerialException, OSError, ValueError) as err:
            raise PortError(str(err)) from None

        # The ESP32-S3's native USB Serial/JTAG holds the chip in reset while
        # DTR/RTS are asserted, and the K10 is on that link. Opening a port is
        # not a request to reboot: leave both released, and let `reset()` pulse
        # them when a caller asks for one.
        try:
            self._ser.dtr = False
            self._ser.rts = False
        except (serial.SerialException, OSError):
            pass

        self.discard_input()

        # The K10's USB Serial/JTAG resets on the modem-line transition of
        # opening a pyserial port. The pause lets the console come up before the
        # first frame. A board already on the network is read over TCP
        # (`host:port`), which resets nothing.
        time.sleep(0.30)

    def reset(self):
        # The ESP32 auto-reset circuit is a pulse, not a level: DTR low leaves
        # IO0 high, then RTS high holds EN low and RTS low releases it. The
        # `nocard.py` instrument uses the same sequence for the same board; a
        # pair of lines held low is not a reset, and the boot/cut tests that
        # depended on it were measuring a board that never rebooted.
        self._ser.dtr = False
        self._ser.rts = True
        time.sleep(0.15)
        self._ser.rts = False
        time.sleep(0.05)

    def write(self, data):
        try:
            self._ser.write(data)
        except self._serial.SerialException as err:
            raise PortError(f"write failed, the board may not be reading: {err}") from None

    def read(self, size, timeout):
        # The timeout is never changed after open: pyserial's setter reconfigures
        # the port (tcsetattr, plus an ioctl for a non-standard rate), and doing
        # that on every poll garbles the input. Wait for readability instead, then
        # take only what has actually arrived.
        try:
            ready, _, _ = select.select([self._ser.fd], [], [], max(timeout, 0))
        except (OSError, ValueError) as err:
            raise PortError(f"waiting for the port failed: {err}") from None

        if not ready:
            return b""

        try:
            waiting = self._ser.in_waiting or 1
            return self._ser.read(min(size, waiting))
        except self._serial.SerialException as err:
            raise PortError(f"read failed: {err}") from None

    def discard_input(self):
        self._ser.reset_input_buffer()

    def close(self):
        if self._ser.is_open:
            self._ser.close()


class TcpPort(Port):
    """The same byte stream over a socket: no TLS, no length prefix.

    A frame ends at `\\n`, which a stream delivers in order and intact, so the
    protocol needs nothing a socket does not already give - this class is the
    whole of what "the link over the network" costs on this side.
    """

    name = "tcp"

    def __init__(self, host, port=DEFAULT_NET_PORT, send_timeout=1.0,
                 connect_timeout=4.0):
        # A bracket belongs to the spelling of an IPv6 literal, not to the host.
        host = host.strip("[]")
        self.path = f"{host}:{port}"

        try:
            self._sock = socket.create_connection((host, port), timeout=connect_timeout)
        except OSError as err:
            raise PortError(f"cannot reach {self.path}: {err}") from None

        self._sock.settimeout(send_timeout)

        # Nagle holds a small frame for up to 40 ms waiting for company, which a
        # streamed answer shows as stutter. Off before the first byte.
        self._sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def write(self, data):
        try:
            self._sock.sendall(data)
        except socket.timeout:
            raise PortError("the socket timed out, the board is not reading") from None
        except OSError as err:
            raise PortError(f"write to {self.path} failed: {err}") from None

    def read(self, size, timeout):
        try:
            ready, _, _ = select.select([self._sock], [], [], max(timeout, 0))
        except (OSError, ValueError) as err:
            raise PortError(f"waiting for {self.path} failed: {err}") from None

        if not ready:
            return b""

        try:
            chunk = self._sock.recv(size)
        except socket.timeout:
            return b""
        except OSError as err:
            raise PortError(f"read from {self.path} failed: {err}") from None

        # A closed socket reads as an empty read, and an empty read is a fact the
        # caller has to hear: reporting it as "nothing waiting" would leave a
        # caller waiting on a board that is no longer there.
        if not chunk:
            raise PortError(f"{self.path} closed the connection")
        return chunk

    def close(self):
        try:
            self._sock.close()
        except OSError:
            pass


class VirtualPort(Port):
    """A Unix socket that behaves like the cable: bytes, order, no message edges.

    Deliberately not a pty - a pty would let the line discipline do its own
    editing and buffering, and then the tests would be about the terminal rather
    than about the link.
    """

    name = "virtual"

    def __init__(self, path, send_timeout=1.0):
        self.path = path
        self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._sock.settimeout(send_timeout)
        try:
            self._sock.connect(path)
        except OSError as err:
            self._sock.close()
            raise PortError(f"cannot reach the virtual port {path}: {err}") from None

    @classmethod
    def from_socket(cls, sock, name="virtual"):
        """Wrap a socket that is already connected, as a test's socketpair is."""
        port = cls.__new__(cls)
        port.path = name
        port._sock = sock
        sock.settimeout(1.0)
        return port

    def write(self, data):
        try:
            self._sock.sendall(data)
        except socket.timeout:
            raise PortError("the virtual port timed out, the peer is not reading") from None
        except OSError as err:
            raise PortError(f"write to the virtual port failed: {err}") from None

    def read(self, size, timeout):
        try:
            ready, _, _ = select.select([self._sock], [], [], max(timeout, 0))
        except (OSError, ValueError) as err:
            raise PortError(f"waiting for the virtual port failed: {err}") from None

        if not ready:
            return b""

        try:
            return self._sock.recv(size)
        except socket.timeout:
            return b""
        except OSError as err:
            raise PortError(f"read from the virtual port failed: {err}") from None

    def discard_input(self):
        while select.select([self._sock], [], [], 0)[0]:
            if not self._sock.recv(4096):
                return

    def close(self):
        self._sock.close()


def find_serial_port(explicit=None):
    if explicit:
        return explicit

    for pattern in DEFAULT_PORTS:
        found = sorted(glob.glob(pattern))
        if found:
            return found[0]

    raise PortError("no USB serial port found; pass --port, or point it at a virtual one")


def looks_like_net(spec):
    """`host:port`, and nothing that could be a path.

    An absolute path begins with `/` and a host never does, so a cable, a unix
    socket and a network address are told apart by shape alone - which is what
    lets one `--port` cover all three.
    """
    if not spec or spec.startswith("/"):
        return False

    host, sep, port = spec.rpartition(":")
    return bool(sep and host and port.isdigit())


def open_port(spec=None, baud=DEFAULT_BAUD, virtual=False):
    """Pick a transport. A `/dev/` path is a cable, `host:port` is the network,
    anything else is a unix socket.

    One `--port` argument then covers all of them, which is what makes the same
    command usable against a simulator, against the board on the desk, and
    against the same board once it is on the network.
    """
    if isinstance(spec, Port):
        return spec
    if virtual:
        if not spec:
            raise PortError("a virtual port needs a path, e.g. /tmp/knot.sock")
        return VirtualPort(spec)
    if looks_like_net(spec):
        host, _, port = spec.rpartition(":")
        return TcpPort(host, int(port))
    if spec and not spec.startswith("/dev/"):
        return VirtualPort(spec)
    return SerialPort(find_serial_port(spec), baud=baud)
