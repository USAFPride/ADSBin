# -*- coding: utf-8 -*-
"""USB serial text transport for ADSBin receiver diagnostics.

Provides serial port enumeration, device detection and bounded,
thread-safe console buffering. Requires pyserial.
"""

from __future__ import annotations

import sys
import threading
from collections import deque
import time
from dataclasses import dataclass
from typing import List, Optional

import serial                       # pyserial
import serial.tools.list_ports      # cross-platform port enumeration


# ─────────────────────────────────────────────────────────────────────────────
#  Known USB identifiers for the ESP32-P4 USB Serial/JTAG device.
#
#  The P4's built-in USB-Serial-JTAG presents Espressif's VID 0x303A. The native
#  Serial/JTAG PID is 0x1001; we also accept the classic ESP USB-CDC PID 0x4001
#  in case the firmware exposes TinyUSB CDC instead. The bench auto-detects on
#  any of these, but a user can always force a specific port by name.
# ─────────────────────────────────────────────────────────────────────────────
ESP32P4_USB_IDS = (
    (0x303A, 0x1001),   # Espressif USB Serial/JTAG (built-in).
    (0x303A, 0x4001),   # Espressif TinyUSB CDC-ACM.
    (0x303A, 0x0002),   # Espressif generic CDC (some IDF configs).
)

# The console baud is irrelevant for a true USB-CDC/JTAG endpoint (it ignores the
# line rate), but pyserial still wants a number. 115200 matches the IDF console
# default so a real UART bridge would also work unchanged.
DEFAULT_BAUD = 115200


@dataclass
class PortInfo:
    """One enumerated serial port and the bits the bench cares about."""
    device: str             # OS port name, e.g. "COM7" or "/dev/ttyACM0".
    description: str        # Human label from the OS, may be empty.
    vid: Optional[int]      # USB vendor id, or None for non-USB ports.
    pid: Optional[int]      # USB product id, or None.
    serial_number: Optional[str]
    is_adsbin: bool         # True if (vid,pid) matches a known ESP32-P4 id.


def list_ports() -> List[PortInfo]:
    """
    Enumerate every serial port the OS sees, flagging likely ADSBin devices.

    @return  All ports, ADSBin-matching ones flagged via ``is_adsbin``. The list
             is returned in the OS's natural order so the caller can present it.
    """
    out: List[PortInfo] = []

    # serial.tools.list_ports.comports() is the portable enumerator across
    # Windows (SetupAPI), Linux (/sys) and macOS (IOKit).
    for p in serial.tools.list_ports.comports():
        vid = p.vid
        pid = p.pid

        # A device is "ADSBin" if its USB id pair is in our known table.
        is_adsbin = (vid is not None and pid is not None
                     and (vid, pid) in ESP32P4_USB_IDS)

        out.append(PortInfo(
            device=p.device,
            description=p.description or "",
            vid=vid,
            pid=pid,
            serial_number=p.serial_number,
            is_adsbin=is_adsbin,
        ))

    return out


def auto_detect_port() -> Optional[str]:
    """
    Pick the single best ADSBin port by VID:PID, or None if ambiguous/absent.

    @return  The device name of the lone matching port, else None. We refuse to
             guess when zero or more-than-one candidate matches so the caller can
             prompt the user instead of opening the wrong device.
    """
    candidates = [p for p in list_ports() if p.is_adsbin]

    # Exactly one match is the only unambiguous case worth auto-opening.
    if len(candidates) == 1:
        return candidates[0].device
    return None


