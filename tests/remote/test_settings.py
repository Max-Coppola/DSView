"""Settings coverage: every setting of the device, the channels, the
trigger and the application has a remote command."""

import json
import re

import pytest

from helpers import use_mode
from scpi_client import quote, split_values, unquote

# Profile (.dsc) keys and the command that sets each. A key missing here
# fails test_profile_parity: a new setting needs a remote command (or an
# entry saying why it has none).
PROFILE_KEYS = {
    "Device": "identifies the profile's device (:SYSTem:DEVice)",
    "DeviceMode": ":SYSTem:MODE",
    "Language": "written for information (:SYSTem:LANGuage)",
    "Title": "written for information",
    "Version": "profile format",
    "Sample count": ":ACQuire:POINts",
    "Sample rate": ":ACQuire:SRATe",
    "channel": "see CHANNEL_KEYS",
    "decoder": "see DECODER_KEYS",
    "trigger": "see TRIGGER_KEYS",
    "measure": ":MEASure:SLOT<n>",
    "search": ":SEARch:QUERy",
}

CHANNEL_KEYS = {
    "index": "the channel number",
    "type": "the channel type",
    "name": ":CHANnel<n>:LABel",
    "colour": ":CHANnel<n>:COLor",
    "enabled": ":CHANnel<n>:ENABle",
    "view_index": ":CHANnel<n>:ORDer",
    "strigger": ":TRIGger:CHANnel<n>",
    "coupling": ":CHANnel<n>:COUPling",
    "vdiv": ":CHANnel<n>:SCALe",
    "vfactor": ":CHANnel<n>:PROBe",
    "zeroPos": ":CHANnel<n>:ZERO",
    "trigValue": ":CHANnel<n>:TRIGger:LEVel",
    "mapDefault": ":CHANnel<n>:MAP:DEFault",
    "mapUnit": ":CHANnel<n>:MAP:UNIT",
    "mapMin": ":CHANnel<n>:MAP:MIN",
    "mapMax": ":CHANnel<n>:MAP:MAX",
}

TRIGGER_KEYS = {
    "advTriggerMode": ":TRIGger:TYPE",
    "triggerTab": ":TRIGger:TYPE",
    "triggerPos": ":TRIGger:POSition",
    "triggerStages": ":TRIGger:ADVanced:STAGes",
    "stageTriggerValue#": ":TRIGger:ADVanced:STAGe<n>:VALue0|1",
    "stageTriggerInv#": ":TRIGger:ADVanced:STAGe<n>:INVert0|1",
    "stageTriggerLogic#": ":TRIGger:ADVanced:STAGe<n>:LOGic",
    "stageTriggerContiguous#": ":TRIGger:ADVanced:STAGe<n>:CONTiguous",
    "stageTriggerCount#": ":TRIGger:ADVanced:STAGe<n>:COUNt",
    "serialTriggerStart": ":TRIGger:SERial:STARt",
    "serialTriggerStop": ":TRIGger:SERial:STOP",
    "serialTriggerClock": ":TRIGger:SERial:CLOCk",
    "serialTriggerData": ":TRIGger:SERial:DATA:VALue",
    "serialTriggerChannel": ":TRIGger:SERial:DATA:CHANnel",
    "serialTriggerBits": ":TRIGger:SERial:DATA:BITS",
}

DECODER_KEYS = {
    "id": ":DECoder:ADD",
    "version": "profile format",
    "label": ":DECoder<n>:LABel",
    "colour": ":DECoder<n>:COLor",
    "channel": ":DECoder<n>:CHANnel",
    "options": ":DECoder<n>:OPTion",
    "show": ":DECoder<n>:SHOW, :DECoder<n>:ROW<n>:SHOW",
    "stacked decoders": ":DECoder<n>:LAYer<n>:...",
    "view_index": ":DECoder<n>:ORDer",
}

def profile(c):
    return json.loads(c.query_block(":SYSTem:SETup?"))


def headers(c):
    return c.query_block(":SYSTem:HELP:HEADers?").decode().splitlines()


