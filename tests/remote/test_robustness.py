"""Every query form, in every mode, idle and during a capture: DSView must
answer (or queue an error) and keep running."""

import re
import time

import pytest

from conftest import use_mode


def query_forms(c):
    forms = []
    for line in c.query_block(":SYSTem:HELP:HEADers?").decode().splitlines():
        header = line.split()[0]
        if not header.endswith("?"):
            continue
        header = re.sub(r"\[[^\]]*\]", "", header).replace("<n>", "0")
        forms.append(header)
    return forms


def sweep(c, dsview):
    # *IDN? after each query marks where its reply (if any) ends.
    idn = c.query("*IDN?")
    for q in query_forms(c):
        if q == "*IDN?":
            continue
        c.write(q)
        c.write("*IDN?")
        reply = c.read_reply()
        if reply != idn:
            assert c.read_reply() == idn, q
        assert dsview.alive(), "DSView crashed on %s:\n%s" % (q, dsview.log_text())
    c.errors()


@pytest.mark.parametrize("mode", ["LOGIC", "DSO", "ANALOG"])
def test_every_query(dsview, scpi, mode):
    use_mode(scpi, mode)
    sweep(scpi, dsview)
    if mode == "ANALOG":
        scpi.check(":RUN")
        scpi.opc()
        time.sleep(1)
        scpi.check(":STOP")
    else:
        scpi.check(":SINGle")
    scpi.opc()
    sweep(scpi, dsview)


def test_every_query_while_running(dsview, scpi):
    use_mode(scpi, "DSO")
    scpi.check(":RUN")
    try:
        sweep(scpi, dsview)
    finally:
        scpi.check(":STOP")
        scpi.opc()
