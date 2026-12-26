"""Protocol decoders: the protocol dock and the decoder options dialog."""

import os

import pytest

from helpers import long_capture, short_capture
from scpi_client import quote


@pytest.fixture
def proto(logic):
    # The demo's protocol pattern carries I2C on channels 0 (SDA) and 1 (SCL).
    # Choosing it loads the pattern's data and decoders, as in the GUI.
    logic.check(':DEVice:OPTion PATTERN,"protocol"')
    logic.opc()
    logic.check(":DECoder:CLEar")
    yield logic
    logic.check(":DECoder:CLEar", ':DEVice:OPTion PATTERN,"random"')
    logic.opc()


def test_catalog(proto):
    catalog = proto.ask_list(":DECoder:CATalog?")
    assert "1:i2c" in catalog and "1:uart" in catalog
    proto.expect_error(':DECoder:ADD "no_such_decoder"', -224)
    assert proto.ask_int(":DECoder:COUNt?") == 0


def test_i2c(dsview, proto):
    proto.check(':DECoder:ADD "1:i2c"')
    assert proto.ask_int(":DECoder:COUNt?") == 1
    assert proto.ask_list(":DECoder:LIST?") == ["1:i2c"]
    assert proto.ask_list(":DECoder0:ID?") == ["1:i2c"]
    assert sorted(proto.ask_list(":DECoder0:CHANnel:LIST?")) == ["scl", "sda"]

    proto.check(':DECoder0:CHANnel "sda",0', ':DECoder0:CHANnel "scl",1')
    assert proto.ask_int(':DECoder0:CHANnel? "scl"') == 1
    assert proto.ask_int(':DECoder0:CHANnel? "sda"') == 0
    proto.expect_error(':DECoder0:CHANnel "nope",1', -224)

    assert "address_format" in proto.ask_list(":DECoder0:OPTion:LIST?")
    values = proto.ask_list(':DECoder0:OPTion:VALues? "address_format"')
    assert "unshifted" in values
    proto.check(':DECoder0:OPTion "address_format","unshifted"')
    assert proto.ask_list(':DECoder0:OPTion? "address_format"') == ["unshifted"]

    proto.check(":SINGle")
    proto.opc()
    proto.check(":DECoder0:APPLy")
    proto.opc()

    csv = proto.query_block(":DECoder0:DATA?").decode()
    header, *rows = [l for l in csv.splitlines() if l.strip()]
    assert "Time" in header, csv[:500]
    assert len(rows) > 2, csv[:500]
    assert any("Address" in r or "Start" in r for r in rows), csv[:500]

    # STATus? is state, progress %, annotation count.
    state, progress, count = proto.query(":DECoder0:STATus?").split(",")
    assert int(count) > 0

    # Applying unchanged settings decodes again, to the same result.
    proto.check(":DECoder0:APPLy")
    proto.opc()
    assert proto.query(":DECoder0:STATus?").split(",")[2] == count

    proto.check(":MMEMory:CDIRectory " + quote(dsview.files))
    proto.check(':MMEMory:STORe:DECoder0 "i2c.csv"')
    proto.opc()
    assert os.path.getsize(os.path.join(dsview.files, "i2c.csv")) > 0

    # Display settings of the trace.
    proto.check(':DECoder0:LABel "bus"', ':DECoder0:COLor "#ff0000"', ":DECoder0:FORMat HEX")
    assert proto.ask_list(":DECoder0:LABel?") == ["bus"]
    assert proto.query(":DECoder0:FORMat?") == "HEX"
    rows = proto.ask_list(":DECoder0:ROW:LIST?")
    assert rows
    proto.check(":DECoder0:ROW0:SHOW OFF")
    assert proto.query(":DECoder0:ROW0:SHOW?") == "0"
    proto.check(":DECoder0:ROW0:SHOW ON")

    # Decoders and channels share one order in the view: moving CH0 in
    # front of the decoder moves the decoder down.
    proto.check(":DECoder0:ORDer 0")
    assert proto.ask_int(":DECoder0:ORDer?") == 0
    assert proto.ask_int(":CHAN0:ORDer?") == 1
    proto.check(":CHAN0:ORDer 0")
    assert proto.ask_int(":DECoder0:ORDer?") == 1

    proto.check(":DECoder0:DELete")
    assert proto.ask_int(":DECoder:COUNt?") == 0
    proto.expect_error(":DECoder0:ID?", -114)


def test_stacked(proto):
    proto.check(':DECoder:ADD "eeprom24xx"')
    assert proto.ask_int(":DECoder0:LAYer:COUNt?") == 2
    assert proto.ask_list(":DECoder0:LAYer0:ID?") == ["1:i2c"]
    assert proto.ask_list(":DECoder0:LAYer1:ID?") == ["eeprom24xx"]
    assert "chip" in proto.ask_list(":DECoder0:LAYer1:OPTion:LIST?")


def test_decoders_refused_while_running(proto):
    proto.check(':DEVice:OPTion PATTERN,"random"')
    proto.opc()
    long_capture(proto)
    try:
        proto.check(":RUN")
        assert proto.query(":ACQuire:STATe?") in ("RUN", "WAIT")
        proto.expect_error(':DECoder:ADD "1:i2c"', -221)
    finally:
        proto.check(":STOP")
        proto.opc()
        short_capture(proto)