class CdcLink:
    """Thread-safe serial text transport for ADSBin diagnostics."""

    MAX_LINES = 4096
    MAX_LINE_BYTES = 16384
    READ_CHUNK_BYTES = 4096

    def __init__(self, port: str, baud: int = DEFAULT_BAUD,
                 read_timeout: float = 0.1) -> None:

        self._serial = serial.Serial()
        self._serial.port = port
        self._serial.baudrate = baud
        self._serial.timeout = read_timeout
        self._serial.write_timeout = 2.0

        # Avoid toggling the board's automatic reset circuit.
        self._serial.dtr = False
        self._serial.rts = False
        self._serial.open()

        self._line_buf = bytearray()
        self._lines = deque(maxlen=self.MAX_LINES)
        self._discard_line = False

        self._dropped_lines = 0
        self._oversized_lines = 0

        self._lock = threading.Lock()
        self._stop = threading.Event()

        self._reader = threading.Thread(
            target=self._read_loop,
            name="cdc-reader",
            daemon=True,
        )
        self._reader.start()

        time.sleep(0.3)

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()

    def close(self) -> None:
        """Stop the reader and release the serial port."""

        self._stop.set()

        if self._reader.is_alive():
            self._reader.join(timeout=1.0)

        try:
            if self._serial.is_open:
                self._serial.close()
        except (serial.SerialException, OSError):
            pass

    def _read_loop(self) -> None:
        """Continuously drain incoming console text."""

        while not self._stop.is_set():
            try:
                n = self._serial.in_waiting
                chunk = self._serial.read(
                    min(max(n, 1), self.READ_CHUNK_BYTES)
                )
            except (serial.SerialException, OSError):
                break

            if chunk:
                with self._lock:
                    self._consume_lines_locked(chunk)

    def _consume_lines_locked(self, chunk: bytes) -> None:
        """Assemble bounded UTF-8 lines; caller holds the lock."""

        for byte in chunk:

            if byte == 0x0A:
                if not self._discard_line:
                    line = self._line_buf.decode(
                        "utf-8", errors="replace"
                    ).rstrip("\r")

                    if len(self._lines) == self.MAX_LINES:
                        self._dropped_lines += 1

                    self._lines.append(line)

                self._line_buf.clear()
                self._discard_line = False
                continue

            if self._discard_line:
                continue

            if len(self._line_buf) >= self.MAX_LINE_BYTES:
                self._line_buf.clear()
                self._discard_line = True
                self._oversized_lines += 1
                continue

            self._line_buf.append(byte)

    def read_line(self, timeout: float = 1.0) -> Optional[str]:
        """Read the next completed line, or None on timeout."""

        deadline = time.monotonic() + max(0.0, timeout)

        while True:
            with self._lock:
                if self._lines:
                    return self._lines.popleft()

            remaining = deadline - time.monotonic()

            if remaining <= 0:
                return None

            time.sleep(min(0.01, remaining))

    def read_lines(self, duration_s: float) -> List[str]:
        """Collect text lines during a specified interval."""

        deadline = time.monotonic() + max(0.0, duration_s)
        out = []

        while time.monotonic() < deadline:
            with self._lock:
                out.extend(self._lines)
                self._lines.clear()

            remaining = deadline - time.monotonic()

            if remaining > 0:
                time.sleep(min(0.02, remaining))

        with self._lock:
            out.extend(self._lines)
            self._lines.clear()

        return out

    def write_line(self, text: str) -> None:
        """Send a newline-terminated serial command."""

        if not text.endswith("\n"):
            text += "\n"

        self._serial.write(text.encode("utf-8"))
        self._serial.flush()

    def drain(self) -> None:
        """Discard buffered console input before a new query."""

        with self._lock:
            self._line_buf.clear()
            self._lines.clear()
            self._discard_line = False

            try:
                self._serial.reset_input_buffer()
            except (serial.SerialException, OSError):
                pass

    def buffer_stats(self) -> dict:
        """Return cumulative receive-buffer diagnostics."""

        with self._lock:
            return {
                "queued_lines": len(self._lines),
                "partial_bytes": len(self._line_buf),
                "dropped_lines": self._dropped_lines,
                "oversized_lines": self._oversized_lines,
            }


def open_link(port: Optional[str] = None, baud: int = DEFAULT_BAUD) -> CdcLink:
    """
    Open a CdcLink, auto-detecting the port when @p port is None.

    @param port  Explicit device name, or None to auto-detect by VID:PID.
    @param baud  Line rate (ignored by USB-CDC; passed through for UART bridges).
    @return      A live CdcLink.
    @raises RuntimeError  When auto-detect finds zero or multiple candidates.
    """
    # Resolve the port: explicit name wins; otherwise insist on a unique match.
    if port is None:
        port = auto_detect_port()
        if port is None:
            raise RuntimeError(
                "Could not auto-detect an ADSBin device (zero or multiple "
                "matching USB ports). Pass --port COMx explicitly, or run "
                "'list-ports' to see what's connected.")

    return CdcLink(port, baud=baud)


# A tiny self-check so 'python cdc_link.py' just lists ports — handy on Windows
# where a double-click or quick run confirms the device enumerates at all.
if __name__ == "__main__":
    # Force UTF-8 on the Windows console so box characters never mojibake.
    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except Exception:
        pass

    for info in list_ports():
        flag = "  [ADSBin]" if info.is_adsbin else ""
        vidpid = (f"{info.vid:04X}:{info.pid:04X}"
                  if info.vid is not None else "----:----")
        print(f"{info.device:<12} {vidpid}  {info.description}{flag}")
