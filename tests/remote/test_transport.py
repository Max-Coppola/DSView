"""The two servers (TCP and the local socket), several clients, and a
standard VISA client."""

import os
import sys

import pytest

from scpi_client import ScpiClient


@pytest.mark.skipif(sys.platform == "win32", reason="Unix domain socket")
def test_local_socket(dsview, scpi):
    assert os.path.exists(dsview.local_path)
    # Only the user may connect.
    assert os.stat(dsview.local_path).st_mode & 0o077 == 0

    local = ScpiClient.local(dsview.local_path)
    try:
        assert local.query("*IDN?") == scpi.query("*IDN?")
        local.write(":FOO")
        assert local.ask_int(":SYST:ERR:COUN?") == 1
        local.errors()
    finally:
        local.close()


def test_several_clients(dsview):
    clients = [ScpiClient.tcp(dsview.port) for _ in range(4)]
    try:
        for c in clients:
            c.write("*IDN?")
        replies = [c.read_reply() for c in clients]
        assert len(set(replies)) == 1
    finally:
        for c in clients:
            c.close()


def test_client_disconnect_mid_query(dsview, scpi):
    c = ScpiClient.tcp(dsview.port)
    c.write(":SYSTem:HELP:HEADers?")
    c.close()
    scpi.opc()


def test_servers_logged(dsview, scpi):
    log = dsview.log_text(full=True)
    assert "Remote control listening on TCP 127.0.0.1:%d" % dsview.port in log
    if sys.platform != "win32":
        assert "Remote control listening on local socket" in log


def test_rw_lock(dsview, logic):
    other = ScpiClient.tcp(dsview.port)
    try:
        logic.check(":SYSTem:RWLock")
        assert logic.query(":SYSTem:RWLock?") == "1"
        # The lock disables the GUI's controls; remote clients still work.
        assert other.query(":SYSTem:RWLock?") == "1"
        other.check(":SYSTem:LOCal")
        assert logic.query(":SYSTem:RWLock?") == "0"
    finally:
        logic.write(":SYSTem:LOCal")
        other.close()


def test_rw_lock_released_on_disconnect(dsview, scpi):
    c = ScpiClient.tcp(dsview.port)
    c.check(":SYSTem:RWLock")
    assert scpi.query(":SYSTem:RWLock?") == "1"
    c.close()
    for _ in range(50):
        if scpi.query(":SYSTem:RWLock?") == "0":
            break
    assert scpi.query(":SYSTem:RWLock?") == "0"


def test_pyvisa(dsview, logic):
    pyvisa = pytest.importorskip("pyvisa")
    pytest.importorskip("pyvisa_py")

    rm = pyvisa.ResourceManager("@py")
    inst = rm.open_resource("TCPIP0::127.0.0.1::%d::SOCKET" % dsview.port,
                            read_termination="\n", write_termination="\n", timeout=60000)
    try:
        assert inst.query("*IDN?").startswith("DreamSourceLab,")
        inst.write(":ACQuire:SRATe 10MHZ")
        assert int(inst.query(":ACQuire:SRATe?")) == 10000000
        inst.write(":SINGle")
        assert inst.query("*OPC?") == "1"

        inst.write(":DATA:FORMat RAW;:DATA:SOURce CHAN0;:DATA:STARt 0;:DATA:STOP 4096")
        data = inst.query_binary_values(":DATA?", datatype="B", container=bytes)
        assert len(data) == 4096 // 8

        assert inst.query(":SYSTem:ERRor?") == '0,"No error"'
    finally:
        inst.write(":DATA:SOURce ALL;:DATA:STOP 0")
        inst.close()
        rm.close()
