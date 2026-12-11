# -*- coding: utf-8 -*-
"""
Synthetic offline Mode S fixtures for ADSBin host regression tests.

The frames are generated from artificial mathematical test positions
and identifiers, not captured aircraft traffic or deployment data.

The expected values are calculated independently of the decoder under
test. Mode S parity is calculated using polynomial long division.

These fixtures are for offline testing only. They must never be
injected into a live receiver or forwarded to tracking networks.
"""

AIRBORNE_EVEN_HEX = "8DABC12358418080008000CEF27A"
AIRBORNE_ODD_HEX = "8DABC1235841842889000093462B"

AIRBORNE_GROUND_TRUTH = {
    "icao": 0xABC123,
    "lat": 30.75,
    "lon": -90.0,
    "alt_ft": 12000,
}

LOCAL_REF = {"lat": 30.5, "lon": -89.75}

IDENT_HEX = "8DABC123205054D4C72CE07DA7F8"

IDENT_GROUND_TRUTH = {
    "icao": 0xABC123,
    "callsign": "TEST123",
    "type_code": 4,
}


def frame_bytes(hexstr):
    """Convert a hex frame string into a bytes object."""
    return bytes.fromhex(hexstr)


def message_field(frame):
    """
    Return the 7-byte ME (Message, Extended squitter) field of a long DF17/18
    frame, i.e. bytes 4..10 inclusive.
    """
    return frame[4:11]


def type_code(frame):
    """ADS-B type code = the top 5 bits of the first ME byte."""
    return message_field(frame)[0] >> 3


def parse_cpr_frame(hexstr):
    """
    Parse an airborne-position frame into the dict cpr_ref expects:
        {odd, lat_cpr, lon_cpr}.

    The CPR fields live in the ME: the F (odd/even) bit, then the 17-bit encoded
    latitude and longitude. Bit layout per the airborne-position ME definition.
    """
    me = message_field(frame_bytes(hexstr))

    # F (CPR format) is bit 22 of the ME (0 = even, 1 = odd).
    odd = bool((me[2] >> 2) & 0x01)

    # 17-bit latitude: low 2 bits of ME byte 2, all of byte 3, top 7 bits of 4.
    lat_cpr = ((me[2] & 0x03) << 15) | (me[3] << 7) | (me[4] >> 1)

    # 17-bit longitude: low bit of ME byte 4, all of byte 5, all of byte 6.
    lon_cpr = ((me[4] & 0x01) << 16) | (me[5] << 8) | me[6]

    return {"odd": odd, "lat_cpr": lat_cpr, "lon_cpr": lon_cpr}


def parse_callsign(hexstr):
    """
    Decode the 8-character flight identification from a TC 1-4 ident frame.

    Each character is 6 bits packed across ME bytes 1..6, mapped through the
    Mode-S 6-bit charset (A-Z in 1..26, 0-9 in 48..57, space 32). Trailing pad
    characters are stripped, matching the firmware's callsign handling.
    """
    me = message_field(frame_bytes(hexstr))

    # The 48 bits of identification follow the TC+CA byte (ME byte 0).
    bits = 0
    for b in me[1:7]:
        bits = (bits << 8) | b

    charset = "#ABCDEFGHIJKLMNOPQRSTUVWXYZ#####_###############0123456789######"
    chars = []
    # Eight 6-bit characters, most significant first.
    for i in range(8):
        idx = (bits >> (42 - 6 * i)) & 0x3F
        chars.append(charset[idx])
    return "".join(chars).replace("_", " ").rstrip()


def mode_s_syndrome(hexstr):
    """
    Compute the 24-bit Mode-S CRC syndrome over a whole frame. A valid frame
    yields 0 (the parity is appended so the remainder vanishes).

    Generator polynomial: 0xFFF409 (the standard Mode-S 24-bit CRC). Used by the
    tests to assert the synthetic frames are CRC-valid.
    """
    rem = 0
    for byte in frame_bytes(hexstr):
        rem ^= byte << 16
        for _ in range(8):
            if rem & 0x800000:
                rem = ((rem << 1) ^ 0xFFF409) & 0xFFFFFF
            else:
                rem = (rem << 1) & 0xFFFFFF
    return rem
