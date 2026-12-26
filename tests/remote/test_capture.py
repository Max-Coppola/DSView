"""Captures, data transfer and files, in LOGIC mode."""

import json
import os
import time

import pytest

from helpers import long_capture, single, short_capture, use_mode
from scpi_client import ScpiClient, block, quote


def bit(plane, k):
    return (plane[k // 8] >> (k % 8)) & 1


def test_rate_and_duration(logic):
    rates = [int(r) for r in logic.ask_list(":ACQuire:SRATe:LIST?")]
    assert len(rates) > 3
    for rate in (rates[0], rates[-1], rates[len(rates) // 2]):
        logic.check(":ACQuire:SRATe %d" % rate)
        assert logic.ask_int(":ACQuire:SRATe?") == rate

    logic.check(":ACQuire:SRATe 10MHZ")
    points = [int(p) for p in logic.ask_list(":ACQuire:POINts:LIST?")]
    logic.check(":ACQuire:POINts %d" % points[-1])
    assert logic.ask_int(":ACQuire:POINts?") == points[-1]

    times = [float(t) for t in logic.ask_list(":ACQuire:TIME:LIST?")]
    logic.check(":ACQuire:TIME %r" % times[-1])
    assert logic.ask_float(":ACQuire:TIME?") == pytest.approx(times[-1], rel=1e-6)


def test_values_round_up(logic):
    # A value between two offered ones selects the next larger one.
    rates = sorted(int(r) for r in logic.ask_list(":ACQuire:SRATe:LIST?"))
    logic.check(":ACQuire:SRATe %d" % (rates[0] + 1))
    assert logic.ask_int(":ACQuire:SRATe?") == rates[1]
    logic.expect_error(":ACQuire:SRATe %d" % (rates[-1] + 1), -222)

    logic.check(":ACQuire:SRATe 10MHZ")
    times = sorted(float(t) for t in logic.ask_list(":ACQuire:TIME:LIST?"))
    between = (times[1] + times[2]) / 2
    logic.check(":ACQuire:TIME %r" % between)
    assert logic.ask_float(":ACQuire:TIME?") == pytest.approx(times[2], rel=1e-6)
    logic.expect_error(":ACQuire:TIME %r" % (times[-1] * 2), -222)

    points = sorted(int(p) for p in logic.ask_list(":ACQuire:POINts:LIST?"))
    logic.check(":ACQuire:POINts %d" % (points[1] + 1))
    assert logic.ask_int(":ACQuire:POINts?") == points[2]


def test_single_capture(logic):
    assert single(logic) >= 100000
    assert logic.query(":TRIGger:STATus?") == "STOP"


def test_run_stop(logic):
    logic.check(":ACQuire:MODE SINGle")
    logic.check(":RUN")
    logic.opc()
    assert logic.query(":ACQuire:STATe?") == "STOP"
    logic.check(":STOP")


def test_settings_refused_while_running(logic):
    long_capture(logic)
    try:
        logic.check(":RUN")
        assert logic.query(":ACQuire:STATe?") in ("RUN", "WAIT")
        logic.expect_error(":ACQuire:SRATe 10MHZ", -221)
        assert 0 <= logic.ask_int(":ACQuire:PROGress?") <= 100
    finally:
        logic.check(":STOP")
        logic.opc()
        short_capture(logic)


def test_loop_mode(logic):
    # A loop runs until :STOP, so *OPC does not wait for it. The demo device
    # offers loop mode without stream mode.
    logic.check(":ACQuire:MODE LOOP")
    try:
        logic.check(":RUN")
        logic.opc()
        assert logic.query(":ACQuire:STATe?") in ("RUN", "WAIT")
    finally:
        logic.check(":STOP")
        logic.opc()
        logic.check(":ACQuire:MODE SINGle")


def test_raw_data(logic):
    points = single(logic)
    channels = logic.ask_int(":CHANnel:COUNt?")

    logic.check(":DATA:FORMat RAW", ":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 0")
    pre = json.loads(logic.query(":DATA:PREamble?"))
    assert pre["mode"] == "LOGIC"
    assert pre["samples"] == points
    assert pre["samplerate"] == 10000000
    plane = (points + 7) // 8
    assert pre["bytes"] == plane * len(pre["channels"])
    assert logic.ask_int(":DATA:SIZE?") == pre["bytes"]
    assert len(pre["channels"]) <= channels

    full = logic.query_block(":DATA?")
    assert len(full) == pre["bytes"]

    # A sub-range of one channel is bit-exact with the full transfer.
    index = pre["channels"][1]["index"]
    logic.check(":DATA:SOURce CHAN%d" % index, ":DATA:STARt 3", ":DATA:STOP 1003")
    sub = logic.query_block(":DATA?")
    assert len(sub) == 1000 // 8
    ch_plane = full[plane:2 * plane]
    assert [bit(sub, k) for k in range(1000)] == [bit(ch_plane, k + 3) for k in range(1000)]


def test_csv_and_vcd(logic):
    single(logic)
    logic.check(":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 2000")
    logic.check(":DATA:FORMat CSV")
    csv = logic.query_block(":DATA?").decode()
    lines = [l for l in csv.splitlines() if l and not l.startswith(";")]
    assert lines[0].lower().startswith("time")
    assert len(lines) > 2

    logic.check(":DATA:FORMat VCD")
    vcd = logic.query_block(":DATA?").decode()
    assert "$timescale" in vcd and "$enddefinitions" in vcd


def test_size_cap(logic):
    logic.check(":ACQuire:POINts 1000000")
    single(logic)
    logic.check(":DATA:FORMat RAW", ":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 0")
    assert logic.ask_int(":DATA:SIZE?") > 1024 * 1024

    logic.check(':SYSTem:OPTion "remoteMaxBlockMB",1')
    logic.opc()
    try:
        logic.expect_error(":DATA?", -223)
        logic.check(":DATA:SOURce CHAN0")
        assert len(logic.query_block(":DATA?")) <= 1024 * 1024
    finally:
        logic.check(':SYSTem:OPTion "remoteMaxBlockMB",64')
        logic.opc()


def test_save_export_and_load(dsview, logic):
    single(logic)
    logic.check(":MMEMory:CDIRectory " + quote(dsview.files))
    assert logic.ask_list(":MMEMory:CDIRectory?") == [dsview.files]

    logic.check(':MMEMory:STORe:DATA "cap"')
    logic.opc()
    assert os.path.getsize(os.path.join(dsview.files, "cap.dsl")) > 0

    for name in ("cap.csv", "cap.vcd"):
        logic.check(":MMEMory:STORe:EXPort " + quote(name))
        logic.opc()
        assert os.path.getsize(os.path.join(dsview.files, name)) > 0

    logic.check(':MMEMory:LOAD:DATA "cap.dsl",FORCE')
    logic.opc()
    info = json.loads(logic.query(":SYSTem:DEVice:INFO?"))
    assert info["kind"] == "FILE"
    assert logic.ask_int(":ACQuire:POINts:ACTual?") > 0
    logic.expect_error(":SYSTem:MODE DSO", -221)
    logic.expect_error(':MMEMory:LOAD:DATA "missing.dsl"', -256)


def test_profiles(dsview, logic):
    logic.check(":ACQuire:SRATe 10MHZ", ":CHAN2:LAB \"before\"")
    profile = logic.query_block(":SYSTem:SETup?")
    settings = json.loads(profile)
    assert "channel" in settings

    logic.check(":ACQuire:SRATe 50MHZ", ":CHAN2:LAB \"after\"")
    logic.sock.sendall(b":SYSTem:SETup " + block(profile) + b"\n")
    assert logic.errors() == []
    assert logic.ask_int(":ACQuire:SRATe?") == 10000000
    assert logic.ask_list(":CHAN2:LAB?") == ["before"]

    logic.check(":MMEMory:CDIRectory " + quote(dsview.files))
    logic.check(':MMEMory:STORe:SETup "prof"')
    assert os.path.exists(os.path.join(dsview.files, "prof.dsc"))
    logic.check(":ACQuire:SRATe 50MHZ")
    logic.check(':MMEMory:LOAD:SETup "prof.dsc"')
    assert logic.ask_int(":ACQuire:SRATe?") == 10000000

    logic.check(":CHAN2:LAB \"2\"")

    logic.sock.sendall(b":SYSTem:SETup " + block(b"{not json") + b"\n")
    assert logic.errors()


def test_reset(scpi):
    # *RST loads the device's default profile, as File > Default does. Of
    # the demo's modes only DSO has one.
    use_mode(scpi, "LOGIC")
    scpi.expect_error("*RST", -221)
    use_mode(scpi, "DSO")
    scpi.check("*RST")
    scpi.opc()
    default = scpi.query(":CHAN0:COUPling?")
    scpi.check(":CHAN0:COUPling " + ("AC" if default == "DC" else "DC"))
    scpi.check("*RST")
    scpi.opc()
    assert scpi.query(":CHAN0:COUPling?") == default



def test_busy_while_reading(dsview, logic):
    # While one client reads the capture, another can't change it.
    logic.check(":ACQuire:POINts 4000000")
    single(logic)
    logic.check(":DATA:FORMat CSV", ":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 0")
    other = ScpiClient.tcp(dsview.port)
    try:
        logic.write(":DATA?")
        time.sleep(0.2)     # the CSV export takes about a second
        other.write(":ACQuire:SRATe 10MHZ")
        assert [e[0] for e in other.errors()] == [-200]
        assert len(logic.read_reply()) > 0
        other.check(":ACQuire:SRATe 10MHZ")
    finally:
        other.close()
