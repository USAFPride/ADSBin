"""Offline synthetic tests of the current 2 MS/s scan geometry.

This is a behavioral reference, not an execution of the ESP32 C code.
Synthetic frames must never be forwarded to live tracking networks.
"""

import unittest
from canned_msgs import IDENT_HEX, mode_s_syndrome

FRAME = bytes.fromhex(IDENT_HEX)

RATE = 2_000_000
BEAST_RATE = 12_000_000
THRESHOLD = 28

PULSES = (1, 3, 8, 10)
VALLEYS = (4, 6, 11, 13, 15)

SHORT_SPAN = 132
LONG_SPAN = 244

LOW = 100
HIGH = 1000


def inject_frame(samples, start, frame):
    """Generate ideal PPM samples with the physical preamble at start."""
    end = start + 16 + len(frame) * 16
    assert end <= len(samples)

    samples[start:end] = [LOW] * (end - start)

    for offset in (0, 2, 7, 9):
        samples[start + offset] = HIGH

    pos = start + 16

    for byte in frame:
        for bit in range(7, -1, -1):
            value = (byte >> bit) & 1
            samples[pos:pos + 2] = (
                [HIGH, LOW] if value else [LOW, HIGH]
            )
            pos += 2


def detect(samples, j):
    """Mirror the current firmware pulse/valley checks."""
    if j + 18 >= len(samples):
        return False

    pulses = [samples[j + k] for k in PULSES]
    valleys = [samples[j + k] for k in VALLEYS]

    if min(pulses) <= max(valleys):
        return False

    pulse_mean = sum(pulses) // 4
    valley_mean = sum(valleys) // 5

    if pulse_mean <= valley_mean:
        return False

    score = (
        (pulse_mean - valley_mean) * 255
    ) // pulse_mean

    return score >= THRESHOLD


def slice_frame(samples, j):
    """Mirror current 2 MS/s bit slicing and length selection."""
    bits = []

    for b in range(112):
        first = j + 17 + 2 * b

        if first + 1 >= len(samples):
            break

        bits.append(
            int(samples[first] > samples[first + 1])
        )

    if len(bits) < 56:
        return None

    data = bytearray()

    for i in range(0, len(bits) - 7, 8):
        value = 0

        for bit in bits[i:i + 8]:
            value = (value << 1) | bit

        data.append(value)

    df = data[0] >> 3

    if df in (0, 4, 5, 11):
        return bytes(data[:7])

    if len(data) >= 14:
        return bytes(data[:14])

    return None


def valid_extended_squitter(frame):
    return (
        frame is not None
        and len(frame) == 14
        and frame[0] >> 3 in (17, 18)
        and mode_s_syndrome(frame.hex()) == 0
    )


def scan(samples, validation_aware=False):
    """Model the current scanner and a validation-aware reference.

    Validation-aware mode deliberately covers DF17/18 only.
    Other Mode S parity formats require separate tests.
    """
    j = 0
    accepted = []
    candidates = 0

    floor = (sum(samples) // len(samples)) >> 2

    while j < len(samples) - SHORT_SPAN:

        if max(samples[j:j + 3]) <= floor:
            j += 1
            continue

        if not detect(samples, j):
            j += 1
            continue

        frame = slice_frame(samples, j)
        candidates += 1
        valid = valid_extended_squitter(frame)

        if valid:
            accepted.append((j, frame))

        if validation_aware and not valid:
            j += 1
        elif frame is None:
            j += SHORT_SPAN
        elif len(frame) == 7:
            j += SHORT_SPAN
        else:
            j += LONG_SPAN

    return accepted, candidates


class TestDemodBaseline(unittest.TestCase):

    def test_fixture_crc(self):
        self.assertTrue(valid_extended_squitter(FRAME))

    def test_constant_noise_rejected(self):
        accepted, candidates = scan([LOW] * 512)
        self.assertEqual(accepted, [])
        self.assertEqual(candidates, 0)

    def test_clean_frame(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        accepted, _ = scan(samples)

        self.assertIn((79, FRAME), accepted)

    def test_false_preamble_masks_real_frame(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        for offset in PULSES:
            samples[offset] = HIGH

        self.assertTrue(detect(samples, 0))
        self.assertFalse(
            valid_extended_squitter(slice_frame(samples, 0))
        )

        accepted, candidates = scan(samples)

        self.assertGreater(candidates, 0)
        self.assertNotIn(FRAME, [f for _, f in accepted])

    def test_validation_aware_scan_recovers_frame(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        for offset in PULSES:
            samples[offset] = HIGH

        accepted, _ = scan(
            samples, validation_aware=True
        )

        self.assertIn((79, FRAME), accepted)

    def test_block_boundary_loss(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        left, _ = scan(samples[:160])
        right, _ = scan(samples[160:])
        joined, _ = scan(samples)

        self.assertNotIn(FRAME, [f for _, f in left + right])
        self.assertIn(FRAME, [f for _, f in joined])

    def test_timestamp_alignment(self):
        samples = [LOW] * 512
        physical_start = 80
        inject_frame(samples, physical_start, FRAME)

        accepted, _ = scan(samples)
        scanner_start = next(
            j for j, frame in accepted if frame == FRAME
        )

        first_pair = 1_000_000

        scanner_ticks = (
            (first_pair + scanner_start) * BEAST_RATE // RATE
        )

        physical_ticks = (
            (first_pair + physical_start) * BEAST_RATE // RATE
        )

        # Document the current one-sample indexing offset.
        self.assertEqual(
            physical_ticks - scanner_ticks, 6
        )


if __name__ == "__main__":
    unittest.main()
