"""Offline regression tests for ADSBin host diagnostics."""

import contextlib
import io
import sys
import threading
import types
import unittest

from collections import deque
from pathlib import Path
from unittest.mock import patch

# Preserve the existing test corpus import precedence.
BENCH = Path(__file__).resolve().parents[1]
sys.path.append(str(BENCH))

# Buffer tests do not require physical serial hardware
# or installation of pyserial.
try:
    import serial
except ImportError:
    serial = types.ModuleType("serial")
    serial.tools = types.ModuleType("serial.tools")
    serial.tools.list_ports = types.ModuleType(
        "serial.tools.list_ports"
    )
    sys.modules["serial"] = serial
    sys.modules["serial.tools"] = serial.tools
    sys.modules["serial.tools.list_ports"] = (
        serial.tools.list_ports
    )

import cpr_ref
import modes_ref
import adsbin_bench

from cdc_link import CdcLink
from status_query import parse_status_line, query_status


BASE = (
    "=== ADSBIN STATUS "
    "DONGLES=1 PRESENT=1 STREAMING=1 "
    "TEMP=48.5 PEAK=51.2 HEALTH=OK"
)


class FakeLink:

    def __init__(self, lines):
        self.lines = list(lines)
        self.commands = []
        self.drained = False

    def drain(self):
        self.drained = True

    def write_line(self, line):
        self.commands.append(line)

    def read_line(self, timeout=1.0):
        return self.lines.pop(0) if self.lines else None

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        return False


class TestStatusProtocol(unittest.TestCase):

    def test_current_status(self):
        result = parse_status_line(BASE + " ===")
        self.assertIsNotNone(result)
        self.assertEqual(result.dongles, 1)
        self.assertTrue(result.present)
        self.assertTrue(result.streaming)
        self.assertEqual(result.temp_c, 48.5)
        self.assertEqual(result.peak_c, 51.2)
        self.assertEqual(result.health, "OK")

    def test_older_status(self):
        result = parse_status_line(
            BASE + " GPS=NONE GPSFIX=0 ==="
        )
        self.assertIsNotNone(result)
        self.assertNotIn("GPSFIX", result.counters)

    def test_all_decode_counters(self):
        result = parse_status_line(
            BASE +
            " PRE=1200 FRM=400 COK=300"
            " CFAIL=90 DFDROP=10 POS=100 ==="
        )
        self.assertEqual(result.counters, {
            "PRE": 1200,
            "FRM": 400,
            "COK": 300,
            "CFAIL": 90,
            "DFDROP": 10,
            "POS": 100,
        })

    def test_unknown_counter(self):
        result = parse_status_line(
            BASE + " FUTURE=123 ==="
        )
        self.assertEqual(result.counter("future"), 123)
        self.assertIsNone(result.counter("MISSING"))

    def test_unavailable_temperature(self):
        result = parse_status_line(
            BASE.replace("48.5", "nan") + " ==="
        )
        self.assertFalse(result.temp_valid)

    def test_nonstreaming(self):
        result = parse_status_line(
            BASE.replace(
                "STREAMING=1", "STREAMING=0"
            ) + " ==="
        )
        self.assertFalse(result.streaming)

    def test_missing_receiver(self):
        result = parse_status_line(
            "=== ADSBIN STATUS DONGLES=0 "
            "PRESENT=0 STREAMING=0 "
            "TEMP=42.0 PEAK=45.0 HEALTH=NO_DONGLE ==="
        )
        self.assertIsNotNone(result)
        self.assertFalse(result.present)
        self.assertFalse(result.streaming)
        self.assertEqual(result.health, "NO_DONGLE")

    def test_invalid_status(self):
        for line in [
            "",
            "unrelated log",
            BASE,
            BASE + " INVALID ===",
            BASE + " DONGLES=2 ===",
            BASE.replace("PRESENT=1", "PRESENT=9") + " ===",
            BASE.replace("DONGLES=1", "DONGLES=-1") + " ===",
        ]:
            with self.subTest(line=line):
                self.assertIsNone(parse_status_line(line))

    def test_query_read_only(self):
        link = FakeLink([
            "unrelated firmware log",
            BASE + " PRE=987 ===",
        ])
        result = query_status(link)
        self.assertEqual(result.counter("PRE"), 987)
        self.assertEqual(link.commands, ["+STATUS"])
        self.assertTrue(link.drained)

    def test_query_timeout(self):
        link = FakeLink([])
        self.assertIsNone(query_status(link))
        self.assertEqual(link.commands, ["+STATUS"])


