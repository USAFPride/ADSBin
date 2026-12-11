"""Read-only serial status protocol for ADSBin receivers."""

from __future__ import annotations

import math
import re
import time
from dataclasses import dataclass, field
from typing import Optional


_STATUS_RE = re.compile(
    r"===\s*ADSBIN STATUS\s+(.*?)\s*===",
    re.IGNORECASE,
)

_TOKEN_RE = re.compile(
    r"([A-Z][A-Z0-9_]*)=([^\s]+)",
    re.IGNORECASE,
)

_REQUIRED = {
    "DONGLES",
    "PRESENT",
    "STREAMING",
    "TEMP",
    "PEAK",
    "HEALTH",
}


@dataclass
class UnitStatus:
    """One parsed receiver status snapshot."""

    dongles: int
    present: bool
    streaming: bool
    temp_c: float
    peak_c: float
    health: str
    raw: str

    counters: dict[str, int] = field(default_factory=dict)

    @property
    def temp_valid(self) -> bool:
        return math.isfinite(self.temp_c)

    @property
    def peak_valid(self) -> bool:
        return math.isfinite(self.peak_c)

    def counter(self, name: str) -> Optional[int]:
        return self.counters.get(name.upper())


def parse_status_line(line: str) -> Optional[UnitStatus]:
    """Parse a complete status response."""

    match = _STATUS_RE.search(line)

    if match is None:
        return None

    tokens = {}

    for item in match.group(1).split():
        token = _TOKEN_RE.fullmatch(item)

        if token is None:
            return None

        key, value = token.groups()
        key = key.upper()

        if key in tokens:
            return None

        tokens[key] = value

    if not _REQUIRED.issubset(tokens):
        return None

    if tokens["PRESENT"] not in ("0", "1"):
        return None

    if tokens["STREAMING"] not in ("0", "1"):
        return None

    try:
        dongles = int(tokens["DONGLES"])

        if dongles < 0:
            return None

        counters = {}

        for key, value in tokens.items():

            # Accept older firmware while ignoring retired GPS fields.
            if key in _REQUIRED or key in ("GPS", "GPSFIX"):
                continue

            if re.fullmatch(r"\d+", value):
                counters[key] = int(value)

        return UnitStatus(
            dongles=dongles,
            present=tokens["PRESENT"] == "1",
            streaming=tokens["STREAMING"] == "1",
            temp_c=float(tokens["TEMP"]),
            peak_c=float(tokens["PEAK"]),
            health=tokens["HEALTH"].upper(),
            raw=line.strip(),
            counters=counters,
        )

    except (ValueError, OverflowError):
        return None


def query_status(link, timeout: float = 2.0) -> Optional[UnitStatus]:
    """Send STATUS and wait for a valid receiver response."""

    if hasattr(link, "drain"):
        link.drain()

    link.write_line("+STATUS")

    deadline = time.monotonic() + max(0.0, timeout)

    while time.monotonic() < deadline:

        remaining = max(
            0.0, deadline - time.monotonic()
        )

        line = link.read_line(timeout=remaining)

        if line is None:
            break

        result = parse_status_line(line)

        if result is not None:
            return result

    return None
