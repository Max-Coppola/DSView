"""Every query form, in every mode, idle and during a capture: DSView must
answer (or queue an error) and keep running."""

import pytest

from helpers import query_forms, record, single, use_mode


def sweep(c, dsview):
    # *IDN? after each query marks where its reply (if any) ends. Suffix 1
    # reaches a second cursor, reference, slot or channel.
    idn = c.query("*IDN?")
    for suffix in (0, 1):
        for q in query_forms(c, suffix):
            if q == "*IDN?":
                continue
            c.write(q)
            c.write("*IDN?")
            if c.read_reply() != idn:
                assert c.read_reply() == idn, q
            assert dsview.alive(), "DSView crashed on %s:\n%s" % (q, dsview.log_text())
    c.errors()


def capture(c, mode):
    if mode == "ANALOG":
        record(c)
    else:
        single(c)


@pytest.mark.parametrize("mode", ["LOGIC", "DSO", "ANALOG"])
def test_every_query(dsview, scpi, mode):
    use_mode(scpi, mode)
    sweep(scpi, dsview)

    # Again with a capture, two cursors, and what the mode can add: a
    # decoder in LOGIC mode, a reference trace in DSO mode.
    capture(scpi, mode)
    scpi.check(":CURSor:ADD 10", ":CURSor:ADD 20")
    if mode == "LOGIC":
        scpi.check(':DECoder:ADD "1:i2c"')
    if mode == "DSO":
        scpi.check(":REFerence:SAVE CHAN0")
    try:
        sweep(scpi, dsview)
    finally:
        scpi.check(":CURSor:CLEar")
        if mode == "LOGIC":
            scpi.check(":DECoder:CLEar")
        if mode == "DSO":
            scpi.check(":REFerence:CLEar")


def test_every_query_while_running(dsview, scpi):
    use_mode(scpi, "DSO")
    scpi.check(":RUN")
    try:
        sweep(scpi, dsview)
    finally:
        scpi.check(":STOP")
        scpi.opc()
