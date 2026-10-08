"""A minimal SCPI client for the DSView remote interface.

It speaks the protocol directly over a socket (TCP or the local socket), so
the tests need nothing but the Python standard library. test_transport.py
also checks the interface with pyvisa when it is installed.
"""

import re
import socket

_ERROR_RE = re.compile(r'(-?\d+),"((?:[^"]|"")*)"')


class ScpiError(AssertionError):
    pass


class ScpiClient:
    def __init__(self, sock, timeout=60):
        sock.settimeout(timeout)
        self.sock = sock
        self.reader = sock.makefile("rb")

    @classmethod
    def tcp(cls, port, host="127.0.0.1", timeout=60):
        return cls(socket.create_connection((host, port), timeout=timeout), timeout)

    @classmethod
    def local(cls, path, timeout=60):
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(timeout)
        sock.connect(path)
        return cls(sock, timeout)

    def close(self):
        self.reader.close()
        self.sock.close()

    # -------------------------------------------------------------- raw I/O

    def write(self, command):
        if isinstance(command, str):
            command = command.encode()
        self.sock.sendall(command + b"\n")

    def read_reply(self):
        """One response message: bytes for a definite-length block, else
        the line without its terminator."""
        first = self.reader.read(1)
        if first == b"":
            raise ConnectionError("connection closed")
        if first == b"\n":
            return ""
        if first == b"#":
            digits = int(self.reader.read(1))
            length = int(self.reader.read(digits))
            data = self.reader.read(length)
            if self.reader.read(1) != b"\n":
                raise ScpiError("block not terminated by a newline")
            return data
        return (first + self.reader.readline()).decode().rstrip("\n")

    def query(self, command):
        self.write(command)
        reply = self.read_reply()
        if isinstance(reply, bytes):
            raise ScpiError("%s replied with a block" % command)
        return reply

    def query_block(self, command):
        self.write(command)
        reply = self.read_reply()
        if not isinstance(reply, bytes):
            raise ScpiError("%s replied %r, not a block" % (command, reply))
        return reply

    # -------------------------------------------------------------- helpers

    def errors(self):
        """Empties the error queue; returns [(code, message), ...]."""
        text = self.query(":SYSTem:ERRor:ALL?")
        errors = [(int(code), msg.replace('""', '"')) for code, msg in _ERROR_RE.findall(text)]
        return [e for e in errors if e[0] != 0]

    def check(self, *commands):
        """Sends set commands, then fails if any of them queued an error."""
        for c in commands:
            self.write(c)
        errors = self.errors()
        if errors:
            raise ScpiError("%s -> %s" % ("; ".join(commands), errors))

    def expect_error(self, command, code):
        self.write(command)
        errors = self.errors()
        codes = [e[0] for e in errors]
        if code not in codes:
            raise ScpiError("%s: expected error %d, got %s" % (command, code, errors))
        return errors

    def opc(self):
        reply = self.query("*OPC?")
        if reply != "1":
            raise ScpiError("*OPC? replied %r" % reply)

    def ask_int(self, command):
        return int(self.query(command))

    def ask_float(self, command):
        return float(self.query(command))

    def ask_list(self, command):
        reply = self.query(command)
        return [] if reply == "" else [unquote(v) for v in split_values(reply)]


def quote(text):
    return '"' + text.replace('"', '""') + '"'


def unquote(value):
    if len(value) >= 2 and value[0] == value[-1] == '"':
        return value[1:-1].replace('""', '"')
    return value


def split_values(text):
    """Splits a comma-separated response, respecting quoted strings."""
    values, current, quoted = [], "", False
    for ch in text:
        if ch == '"':
            quoted = not quoted
        if ch == "," and not quoted:
            values.append(current)
            current = ""
        else:
            current += ch
    values.append(current)
    return values


def block(data):
    """A definite-length block for a set command's parameter."""
    length = str(len(data)).encode()
    return b"#" + str(len(length)).encode() + length + data
