# Provenance:
# Extracted from the original ADSBin host reference module.
# Mode S CRC and message decoding use publicly documented formats.
# CPR reference lineage includes ICAO/RTCA documentation and
# the BSD-licensed antirez dump1090 implementation.
# See THIRD_PARTY.md and licenses/dump1090-antirez-LICENSE.txt.

"""Offline Mode S / ADS-B reference algorithms.

Provides independent CRC-24, frame parsing and CPR position decoding.
This module performs no serial, network or hardware operations.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from typing import List, Optional, Tuple

# Mode-S CRC uses the 24-bit polynomial 0xFFF409 (generator FFF409 in the spec).
_MODES_POLY = 0xFFF409


def modes_crc(msg: bytes) -> int:
    """
    Compute the 24-bit Mode-S parity over a frame (excluding its own PI field).

    @param msg  Full 7- or 14-byte frame; the last 3 bytes are the PI field.
    @return     24-bit remainder; equals the embedded PI for an un-corrupted,
                non-address-overlaid frame (DF17/18 with CRC, AA in PI == 0).
    """
    # Work over the message minus its trailing 24-bit parity, MSB-first.
    crc = 0
    nbits = (len(msg) - 3) * 8
    data = int.from_bytes(msg[:-3], "big")
    # Align the data into the top of a (nbits+24)-wide register.
    reg = data << 24
    # Long-division by the generator polynomial, bit by bit.
    topbit = 1 << (nbits + 24 - 1)
    poly = _MODES_POLY << (nbits - 1)
    for _ in range(nbits):
        if reg & topbit:
            reg ^= poly
        topbit >>= 1
        poly >>= 1
    crc = reg & 0xFFFFFF
    return crc


@dataclass
class ModesFrame:
    """A parsed Mode-S downlink frame (the fields the bench needs to verify)."""
    raw: bytes
    df: int                              # Downlink format (data[0] >> 3).
    icao: Optional[int] = None           # 24-bit address (DF17/18).
    type_code: Optional[int] = None      # ADS-B type code (ME[0] >> 3).
    callsign: Optional[str] = None       # Decoded flight id (TC 1..4).
    emitter_category: Optional[int] = None
    altitude_ft: Optional[int] = None    # Pressure altitude (airborne pos).
    cpr_odd: Optional[bool] = None       # CPR F bit (TC 9..18 / 20..22).
    cpr_lat: Optional[int] = None        # 17-bit encoded latitude.
    cpr_lon: Optional[int] = None        # 17-bit encoded longitude.
    crc_residual: int = 0                # parity(msg) XOR embedded PI.
    crc_ok: bool = False                 # True when residual == 0 (DF17/18).


# The 6-bit ICAO callsign character set (ADS-B identification, TC 1..4).
_CS_CHARSET = "#ABCDEFGHIJKLMNOPQRSTUVWXYZ#####_###############0123456789######"


def _decode_callsign(me: bytes) -> str:
    """Decode the 8-character flight id from a TC1-4 identification ME."""
    # The 48-bit character field starts after the 8-bit (TC+CA) header.
    bits = int.from_bytes(me[1:7], "big")
    chars = []
    # Eight 6-bit characters, MSB-first.
    for i in range(8):
        idx = (bits >> (42 - i * 6)) & 0x3F
        chars.append(_CS_CHARSET[idx])
    return "".join(chars).replace("#", "").rstrip("_ ").rstrip()


def _decode_ac12_altitude(me: bytes) -> Optional[int]:
    """
    Decode the 12-bit AC altitude field of an airborne-position ME (TC 9..18).

    Handles the common 25-ft Q-bit encoding; returns None when the field is zero
    (altitude unavailable) or uses the rare 100-ft Gillham path we don't model.
    """
    # The 12-bit AC field sits in ME bits 8..19 (byte5 low nibble + byte6).
    ac12 = ((me[5] & 0x0F) << 8) | me[6]
    if ac12 == 0:
        return None

    # Q-bit (bit 4 of the 12-bit field) selects the 25-ft encoding.
    q_bit = (ac12 >> 4) & 1
    if not q_bit:
        # Gillham-coded (100-ft) altitudes are out of scope for the bench corpus.
        return None

    # Drop the Q-bit: remaining 11 bits are N in feet = N*25 - 1000.
    n = ((ac12 & 0xFE0) >> 1) | (ac12 & 0x0F)
    return n * 25 - 1000


def parse_modes(raw: bytes) -> ModesFrame:
    """
    Parse a raw Mode-S frame into the fields the inject-verify path checks.

    Only DF17/DF18 (ADS-B / TIS-B) carry the ME we decode; other DFs return with
    just ``df`` populated. This is a reference decoder, not a full Mode-S stack.
    """
    df = raw[0] >> 3
    frame = ModesFrame(raw=raw, df=df)

    # Parity residual: for DF17/18 a clean frame gives residual 0.
    residual = modes_crc(raw) ^ int.from_bytes(raw[-3:], "big")
    frame.crc_residual = residual
    frame.crc_ok = (residual == 0)

    # Only ADS-B (17) and TIS-B (18) expose an ME block we decode here.
    if df in (17, 18) and len(raw) == 14:
        frame.icao = (raw[1] << 16) | (raw[2] << 8) | raw[3]
        me = raw[4:11]                      # 56-bit ME (7 bytes).
        tc = me[0] >> 3
        frame.type_code = tc

        if 1 <= tc <= 4:
            # Aircraft identification: callsign + emitter category.
            frame.callsign = _decode_callsign(me)
            frame.emitter_category = me[0] & 0x07
        elif 9 <= tc <= 18:
            # Airborne position (baro altitude): CPR lat/lon + AC altitude.
            frame.altitude_ft = _decode_ac12_altitude(me)
            frame.cpr_odd = bool((me[2] >> 2) & 1)
            frame.cpr_lat = ((me[2] & 0x03) << 15) | (me[3] << 7) | (me[4] >> 1)
            frame.cpr_lon = ((me[4] & 0x01) << 16) | (me[5] << 8) | me[6]

    return frame


# ═════════════════════════════════════════════════════════════════════════════
#  CPR decode — host mirror of cpr.h (clean-room from the public DO-260B math).
# ═════════════════════════════════════════════════════════════════════════════
_NZ = 15                       # Number of geographic latitude zones (constant).
_D_LAT_EVEN = 360.0 / 60.0     # Even-format latitude zone size (degrees).
_D_LAT_ODD = 360.0 / 59.0      # Odd-format latitude zone size (degrees).
_CPR_MAX = float(1 << 17)      # 2^17 — the CPR field's full scale.


def cpr_nl(lat: float) -> int:
    """
    Number of longitude zones (NL) at a given latitude — cpr_nl() mirror.

    Implements the transcendental NL(lat) from the CPR spec. Latitudes beyond
    the poles collapse to a single zone, as the spec requires.
    """
    # The poles are a degenerate single-zone case.
    if abs(lat) >= 87.0:
        return 1
    if lat == 0.0:
        return 59
    # NL(lat) = floor( 2*pi / arccos(1 - (1-cos(pi/(2*NZ))) / cos(lat)^2 ) ).
    nz_term = 1.0 - math.cos(math.pi / (2.0 * _NZ))
    denom = math.cos(math.radians(abs(lat))) ** 2
    inner = 1.0 - nz_term / denom
    # Guard against fp drift pushing the arccos argument out of [-1, 1].
    inner = max(-1.0, min(1.0, inner))
    return int(math.floor((2.0 * math.pi) / math.acos(inner)))


def cpr_global_decode(
    even_lat: int, even_lon: int, odd_lat: int, odd_lon: int, latest_is_odd: bool
) -> Optional[Tuple[float, float]]:
    """
    Global CPR decode from a matched even+odd pair — cpr_global_decode() mirror.

    @param even_lat/even_lon  17-bit CPR fields from the EVEN frame.
    @param odd_lat/odd_lon    17-bit CPR fields from the ODD frame.
    @param latest_is_odd      Which frame arrived most recently (anchors the zone).
    @return (lat, lon) in degrees, or None on an NL-zone mismatch reject.
    """
    # Normalise the encoded fields to fractional zone coordinates [0, 1).
    yz_even = even_lat / _CPR_MAX
    yz_odd = odd_lat / _CPR_MAX

    # Latitude zone index j is shared by both formats for a valid pair.
    j = math.floor(59.0 * yz_even - 60.0 * yz_odd + 0.5)

    # Recover each format's latitude, wrapped into the southern hemisphere band.
    rlat_even = _D_LAT_EVEN * ((j % 60) + yz_even)
    rlat_odd = _D_LAT_ODD * ((j % 59) + yz_odd)
    if rlat_even >= 270.0:
        rlat_even -= 360.0
    if rlat_odd >= 270.0:
        rlat_odd -= 360.0

    # Both latitudes must fall in the same NL zone or the pair is inconsistent.
    if cpr_nl(rlat_even) != cpr_nl(rlat_odd):
        return None

    # Pick the latitude/longitude that belongs to the most-recent frame.
    if latest_is_odd:
        rlat = rlat_odd
        nl = cpr_nl(rlat)
        ni = max(nl - 1, 1)
        d_lon = 360.0 / ni
        m = math.floor(
            (even_lon / _CPR_MAX) * (nl - 1) - (odd_lon / _CPR_MAX) * nl + 0.5
        )
        rlon = d_lon * ((m % ni) + odd_lon / _CPR_MAX)
    else:
        rlat = rlat_even
        nl = cpr_nl(rlat)
        ni = max(nl, 1)
        d_lon = 360.0 / ni
        m = math.floor(
            (even_lon / _CPR_MAX) * (nl - 1) - (odd_lon / _CPR_MAX) * nl + 0.5
        )
        rlon = d_lon * ((m % ni) + even_lon / _CPR_MAX)

    # Wrap longitude into the canonical [-180, 180) range.
    if rlon >= 180.0:
        rlon -= 360.0

    return (rlat, rlon)


def cpr_local_decode(
    odd: bool, lat_cpr: int, lon_cpr: int, ref_lat: float, ref_lon: float
) -> Optional[Tuple[float, float]]:
    """
    Local CPR decode against a reference position — cpr_local_decode() mirror.

    @param odd       CPR format bit of the single frame.
    @param lat_cpr   17-bit encoded latitude.
    @param lon_cpr   17-bit encoded longitude.
    @param ref_lat   Reference latitude (e.g. receiver reference), degrees.
    @param ref_lon   Reference longitude, degrees.
    @return (lat, lon) degrees, or None on reject.
    """
    d_lat = _D_LAT_ODD if odd else _D_LAT_EVEN
    yz = lat_cpr / _CPR_MAX

    # Latitude zone index nearest the reference latitude.
    j = math.floor(ref_lat / d_lat) + math.floor(
        0.5 + (((ref_lat % d_lat) / d_lat) - yz)
    )
    rlat = d_lat * (j + yz)

    # Longitude zone width depends on NL at the recovered latitude.
    nl = cpr_nl(rlat)
    ni = max(nl - 1, 1) if odd else max(nl, 1)
    d_lon = 360.0 / ni
    xz = lon_cpr / _CPR_MAX
    m = math.floor(ref_lon / d_lon) + math.floor(
        0.5 + (((ref_lon % d_lon) / d_lon) - xz)
    )
    rlon = d_lon * (m + xz)

    return (rlat, rlon)
