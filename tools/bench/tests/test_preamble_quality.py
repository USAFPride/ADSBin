"""Offline comparison of legacy and proposed 2 MS/s preamble detectors.

Synthetic data only. No hardware or network access.
"""

import random
import unittest

from test_demod_baseline import (
    FRAME, LOW, HIGH, inject_frame, detect
)

PULSES = (0, 2, 7, 9)
QUIET = (4, 5, 11, 12, 13, 14, 15)


def proposed_detect(samples, j, threshold=28):
    if j < 0 or j + 16 > len(samples):
        return False

    m = samples[j:j + 16]

    # Local pulse-shape checks.
    if not (
        m[0] > m[1]
        and m[1] < m[2]
        and m[2] > m[3]
        and m[6] < m[7]
        and m[7] > m[8]
        and m[8] < m[9]
        and m[9] > m[10]
    ):
        return False

    pulses = [m[k] for k in PULSES]
    valleys = [m[k] for k in QUIET]

    if min(pulses) <= max(valleys):
        return False

    pulse_mean = sum(pulses) // 4
    valley_mean = sum(valleys) // len(valleys)

    if pulse_mean <= valley_mean:
        return False

    score = (
        (pulse_mean - valley_mean) * 255
    ) // pulse_mean

    return score >= threshold


def noise_windows(count=20000, seed=1090):
    rng = random.Random(seed)

    return [
        [rng.randint(80, 160) for _ in range(19)]
        for _ in range(count)
    ]


def noise_comparison():
    windows = noise_windows()

    legacy = sum(
        detect(w, 0) for w in windows
    )

    proposed = sum(
        proposed_detect(w, 0) for w in windows
    )

    return len(windows), legacy, proposed


class TestPreambleQuality(unittest.TestCase):

    def test_ideal_preamble(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        self.assertTrue(proposed_detect(samples, 80))

    def test_constant_background(self):
        self.assertFalse(
            proposed_detect([LOW] * 32, 0)
        )

    def test_missing_pulse(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        for offset in PULSES:
            damaged = samples.copy()
            damaged[80 + offset] = LOW

            self.assertFalse(
                proposed_detect(damaged, 80)
            )

    def test_quiet_period_interference(self):
        samples = [LOW] * 512
        inject_frame(samples, 80, FRAME)

        for offset in QUIET:
            damaged = samples.copy()
            damaged[80 + offset] = HIGH

            self.assertFalse(
                proposed_detect(damaged, 80)
            )

    def test_weak_signal(self):
        samples = [LOW] * 32

        for offset in PULSES:
            samples[offset] = 120

        self.assertTrue(
            proposed_detect(samples, 0, 28)
        )

    def test_threshold_response(self):
        samples = [LOW] * 32

        for offset in PULSES:
            samples[offset] = 120

        self.assertTrue(
            proposed_detect(samples, 0, 28)
        )

        self.assertFalse(
            proposed_detect(samples, 0, 64)
        )

    def test_random_noise_discrimination(self):
        count, legacy, proposed = noise_comparison()

        print(
            f"Noise windows={count}, "
            f"legacy={legacy}, proposed={proposed}"
        )

        self.assertGreater(legacy, 0)
        self.assertLess(proposed, legacy)

    def test_detector_bounds(self):
        self.assertFalse(
            proposed_detect([LOW] * 15, 0)
        )

        self.assertFalse(
            proposed_detect([LOW] * 32, -1)
        )


def report():
    count, legacy, proposed = noise_comparison()

    print("\n=== SYNTHETIC NOISE COMPARISON ===")
    print(f"Noise windows: {count}")
    print(f"Legacy false detections: {legacy}")
    print(f"Proposed false detections: {proposed}")

    print(f"Legacy detection rate: {100*legacy/count:.4f}%")
    print(f"Proposed detection rate: {100*proposed/count:.4f}%")

    if legacy:
        reduction = 100 * (legacy-proposed) / legacy
        print(f"False detection reduction: {reduction:.2f}%")

    print("\n=== THRESHOLD COMPARISON ===")

    windows = noise_windows()

    for threshold in (28, 40, 56, 64, 80, 96):
        false_hits = sum(
            proposed_detect(w, 0, threshold)
            for w in windows
        )

        print(
            f"Threshold={threshold:3d} "
            f"False detections={false_hits:5d}"
        )

    print("\n=== IDEAL WEAK SIGNAL COMPARISON ===")

    for level in (105, 110, 115, 120, 130, 150, 200):
        samples = [LOW] * 32

        for offset in PULSES:
            samples[offset] = level

        results = [
            "PASS" if proposed_detect(samples, 0, t)
            else "REJECT"
            for t in (28, 40, 56, 64, 80, 96)
        ]

        print(
            f"Pulse={level:3d} Background={LOW} "
            + " ".join(
                f"T{t}={r}"
                for t, r in zip(
                    (28, 40, 56, 64, 80, 96),
                    results
                )
            )
        )


if __name__ == "__main__":
    report()