class TestSerialBuffer(unittest.TestCase):

    def setUp(self):
        self.link = CdcLink.__new__(CdcLink)
        self.link._line_buf = bytearray()
        self.link._lines = deque(
            maxlen=CdcLink.MAX_LINES
        )
        self.link._discard_line = False
        self.link._dropped_lines = 0
        self.link._oversized_lines = 0
        self.link._lock = threading.Lock()

    def feed(self, data):
        with self.link._lock:
            self.link._consume_lines_locked(data)

    def test_fragmented_lines(self):
        self.feed(b"first\r")
        self.feed(b"\nsecond\n")
        self.assertEqual(
            self.link.read_line(0), "first"
        )
        self.assertEqual(
            self.link.read_line(0), "second"
        )
        self.assertIsNone(self.link.read_line(0))

    def test_plain_text(self):
        self.feed(b"range ~ 100 NM\n")
        self.assertEqual(
            self.link.read_line(0), "range ~ 100 NM"
        )

    def test_oversized_line(self):
        self.feed(
            b"x" * (CdcLink.MAX_LINE_BYTES + 100)
        )
        self.assertTrue(self.link._discard_line)
        self.assertLessEqual(
            len(self.link._line_buf),
            CdcLink.MAX_LINE_BYTES,
        )
        self.feed(b"\nrecovered\n")
        self.assertEqual(
            self.link.read_line(0), "recovered"
        )
        self.assertEqual(
            self.link.buffer_stats()["oversized_lines"], 1
        )

    def test_bounded_queue(self):
        for i in range(CdcLink.MAX_LINES + 10):
            self.feed(f"{i}\n".encode())

        stats = self.link.buffer_stats()

        self.assertEqual(
            stats["queued_lines"], CdcLink.MAX_LINES
        )
        self.assertEqual(stats["dropped_lines"], 10)
        self.assertEqual(self.link.read_line(0), "10")

    def test_invalid_utf8(self):
        self.feed(b"abc\xff\n")
        self.assertEqual(
            self.link.read_line(0), "abc\ufffd"
        )

    def test_empty_read(self):
        self.assertIsNone(self.link.read_line(0))
        self.assertEqual(self.link.read_lines(0), [])


class TestModesReference(unittest.TestCase):

    def test_known_crc(self):
        raw = bytes.fromhex(
            "8DABC12358418080008000CEF27A"
        )
        self.assertEqual(
            modes_ref.modes_crc(raw),
            int.from_bytes(raw[-3:], "big"),
        )

    def test_corrupted_payload(self):
        raw = bytearray.fromhex(
            "8DABC12358418080008000CEF27A"
        )
        raw[5] ^= 1

        self.assertNotEqual(
            modes_ref.modes_crc(bytes(raw)),
            int.from_bytes(raw[-3:], "big"),
        )

    def test_frame_parser(self):
        raw = bytes.fromhex(
            "8DABC12358418080008000CEF27A"
        )
        result = modes_ref.parse_modes(raw)
        self.assertIsInstance(
            result, modes_ref.ModesFrame
        )

    def test_latitude_zones(self):
        for lat in range(-90, 91):
            with self.subTest(lat=lat):
                self.assertEqual(
                    modes_ref.cpr_nl(float(lat)),
                    cpr_ref.cpr_nl(float(lat)),
                )


class TestBenchCli(unittest.TestCase):

    def test_commands(self):
        parser = adsbin_bench.build_parser()

        for command in [
            "list-ports", "status", "monitor"
        ]:
            args = parser.parse_args([command])
            self.assertEqual(args.command, command)
            self.assertTrue(callable(args.func))

    def test_status_command(self):
        link = FakeLink([
            BASE + " PRE=500 ==="
        ])

        with patch.object(
            adsbin_bench.cdc_link,
            "open_link",
            return_value=link,
        ):
            output = io.StringIO()

            with contextlib.redirect_stdout(output):
                rc = adsbin_bench.main(["status"])

        self.assertEqual(rc, 0)
        self.assertEqual(link.commands, ["+STATUS"])
        self.assertIn("500", output.getvalue())


if __name__ == "__main__":
    unittest.main()