def command_exists(lines, spec):
    """spec names one or more commands, e.g. ":CHANnel<n>:LABel" or
    ":TRIGger:ADVanced:STAGe<n>:VALue0|1"."""
    if not spec.startswith(":"):
        return True
    # Each form with its optional keywords left out, and with them in.
    forms = set()
    for l in lines:
        head = l.split()[0].rstrip("?")
        forms.add(re.sub(r"\[[^\]]*\]", "", head))
        forms.add(head.replace("[", "").replace("]", ""))
    for part in re.split(r",\s*", spec):
        head = part.split()[0].split("|")[0].replace("...", "")
        if not any(f.startswith(head) for f in forms):
            return False
    return True


@pytest.mark.parametrize("mode", ["LOGIC", "DSO", "ANALOG"])
def test_device_keys_mapped(scpi, mode):
    use_mode(scpi, mode)
    # Each line is <key>,<command>,"<display name>".
    lines = scpi.query_block(":DEVice:KEYS?").decode().splitlines()
    assert lines
    unmapped = [l for l in lines if split_values(l)[1] == "UNMAPPED"]
    assert unmapped == []


@pytest.mark.parametrize("mode", ["LOGIC", "DSO", "ANALOG"])
def test_profile_parity(scpi, mode):
    use_mode(scpi, mode)
    if mode == "LOGIC":
        scpi.check(':DECoder:ADD "1:uart"')
    try:
        p = profile(scpi)
    finally:
        if mode == "LOGIC":
            scpi.check(":DECoder%d:DELete" % (scpi.ask_int(":DECoder:COUNt?") - 1))

    lines = headers(scpi)

    # Device keys appear at the top level of a profile under their display
    # name ("Operation Mode"); :DEVice:KEYS? names the command for each.
    device_names = set()
    for line in scpi.query_block(":DEVice:KEYS?").decode().splitlines():
        fields = split_values(line)
        assert fields[1] != "UNMAPPED", line
        device_names.add(unquote(fields[2]))

    unknown = [k for k in p if k not in PROFILE_KEYS and k not in device_names]
    assert unknown == []

    for ch in p.get("channel", []):
        assert set(ch) <= set(CHANNEL_KEYS), set(ch) - set(CHANNEL_KEYS)
    for key in p.get("trigger", {}):
        assert re.sub(r"\d+$", "#", key) in TRIGGER_KEYS, key
    for dec in p.get("decoder", []):
        assert set(dec) <= set(DECODER_KEYS), set(dec) - set(DECODER_KEYS)

    for table in (PROFILE_KEYS, CHANNEL_KEYS, TRIGGER_KEYS, DECODER_KEYS):
        for spec in table.values():
            assert command_exists(lines, spec), spec


def test_device_options_round_trip(logic):
    # Values go back as listed: strings quoted, numbers not.
    for mnemonic in logic.ask_list(":DEVice:OPTion:LIST?"):
        values = split_values(logic.query(":DEVice:OPTion:VALues? %s" % mnemonic))
        old = logic.query(":DEVice:OPTion? %s" % mnemonic)
        for v in values[:4]:
            logic.check(":DEVice:OPTion %s,%s" % (mnemonic, v))
            logic.opc()     # a demo pattern change may load data
            assert logic.query(":DEVice:OPTion? %s" % mnemonic) == v
        # Setting the value it already has is accepted.
        logic.check(":DEVice:OPTion %s,%s" % (mnemonic, values[0]), ":DEVice:OPTion %s,%s" % (mnemonic, values[0]))
        logic.opc()
        logic.check(":DEVice:OPTion %s,%s" % (mnemonic, old))
        logic.opc()
    logic.check(':DEVice:OPTion PATTERN,"random"')
    logic.opc()
    logic.expect_error(':DEVice:OPTion PATTERN,"no such pattern"', -224)


def test_channels(logic):
    count = logic.ask_int(":CHANnel:COUNt?")
    names = logic.ask_list(":CHANnel:LIST?")
    assert len(names) == count

    logic.check(":CHAN3:ENABle OFF")
    assert logic.query(":CHAN3:ENABle?") == "0"
    logic.check(":CHAN3:ENABle ON")
    assert logic.query(":CHAN3:ENABle?") == "1"

    old_color = logic.query(":CHAN3:COLor?")
    logic.check(':CHAN3:COLor "#12ab34"')
    assert logic.query(":CHAN3:COLor?").lower() == '"#12ab34"'
    logic.check(":CHAN3:COLor " + old_color)

    position = logic.ask_int(":CHAN3:ORDer?")
    logic.check(":CHAN3:ORDer 0")
    assert logic.ask_int(":CHAN3:ORDer?") == 0
    logic.check(":CHAN3:ORDer %d" % position)
    assert logic.ask_int(":CHAN3:ORDer?") == position

    logic.expect_error(":CHAN%d:LABel?" % count, -114)
    logic.expect_error(":CHAN3:SCALe?", -221)      # DSO and ANALOG only


