"""Steps the tests share: getting the demo device into a mode, capture
settings, and checks on replies."""

import json
import re
import time

# How SCPI sends "not a number": 9.91E+37.
SCPI_NAN = 9.91e37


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
    """LOGIC: 10 MHz, about 128 k samples."""
    c.check(":ACQuire:SRATe 10MHZ")
    return set_points(c, 131072)


def long_capture(c):
    """LOGIC: settings for a capture that runs for about 10 s."""
    rates = [int(r) for r in c.ask_list(":ACQuire:SRATe:LIST?")]
    c.check(":ACQuire:SRATe %d" % min(rates))
    times = [float(t) for t in c.ask_list(":ACQuire:TIME:LIST?")]
    c.check(":ACQuire:TIME %r" % min(times, key=lambda t: abs(t - 10)))


def single(c):
    """One capture, waited for; returns its sample count."""
    c.check(":SINGle")
    c.opc()
    assert c.query(":ACQuire:STATe?") == "STOP"
    points = c.ask_int(":ACQuire:POINts:ACTual?")
    assert points > 0
    return points


def record(c):
    """ANALOG mode has no single capture: run until there is data, stop."""
    c.check(":RUN")
    c.opc()
    wait_until(lambda: c.ask_int(":ACQuire:POINts:ACTual?") > 0, "no data recorded")
    c.check(":STOP")
    c.opc()


def wait_until(condition, message, timeout=20):
    deadline = time.time() + timeout
    while not condition():
        if time.time() > deadline:
            raise AssertionError(message)
        time.sleep(0.1)


def measured(value):
    """A measurement that is a number, not SCPI's NaN."""
    assert abs(value) < SCPI_NAN * 0.99, "not measurable"
    return value


def header_forms(c):
    """The command forms :SYSTem:HELP:HEADers? lists, without parameters."""
    lines = c.query_block(":SYSTem:HELP:HEADers?").decode().splitlines()
    return [line.split()[0] for line in lines]


def query_forms(c, suffix):
    """Every query form as a command, optional keywords left out and every
    <n> replaced by suffix."""
    return [re.sub(r"\[[^\]]*\]", "", form).replace("<n>", str(suffix))
            for form in header_forms(c) if form.endswith("?")]
