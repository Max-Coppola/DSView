"""Oscilloscope and analog (data recorder) modes, with the demo's sine
waves."""

import json
import math
import struct
import time

import pytest

from scpi_client import quote


def single(c):
    c.check(":SINGle")
    c.opc()


def test_timebase_and_vdiv(dso):
    scales = [float(s) for s in dso.ask_list(":TIMebase:SCALe:LIST?")]
    assert len(scales) > 3
    old = dso.query(":TIMebase:SCALe?")
    dso.check(":TIMebase:SCALe %r" % scales[1])
    assert dso.ask_float(":TIMebase:SCALe?") == pytest.approx(scales[1])
    dso.check(":TIMebase:SCALe " + old)

    vdivs = [float(v) for v in dso.ask_list(":CHAN0:SCALe:LIST?")]
    old = dso.query(":CHAN0:SCALe?")
    dso.check(":CHAN0:SCALe %r" % vdivs[-1])
    assert dso.ask_float(":CHAN0:SCALe?") == pytest.approx(vdivs[-1])
    dso.check(":CHAN0:SCALe " + old)

    for coupling in ("AC", "DC"):
        dso.check(":CHAN0:COUPling " + coupling)
        assert dso.query(":CHAN0:COUPling?") == coupling

    dso.check(":CHAN1:PROBe 10")
    assert dso.ask_int(":CHAN1:PROBe?") == 10
    dso.check(":CHAN1:PROBe 1")


def test_capture_and_data(dso):
    single(dso)
    dso.check(":DATA:FORMat RAW", ":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 0")
    pre = json.loads(dso.query(":DATA:PREamble?"))
    assert pre["mode"] == "DSO"
    assert pre["samples"] > 0
    data = dso.query_block(":DATA?")
    assert len(data) == pre["bytes"]

    # The text formats export the whole capture outside LOGIC mode.
    dso.check(":DATA:FORMat CSV", ":DATA:STOP 100")
    dso.expect_error(":DATA?", -221)
    dso.expect_error(":DATA:SIZE?", -221)
    dso.check(":DATA:STOP 0")
    csv = dso.query_block(":DATA?").decode()
    assert len(csv.splitlines()) >= pre["samples"]
    dso.expect_error(":DATA:FORMat VCD;:DATA?", -221)
    dso.check(":DATA:FORMat RAW")


def test_continuous_run(dso):
    dso.check(":RUN")
    dso.opc()       # a continuous run is complete once it started
    try:
        assert dso.query(":ACQuire:STATe?") in ("RUN", "WAIT")
    finally:
        dso.check(":STOP")
        dso.opc()
    assert dso.query(":ACQuire:STATe?") == "STOP"


def test_measurements(dso):
    single(dso)
    types = dso.ask_list(":MEASure:TYPEs?")
    assert "FREQ" in types and "VPP" in types

    freq = dso.ask_float(":MEASure:VALue? FREQ,CHAN0")
    assert freq > 0 and math.isfinite(freq)
    vpp = dso.ask_float(":MEASure:VALue? VPP,CHAN0")
    assert vpp > 0

    hist = json.loads(dso.query(":MEASure:HISTogram? CHAN0"))
    assert hist["samples"] > 0
    assert len(hist["value_bins"]) == 128
    assert hist["vmax_mv"] > hist["vmin_mv"]

    phase = dso.query(":MEASure:PHASe? CHAN0,CHAN1")
    assert phase

    # Measure1..Measure10 of the measurement bar.
    dso.check(":MEASure:SLOT1 FREQ,CHAN0")
    assert dso.query(":MEASure:SLOT1?") == "FREQ,CHAN0"
    dso.check(":MEASure:SLOT1:CLEar")
    assert dso.query(":MEASure:SLOT1?") == "NONE"
    dso.expect_error(":MEASure:SLOT0?", -114)


def test_math(dso):
    dso.check(":MATH:SOURce1 CHAN0", ":MATH:SOURce2 CHAN1", ":MATH:OPERation SUBtract")
    dso.check(":MATH:ENABle ON")
    try:
        assert dso.query(":MATH:ENABle?") == "1"
        assert dso.query(":MATH:OPERation?") == "SUB"
        single(dso)
    finally:
        dso.check(":MATH:ENABle OFF")


def test_fft(dso):
    dso.check(":FFT:SOURce CHAN0", ":FFT:WINDow HANN", ":FFT:ENABle ON")
    try:
        single(dso)
        pre = json.loads(dso.query(":FFT:PREamble?"))
        data = dso.query_block(":FFT:DATA?")
        assert len(data) % 8 == 0 and len(data) > 0
        bins = struct.unpack("<%dd" % (len(data) // 8), data)
        assert all(math.isfinite(b) for b in bins)
        assert pre
        for view in ("LIN", "DBV"):
            dso.check(":FFT:VIEW " + view)
            assert dso.query(":FFT:VIEW?") == view
    finally:
        dso.check(":FFT:ENABle OFF")


def test_lissajous(dso):
    dso.check(":LISSajous:XSOurce CHAN0", ":LISSajous:YSOurce CHAN1", ":LISSajous:ENABle ON")
    try:
        assert dso.query(":LISSajous:ENABle?") == "1"
        single(dso)
    finally:
        dso.check(":LISSajous:ENABle OFF")


def test_references(dso):
    single(dso)
    before = dso.ask_int(":REFerence:COUNt?")
    dso.check(":REFerence:SAVE CHAN0")
    assert dso.ask_int(":REFerence:COUNt?") == before + 1
    n = before + 1
    assert json.loads(dso.query(":REFerence%d:PREamble?" % n))
    assert len(dso.query_block(":REFerence%d:DATA?" % n)) > 0
    dso.check(":REFerence:CLEar")
    assert dso.ask_int(":REFerence:COUNt?") == 0


def test_dso_trigger_needs_hardware(dso):
    # The demo oscilloscope has no trigger settings.
    dso.expect_error(":TRIGger:SLOPe FALL", -221)


def test_analog(analog):
    count = analog.ask_int(":CHANnel:COUNt?")
    assert count >= 1
    analog.check(":CHAN0:MAP:DEFault OFF")
    analog.check(':CHAN0:MAP:UNIT "A"', ":CHAN0:MAP:MIN -2", ":CHAN0:MAP:MAX 2")
    assert analog.ask_list(":CHAN0:MAP:UNIT?") == ["A"]
    assert analog.ask_float(":CHAN0:MAP:MAX?") == pytest.approx(2)
    analog.check(":CHAN0:MAP:DEFault ON")
    assert analog.ask_list(":CHAN0:MAP:UNIT?") == ["V"]

    # The data recorder only runs continuously.
    analog.expect_error(":SINGle", -221)
    analog.check(":RUN")
    analog.opc()
    time.sleep(1)
    analog.check(":STOP")
    analog.opc()

    analog.check(":DATA:FORMat RAW", ":DATA:SOURce ALL", ":DATA:STARt 0", ":DATA:STOP 0")
    pre = json.loads(analog.query(":DATA:PREamble?"))
    assert pre["mode"] == "ANALOG"
    assert pre["samples"] > 0
    assert len(analog.query_block(":DATA?")) == pre["bytes"]


def test_mode_guards(analog):
    analog.expect_error(":FFT:ENABle ON", -221)
    analog.expect_error(':DECoder:ADD "1:i2c"', -221)
    analog.expect_error(":SYSTem:MODE " + quote("x"), -224)
