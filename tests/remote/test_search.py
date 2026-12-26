"""The search: the per-channel form, the whole search as JSON, and the next
and previous match, checked against the captured data."""

import json

from helpers import single
from scpi_client import quote, unquote


def search_query(c):
    return json.loads(unquote(c.query(":SEARch:QUERy?")))


def set_search(c, query):
    c.check(":SEARch:QUERy " + quote(json.dumps(query)))


def channel_bits(c, channel, points):
    c.check(":DATA:FORMat RAW", ":DATA:SOURce CHAN%d" % channel, ":DATA:STARt 0", ":DATA:STOP 0")
    plane = c.query_block(":DATA?")
    return [(plane[k // 8] >> (k % 8)) & 1 for k in range(points)]


def test_channel_values(logic):
    single(logic)
    logic.check(":SEARch:CLEar")
    assert search_query(logic)["patterns"] == []
    assert logic.query(":SEARch:CHANnel0?") == "X"
    logic.expect_error(":SEARch:NEXT?", -221)

    logic.check(":SEARch:CHANnel2 HIGH", ":SEARch:CHANnel0 RISE")
    assert logic.query(":SEARch:CHANnel0?") == "RISE"
    assert logic.query(":SEARch:CHANnel1?") == "X"
    assert logic.query(":SEARch:CHANnel2?") == "HIGH"
    # Channels in order, as the dialog lists them.
    assert search_query(logic)["patterns"] == [[{"channel": 0, "value": "R"},
                                                {"channel": 2, "value": "1"}]]

    logic.check(":SEARch:CHANnel2 X")
    assert search_query(logic)["patterns"] == [[{"channel": 0, "value": "R"}]]
    logic.check(":SEARch:CHANnel0 X")
    assert search_query(logic)["patterns"] == []


def test_next_and_previous(logic):
    logic.check(":SEARch:CLEar", ":SEARch:CHANnel0 RISE", ":SEARch:CHANnel2 HIGH")
    points = single(logic)
    ch0 = channel_bits(logic, 0, points)
    ch2 = channel_bits(logic, 2, points)
    matches = [k for k in range(1, points) if ch0[k] and not ch0[k - 1] and ch2[k]]
    assert len(matches) > 2

    first = logic.ask_int(":SEARch:NEXT?")
    assert first in matches
    second = logic.ask_int(":SEARch:NEXT?")
    assert second == matches[matches.index(first) + 1]
    assert logic.ask_int(":SEARch:PREVious?") == first


def test_whole_search(logic):
    points = single(logic)
    ch0 = channel_bits(logic, 0, points)

    # High for at least 1 us: 10 samples at 10 MHz.
    query = {"find": "state", "patterns": [[{"channel": 0, "value": "1"}]],
             "min_duration": "1us", "conditions": []}
    set_search(logic, query)
    assert search_query(logic) == query
    # The per-channel form shows the first pattern.
    assert logic.query(":SEARch:CHANnel0?") == "HIGH"

    # A stretch that already holds at the capture start counts, as it is at
    # least that long.
    start = logic.ask_int(":SEARch:NEXT?")
    assert start == 0 or not ch0[start - 1]
    assert all(ch0[start:start + 10])

    logic.expect_error(":SEARch:QUERy 'not json'", -224)
    logic.expect_error(":SEARch:QUERy '%s'" % json.dumps(
        {"find": "event", "patterns": [[{"channel": 0, "value": "Q"}]]}), -224)
    logic.expect_error(":SEARch:QUERy '%s'" % json.dumps(
        {"find": "event", "patterns": [[{"bus": "no such bus", "value": "0x12"}]]}), -224)
    # A refused search leaves the one before.
    assert search_query(logic) == query

    logic.check(":SEARch:QUERy '{}'")
    assert search_query(logic)["patterns"] == []
    logic.expect_error(":SEARch:NEXT?", -221)
