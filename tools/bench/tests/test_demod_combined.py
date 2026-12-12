"""Compare detector and scanning strategies using offline synthetic data."""

import random
import unittest

from test_demod_baseline import (
    FRAME, LOW, HIGH, inject_frame, detect,
    valid_extended_squitter
)

from test_preamble_quality import proposed_detect

STRATEGIES = (
    ("A", False, False),
    ("B", True, False),
    ("C", False, True),
    ("D", True, True),
)


def slice_at(samples, start, improved):
    first = start + (16 if improved else 17)

    available = min(112, (len(samples) - first) // 2)

    if available < 56:
        return None

    data = bytearray(14)

    for bit in range(available):
        pos = first + 2 * bit

        if samples[pos] > samples[pos + 1]:
            data[bit >> 3] |= 1 << (7 - (bit & 7))

    df = data[0] >> 3

    if df in (0, 4, 5, 11):
        return bytes(data[:7])

    if available < 112:
        return None

    return bytes(data)


def scan(samples, improved=False, aware=False):
    accepted = []
    candidates = 0
    positions = 0

    floor = (sum(samples) // len(samples)) >> 2

    j = 0

    while j < len(samples) - 132:
        positions += 1

        if max(samples[j:j+3]) <= floor:
            j += 1
            continue

        detected = (
            proposed_detect(samples, j)
            if improved else detect(samples, j)
        )

        if not detected:
            j += 1
            continue

        candidates += 1

        frame = slice_at(samples, j, improved)
        valid = valid_extended_squitter(frame)

        if valid:
            # Normalize to the physical preamble origin.
            origin = j if improved else j + 1
            accepted.append((origin, frame))

        if aware and not valid:
            j += 1
        elif frame is not None and len(frame) == 14:
            j += 244
        else:
            j += 132

    return accepted, candidates, positions


def make_corpus(seed=1090, count=100):
    rng = random.Random(seed)
    samples = [
        rng.randint(80, 160)
        for _ in range(count * 1024)
    ]

    expected = []

    for i in range(count):
        start = i * 1024 + rng.randint(100, 700)
        inject_frame(samples, start, FRAME)
        expected.append(start)

    return samples, expected


def phase_shift(samples, fraction):
    """Simplified fractional-delay magnitude model."""
    result = [samples[0]]

    for i in range(1, len(samples)):
        value = (
            samples[i] * (1.0 - fraction)
            + samples[i - 1] * fraction
        )

        result.append(round(value))

    return result


def compare(samples, expected):
    expected = set(expected)
    results = {}

    for name, improved, aware in STRATEGIES:
        accepted, candidates, positions = scan(
            samples, improved, aware
        )

        hits = {
            start for start, frame in accepted
            if frame == FRAME and start in expected
        }

        results[name] = {
            "hits": len(hits),
            "accepted": len(accepted),
            "candidates": candidates,
            "positions": positions,
        }

    return results


class TestCombinedDemod(unittest.TestCase):

    def test_clean_frame_all_strategies(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        for name, improved, aware in STRATEGIES:
            with self.subTest(strategy=name):
                accepted, _, _ = scan(
                    samples, improved, aware
                )
                self.assertIn((80, FRAME), accepted)

    def test_combined_recovers_masked_frame(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        for offset in (1, 3, 8, 10):
            samples[offset] = HIGH

        accepted, _, _ = scan(samples, True, True)
        self.assertIn((80, FRAME), accepted)

    def test_improved_alignment(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        accepted, _, _ = scan(samples, True, True)

        self.assertIn((80, FRAME), accepted)

    def test_combined_noise_corpus(self):
        samples, expected = make_corpus()

        results = compare(samples, expected)

        self.assertEqual(results["D"]["hits"], len(expected))
        self.assertGreaterEqual(
            results["D"]["hits"], results["A"]["hits"]
        )

    def test_no_valid_frames_in_seeded_noise(self):
        rng = random.Random(1090)

        samples = [
            rng.randint(80, 160)
            for _ in range(20000)
        ]

        accepted, _, _ = scan(samples, True, True)
        self.assertEqual(accepted, [])

    def test_fractional_delay_bounds(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        for phase in (0, .125, .25, .375, .5, .625, .75, .875):
            shifted = phase_shift(samples, phase)
            self.assertEqual(len(shifted), len(samples))

            for _, improved, aware in STRATEGIES:
                scan(shifted, improved, aware)


def report():
    samples, expected = make_corpus()

    print("\n=== FOUR-WAY SCANNER COMPARISON ===")
    print(f"Injected frames: {len(expected)}")
    print(f"Samples: {len(samples)}")

    results = compare(samples, expected)

    for name, values in results.items():
        print(
            f"{name}: "
            f"recovered={values['hits']}/{len(expected)} "
            f"accepted={values['accepted']} "
            f"candidates={values['candidates']} "
            f"positions_examined={values['positions']}"
        )

    print("\n=== FRACTIONAL PHASE COMPARISON ===")

    samples = [LOW] * 512
    inject_frame(samples, 80, FRAME)

    for phase in (0, .125, .25, .375, .5, .625, .75, .875):
        shifted = phase_shift(samples, phase)
        row = []

        for name, improved, aware in STRATEGIES:
            accepted, _, _ = scan(
                shifted, improved, aware
            )

            hits = [
                start for start, frame in accepted
                if frame == FRAME
            ]

            row.append(
                f"{name}={hits if hits else 'MISS'}"
            )

        print(f"Phase={phase:.3f}: " + " ".join(row))


if __name__ == "__main__":
    report()
