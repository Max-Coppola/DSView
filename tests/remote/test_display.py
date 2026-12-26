"""Display settings, application options and screenshots."""

import os

import pytest

from helpers import single
from scpi_client import quote


def test_theme(scpi):
    old = scpi.query(":DISPlay:THEMe?")
    try:
        for theme in ("LIGHT", "LATT", "FRAP", "DARK"):
            scpi.check(":DISPlay:THEMe " + theme)
            assert scpi.query(":DISPlay:THEMe?") == theme
        scpi.expect_error(":DISPlay:THEMe PINK", -224)
    finally:
        scpi.check(":DISPlay:THEMe " + old)


def test_language(scpi):
    try:
        for lang in ("DE", "CN", "EN"):
            scpi.check(":SYSTem:LANGuage " + lang)
            assert scpi.query(":SYSTem:LANGuage?") == lang
    finally:
        scpi.check(":SYSTem:LANGuage EN")


def test_docks(logic):
    for dock in ("TRIGger", "PROTocol", "MEASure", "SEARch"):
        old = logic.query(":DISPlay:DOCK:%s?" % dock)
        logic.check(":DISPlay:DOCK:%s ON" % dock)
        assert logic.query(":DISPlay:DOCK:%s?" % dock) == "1"
        logic.check(":DISPlay:DOCK:%s OFF" % dock)
        assert logic.query(":DISPlay:DOCK:%s?" % dock) == "0"
        logic.check(":DISPlay:DOCK:%s %s" % (dock, old))


def test_docks_per_mode(dso):
    dso.expect_error(":DISPlay:DOCK:PROTocol ON", -221)
    assert dso.query(":DISPlay:DOCK:PROTocol?") == "0"
    dso.check(":DISPlay:DOCK:PROTocol OFF")


def test_dso_split(dso):
    old = dso.query(":DISPlay:DSO:SPLit?")
    dso.check(":DISPlay:DSO:SPLit ON")
    assert dso.query(":DISPlay:DSO:SPLit?") == "1"
    assert dso.query(':SYSTem:OPTion? "dsoSplitChannels"') == "1"
    dso.check(":DISPlay:DSO:SPLit " + old)


def test_trace_height(logic):
    logic.check(":DISPlay:TRACe:HEIGht 2.5")
    assert logic.ask_float(":DISPlay:TRACe:HEIGht?") == pytest.approx(2.5)
    logic.check(":DISPlay:TRACe:HEIGht 1")
    logic.expect_error(":DISPlay:TRACe:HEIGht 100", -222)


def test_view_zoom_and_scroll(logic):
    single(logic)
    assert logic.ask_int(":DISPlay:VIEW:WIDTh?") > 0

    logic.check(":DISPlay:VIEW:FIT")
    lo, hi = [float(v) for v in logic.query(":DISPlay:VIEW:SCALe:RANGe?").split(",")]
    assert logic.ask_float(":DISPlay:VIEW:SCALe?") == pytest.approx(hi)
    assert logic.ask_float(":DISPlay:VIEW:OFFSet?") == 0

    scale = max(lo, hi / 100)
    logic.check(":DISPlay:VIEW:SCALe %r" % scale)
    assert logic.ask_float(":DISPlay:VIEW:SCALe?") == pytest.approx(scale)
    logic.check(":DISPlay:VIEW:OFFSet 0.001")
    assert logic.ask_float(":DISPlay:VIEW:OFFSet?") == pytest.approx(0.001, rel=0.01)
    logic.expect_error(":DISPlay:VIEW:SCALe -1", -222)
    logic.check(":DISPlay:VIEW:FIT")


def test_screenshot(dsview, scpi):
    png = scpi.query_block(":HCOPy:DATA?")
    assert png.startswith(b"\x89PNG\r\n\x1a\n")
    jpeg = scpi.query_block(":HCOPy:DATA? JPEG")
    assert jpeg.startswith(b"\xff\xd8")

    scpi.check(":MMEMory:CDIRectory " + quote(dsview.files))
    scpi.check(':MMEMory:STORe:IMAGe "shot"')
    with open(os.path.join(dsview.files, "shot.png"), "rb") as f:
        assert f.read(8) == b"\x89PNG\r\n\x1a\n"
    scpi.check(':MMEMory:STORe:IMAGe "shot.jpg"')
    assert os.path.getsize(os.path.join(dsview.files, "shot.jpg")) > 0
    scpi.expect_error(':MMEMory:STORe:IMAGe "shot.xyz"', -224)


def test_remote_options_keep_connection(dsview, scpi):
    # Restarting the servers with new options keeps open connections.
    scpi.check(':SYSTem:OPTion "remoteMaxBlockMB",32')
    scpi.opc()
    assert scpi.query(':SYSTem:OPTion? "remoteMaxBlockMB"') == "32"
    scpi.check(':SYSTem:OPTion "remoteMaxBlockMB",64')
    scpi.opc()
    assert scpi.query("*IDN?").startswith("DreamSourceLab")


def test_no_dialog(scpi):
    # With no dialog open there is nothing to report or close. Started with
    # --remote, DSView skips its start-up hints.
    assert scpi.query(":SYSTem:DIALog?") == '"",""'
    scpi.check(":SYSTem:DIALog:CLOSe")
