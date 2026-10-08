"""Integration tests of the DSView remote interface (SCPI).

They start one DSView with its demo device and talk to it over TCP and the
local socket. DSView needs its installed data files (decoders, demo
profiles), so point DSVIEW_BIN at an installed binary:

    cmake --install build --prefix /tmp/dsview
    DSVIEW_BIN=/tmp/dsview/bin/DSView python3 -m pytest tests/remote

The window is drawn with Qt's offscreen platform unless DSVIEW_TEST_DISPLAY
is set (then it opens on $DISPLAY). DSVIEW_TEST_KEEP keeps the temporary
home directory, which holds DSView's log.
"""

import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

import pytest

sys.path.insert(0, os.path.dirname(__file__))

from scpi_client import ScpiClient  # noqa: E402

CONFIG = """[UserHistory]
showDocuments=false
showDriverHint=false

[MainFrame]
language=31
style=dark
"""


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class DSViewProcess:
    def __init__(self):
        binary = os.environ.get("DSVIEW_BIN") or shutil.which("DSView")
        if not binary:
            pytest.skip("set DSVIEW_BIN to an installed DSView binary")

        self.root = tempfile.mkdtemp(prefix="dsview-remote-test-")
        self.home = os.path.join(self.root, "home")
        self.runtime = os.path.join(self.root, "run")
        self.files = os.path.join(self.root, "files")
        os.makedirs(os.path.join(self.home, ".config", "DreamSourceLab"))
        os.makedirs(self.runtime, mode=0o700)
        os.makedirs(self.files)
        with open(os.path.join(self.home, ".config", "DreamSourceLab", "DSView.conf"), "w") as f:
            f.write(CONFIG)

        self.port = _free_port()
        self.local_path = os.path.join(self.runtime, "dsview.sock")

        env = dict(os.environ)
        env["HOME"] = self.home
        env["XDG_RUNTIME_DIR"] = self.runtime
        if not os.environ.get("DSVIEW_TEST_DISPLAY"):
            env["QT_QPA_PLATFORM"] = "offscreen"

        self.log_path = os.path.join(self.root, "dsview.log")
        self.log = open(self.log_path, "wb")
        self.proc = subprocess.Popen(
            [binary, "-l", "3", "--remote=%d" % self.port, "--remote-local"],
            env=env, stdout=self.log, stderr=subprocess.STDOUT)

        self._wait_ready()

    def _wait_ready(self):
        deadline = time.time() + 90
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError("DSView exited with %d:\n%s" % (self.proc.returncode, self.log_text()))
            try:
                c = ScpiClient.tcp(self.port, timeout=10)
            except OSError:
                time.sleep(0.5)
                continue
            try:
                if c.query("*IDN?").startswith("DreamSourceLab,") and c.query(":SYSTem:MODE?"):
                    return
            finally:
                c.close()
        raise RuntimeError("DSView did not answer:\n" + self.log_text())

    def log_text(self, full=False):
        self.log.flush()
        with open(self.log_path, "rb") as f:
            text = f.read().decode(errors="replace")
        return text if full else text[-6000:]

    def alive(self):
        return self.proc.poll() is None

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.log.close()
        if not os.environ.get("DSVIEW_TEST_KEEP"):
            shutil.rmtree(self.root, ignore_errors=True)


@pytest.fixture(scope="session")
def dsview():
    proc = DSViewProcess()
    yield proc
    proc.stop()


@pytest.fixture
def scpi(dsview):
    """A fresh TCP connection, with an empty error queue at the end."""
    c = ScpiClient.tcp(dsview.port)
    c.write("*CLS")
    yield c
    try:
        assert dsview.alive(), "DSView crashed:\n" + dsview.log_text()
        leftover = c.errors()
        assert leftover == [], "unchecked errors: %s" % leftover
    finally:
        c.close()


def use_mode(c, mode):
    """A demo device in LOGIC, DSO or ANALOG mode, stopped. The demo driver
    lists more than one device; not every one has every mode."""
    if c.query(":ACQuire:STATe?") != "STOP":
        c.write(":STOP")
        c.opc()

    info = json.loads(c.query(":SYSTem:DEVice:INFO?"))
    if info["kind"] != "DEMO" or mode not in info["modes"]:
        for i, name in enumerate(c.ask_list(":SYSTem:DEVice:LIST?")):
            if not name.startswith("Demo"):
                continue
            c.check(":SYSTem:DEVice %d,FORCE" % i)
            c.opc()
            info = json.loads(c.query(":SYSTem:DEVice:INFO?"))
            if mode in info["modes"]:
                break
        else:
            raise AssertionError("no demo device with %s mode" % mode)

    if c.query(":SYSTem:MODE?") != mode:
        c.check(":SYSTem:MODE " + mode)
        c.opc()
    assert c.query(":SYSTem:MODE?") == mode


def set_points(c, wanted):
    """The listed sample count nearest to wanted."""
    points = [int(p) for p in c.ask_list(":ACQuire:POINts:LIST?")]
    best = min(points, key=lambda p: abs(p - wanted))
    c.check(":ACQuire:POINts %d" % best)
    return best


def short_capture(c):
    """10 MHz, about 128 k samples."""
    c.check(":ACQuire:SRATe 10MHZ")
    return set_points(c, 131072)


def long_capture(c):
    """Settings for a capture that runs for about 10 s."""
    rates = [int(r) for r in c.ask_list(":ACQuire:SRATe:LIST?")]
    c.check(":ACQuire:SRATe %d" % min(rates))
    times = [float(t) for t in c.ask_list(":ACQuire:TIME:LIST?")]
    c.check(":ACQuire:TIME %r" % min(times, key=lambda t: abs(t - 10)))


@pytest.fixture
def logic(scpi):
    use_mode(scpi, "LOGIC")
    # The random pattern offers every sample rate.
    scpi.check(':DEVice:OPTion PATTERN,"random"')
    scpi.opc()
    return scpi


@pytest.fixture
def dso(scpi):
    use_mode(scpi, "DSO")
    return scpi


@pytest.fixture
def analog(scpi):
    use_mode(scpi, "ANALOG")
    return scpi
