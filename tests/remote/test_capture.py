"""Captures, data transfer and files, in LOGIC mode."""

import json
import os

import pytest

from conftest import long_capture, short_capture, use_mode
from scpi_client import block, quote


def capture(c):
    c.check(":SINGle")
    c.opc()
    assert c.query(":ACQuire:STATe?") == "STOP"
    points = c.ask_int(":ACQuire:POINts:ACTual?")
    assert points > 0
    return points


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

    logic.expect_error(":ACQuire:SRATe 12345", -222)


def test_single_capture(logic):
    short_capture(logic)
    points = capture(logic)
    assert points >= 100000
    assert logic.query(":TRIGger:STATus?") in ("TRIG", "STOP", "WAIT", "AUTO")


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
        if logic.query(":ACQuire:STATe?") == "RUN":
            logic.expect_error(":ACQuire:SRATe 10MHZ", -221)
            progress = logic.ask_int(":ACQuire:PROGress?")
            assert 0 <= progress <= 100
    finally:
        logic.check(":STOP")
        logic.opc()
        short_capture(logic)


def test_raw_data(logic):
    short_capture(logic)
    points = capture(logic)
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

    logic.check(":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 0")


def test_csv_and_vcd(logic):
    capture(logic)
    logic.check(":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 2000")
    try:
        logic.check(":DATA:FORMat CSV")
        csv = logic.query_block(":DATA?").decode()
        lines = [l for l in csv.splitlines() if l and not l.startswith(";")]
        assert lines[0].lower().startswith("time")
        assert len(lines) > 2

        logic.check(":DATA:FORMat VCD")
        vcd = logic.query_block(":DATA?").decode()
        assert "$timescale" in vcd and "$enddefinitions" in vcd
    finally:
        logic.check(":DATA:FORMat RAW", ":DATA:STOP 0")


def test_size_cap(logic):
    logic.check(":ACQuire:SRATe 10MHZ")
    points = [int(p) for p in logic.ask_list(":ACQuire:POINts:LIST?")]
    logic.check(":ACQuire:POINts %d" % min(p for p in points if p >= 1000000))
    capture(logic)
    logic.check(":DATA:FORMat RAW", ":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 0")
    assert logic.ask_int(":DATA:SIZE?") > 1024 * 1024

    logic.check(':SYSTem:OPTion "remoteMaxBlockMB",1')
    logic.opc()
    try:
        logic.expect_error(":DATA?", -223)
        logic.check(":DATA:SOURce CHAN0")
        assert len(logic.query_block(":DATA?")) <= 1024 * 1024
    finally:
        logic.check(':SYSTem:OPTion "remoteMaxBlockMB",64', ":DATA:SOURce ALL")
        short_capture(logic)
        logic.opc()


def test_save_export_and_load(dsview, logic):
    short_capture(logic)
    capture(logic)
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