def test_logic_trigger(logic):
    logic.check(":TRIGger:TYPE SIMPle")
    logic.check(":TRIGger:CHAN0 RISE", ":TRIGger:CHAN1 HIGH")
    assert logic.query(":TRIGger:CHAN0?") == "RISE"
    assert logic.query(":TRIGger:CHAN1?") == "HIGH"
    logic.check(":TRIGger:CHANnel:CLEar")
    assert logic.query(":TRIGger:CHAN0?") == "X"

    maximum = logic.ask_int(":TRIGger:POSition:MAX?")
    logic.check(":TRIGger:POSition 10")
    assert logic.ask_int(":TRIGger:POSition?") == 10
    logic.expect_error(":TRIGger:POSition %d" % (maximum + 1), -222)
    logic.check(":TRIGger:POSition 1")

    # The demo device has no advanced trigger hardware.
    logic.expect_error(":TRIGger:TYPE ADVanced", -221)
    assert logic.query(":TRIGger:TYPE?") == "SIMP"


def test_application_options(scpi):
    names = scpi.ask_list(":SYSTem:OPTion:LIST?")
    assert "fontSize" in names and "dsoPersistenceMs" in names
    before = {name: scpi.query(":SYSTem:OPTion? %s" % quote(name)) for name in names}

    for name in names:
        if name.startswith("remote") or name == "logLevel":
            continue
        info = scpi.query(":SYSTem:OPTion:INFO? %s" % quote(name)).split(",")
        old = scpi.query(":SYSTem:OPTion? %s" % quote(name))
        kind = info[0]
        if kind == "BOOL":
            new = "0" if old == "1" else "1"
        elif kind in ("INT", "FLOAT"):
            new = info[2] if float(old) != float(info[2]) else info[1]
        elif kind == "CHOICE":
            new = [c for c in info[1:] if c != old][0]
        elif kind == "COLOR":
            colors = ["#80123456", "#80654321"] if info[1:] == ["ALPHA"] else ["#123456", "#654321"]
            new = [quote(c) for c in colors if quote(c) != old][0]
        else:
            new = quote("x")
        scpi.check(":SYSTem:OPTion %s,%s" % (quote(name), new))
        got = scpi.query(":SYSTem:OPTion? %s" % quote(name))
        if kind == "FLOAT":
            assert float(got) == pytest.approx(float(new))
        else:
            assert got == new, name
        scpi.check(":SYSTem:OPTion %s,%s" % (quote(name), old))
        assert scpi.query(":SYSTem:OPTion? %s" % quote(name)) == old

    scpi.expect_error(':SYSTem:OPTion "noSuchOption",1', -224)
    scpi.expect_error(':SYSTem:OPTion "dsoPersistenceMs",10001', -222)
    scpi.expect_error(':SYSTem:OPTion "toolbarIconSize",8', -222)
    scpi.expect_error(':SYSTem:OPTion "logicHighColor","x"', -224)
    # A colour without an alpha channel ignores one given.
    scpi.check(':SYSTem:OPTion "logicHighColor","#80123456"')
    assert scpi.query(':SYSTem:OPTion? "logicHighColor"') == '"#123456"'
    # The decoder font width minimum and maximum push each other, as in the
    # dialog, so one pass may not restore both.
    for _ in range(2):
        for name, value in before.items():
            scpi.check(":SYSTem:OPTion %s,%s" % (quote(name), value))
    after = {name: scpi.query(":SYSTem:OPTion? %s" % quote(name)) for name in names}
    assert after == before


def test_help_lists_every_command_once(scpi):
    lines = headers(scpi)
    bare = [re.sub(r"\s.*$", "", l) for l in lines]
    assert len(bare) == len(set(bare))
    # Every listed form uses the documented pattern syntax.
    for l in bare:
        assert re.fullmatch(r"(\*[A-Z]+\??|(:[A-Za-z]+[0-9]*(<n>)?|\[:[A-Za-z]+(<n>)?\])+\??)", l), l


def test_split_values():
    assert split_values('"a,b",c') == ['"a,b"', "c"]
