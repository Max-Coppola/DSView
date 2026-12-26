"""The SCPI parser, IEEE 488.2 common commands and status reporting."""

import pytest

from scpi_client import ScpiClient, quote

CMD_ERROR_BIT = 0x20
EXE_ERROR_BIT = 0x10
EAV_BIT = 0x04


def test_idn(scpi):
    fields = scpi.query("*IDN?").split(",")
    assert len(fields) == 4
    assert fields[0] == "DreamSourceLab"
    assert fields[3].startswith("DSView ")


def test_version_and_self_test(scpi):
    assert scpi.query(":SYSTem:VERSion?") == "1999.0"
    assert scpi.query("*TST?") == "0"


def test_short_long_and_case(logic):
    rate = logic.query(":ACQuire:SRATe?")
    assert logic.query(":ACQ:SRAT?") == rate
    assert logic.query(":acquire:srate?") == rate
    assert logic.query("ACQ:SRAT?") == rate


def test_partial_keyword_is_undefined(scpi):
    errors = scpi.expect_error(":ACQU:SRAT?", -113)
    assert len(errors) == 1


def test_compound_message_and_relative_headers(logic):
    rate = logic.query(":ACQ:SRAT?")
    points = logic.query(":ACQ:POIN?")
    assert logic.query(":ACQ:SRAT?;POIN?") == rate + ";" + points
    assert logic.query("*CLS;:ACQ:SRAT?;:SYST:ERR?;*OPC?") == rate + ';0,"No error";1'


def test_crlf_terminator(scpi):
    scpi.sock.sendall(b"*OPC?\r\n")
    assert scpi.read_reply() == "1"


def test_numeric_forms(logic):
    logic.check(":ACQ:SRAT 10MHZ")
    assert logic.ask_int(":ACQ:SRAT?") == 10000000
    logic.check(":ACQ:SRAT #H17D7840")
    assert logic.ask_int(":ACQ:SRAT?") == 25000000
    logic.check(":ACQ:SRAT 1E7")
    assert logic.ask_int(":ACQ:SRAT?") == 10000000

    # SCPI: M is milli; mega is MA (or MHZ). 10 mHz is below every rate.
    errors = logic.expect_error(":ACQ:SRAT 10M", -222)
    assert "0.01" in errors[0][1]


def test_parameter_count(logic):
    logic.expect_error(":ACQ:SRAT", -109)
    logic.expect_error(":ACQ:SRAT 1E7,2", -108)
    logic.expect_error("*IDN? 5", -108)
    logic.expect_error("*OPC? 5", -108)


def test_strings(logic):
    old = logic.query(":CHAN0:LAB?")
    try:
        logic.check(":CHAN0:LAB 'it''s'")
        assert logic.query(":CHAN0:LAB?") == quote("it's")
        logic.check(':CHAN0:LAB "a""b"')
        assert logic.query(":CHAN0:LAB?") == '"a""b"'
    finally:
        logic.check(":CHAN0:LAB " + old)


def test_error_queue(scpi):
    assert scpi.query(":SYST:ERR?") == '0,"No error"'
    scpi.write(":FOO")
    scpi.write(":BAR?")
    assert scpi.ask_int(":SYST:ERR:COUN?") == 2
    code, text = scpi.query(":SYST:ERR?").split(",", 1)
    assert code == "-113" and "FOO" in text
    assert scpi.query(":SYST:ERR:NEXT?").startswith("-113,")
    assert scpi.ask_int(":SYST:ERR:COUN?") == 0


def test_error_queue_overflow(scpi):
    for _ in range(40):
        scpi.write(":FOO")
    assert scpi.ask_int(":SYST:ERR:COUN?") == 32
    errors = scpi.errors()
    assert len(errors) == 32
    assert errors[-1][0] == -350
    assert all(code == -113 for code, _ in errors[:-1])


def test_error_queue_is_per_connection(dsview, scpi):
    other = ScpiClient.tcp(dsview.port)
    try:
        other.write(":FOO")
        assert other.ask_int(":SYST:ERR:COUN?") == 1
        assert scpi.ask_int(":SYST:ERR:COUN?") == 0
        other.errors()
    finally:
        other.close()


def test_status_registers(scpi):
    scpi.query("*ESR?")     # clears the power-on bit
    assert scpi.ask_int("*ESR?") == 0

    scpi.write(":FOO")
    assert scpi.ask_int("*STB?") & EAV_BIT
    assert scpi.ask_int("*ESR?") & CMD_ERROR_BIT
    assert scpi.ask_int("*ESR?") == 0       # read clears it

    scpi.write(":SYST:MODE NONSENSE")
    esr = scpi.ask_int("*ESR?")
    assert esr & (CMD_ERROR_BIT | EXE_ERROR_BIT)

    scpi.write("*CLS")
    assert scpi.ask_int(":SYST:ERR:COUN?") == 0
    assert not scpi.ask_int("*STB?") & EAV_BIT

    scpi.check("*ESE 60")
    assert scpi.ask_int("*ESE?") == 60
    scpi.check("*ESE 0", "*SRE 0")
    scpi.expect_error("*ESE 256", -222)


def test_opc(scpi):
    scpi.query("*ESR?")
    scpi.check("*OPC")
    assert scpi.ask_int("*ESR?") & 0x01
    scpi.opc()
    scpi.check("*WAI")


def test_help_headers(scpi):
    text = scpi.query_block(":SYSTem:HELP:HEADers?").decode()
    lines = text.splitlines()
    assert "*IDN?" in lines
    assert any(l.startswith(":ACQuire:SRATe ") for l in lines)
    assert ":DATA[:DATA]?" in lines
    assert len(lines) == len(set(lines)), "a header is listed twice"


def test_garbage_does_not_hang(scpi):
    scpi.sock.sendall(b"\x01\x02\xff;;;::\n")
    assert scpi.errors()
    # A newline ends a message even inside an unterminated string.
    scpi.sock.sendall(b'"unterminated\n')
    assert scpi.errors()
    scpi.sock.sendall(b"#5123\n")
    assert scpi.errors()
    scpi.opc()


@pytest.mark.parametrize("message", [b":SYSTem:SETup #2-9\n", b":SYSTem:SETup #9\n", b":SYSTem:SETup #2x1\n"])
def test_bad_block_header(scpi, message):
    # A malformed length is an error, not a wait for more input.
    scpi.sock.sendall(message)
    assert -160 in [code for code, _ in scpi.errors()]


def test_units_before_an_error_run(logic):
    # A syntax error drops only the rest of the message.
    logic.write('*IDN?;:CHAN0:LAB "a" "b"')
    assert logic.read_reply().startswith("DreamSourceLab")
    assert [code for code, _ in logic.errors()] == [-102]


def test_oversized_message(logic):
    # The rest of a message over the 16 MB limit is skipped, not run.
    label = logic.query(":CHAN0:LAB?")
    data = b":CHAN0:LAB 'x'\n" * 100 + b"x" * (20 << 20)
    logic.sock.sendall(b":SYSTem:SETup #8%08d" % len(data) + data + b"\n")
    assert [code for code, _ in logic.errors()] == [-223]
    assert logic.query(":CHAN0:LAB?") == label


def test_channel_number_overflow(logic):
    # 2^32 must not wrap around to channel 0.
    logic.expect_error(":CHAN4294967296:LAB?", -113)
    logic.expect_error(":DATA:SOURce CHAN4294967296", -224)


@pytest.mark.parametrize("command", ["*RST?", "*IDN", ":SYSTem:VERSion"])
def test_wrong_form(scpi, command):
    scpi.expect_error(command, -113)
