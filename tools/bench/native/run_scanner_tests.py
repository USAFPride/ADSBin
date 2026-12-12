"""End-to-end regression of the actual ADSBin scanner."""

import os
import re
import sys
import shutil
import tempfile
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
DEMOD = ROOT / "components/demod1090"
COMMON = ROOT / "components/common"

sys.path.insert(0, str(ROOT / "tools/bench/tests"))

from test_demod_baseline import FRAME
from test_demod_combined import make_corpus

PREFIX = r"""
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demod1090_core.h"
#include "modes_crc.h"

#define MODES_SHORT_BITS 56
#define MODES_LONG_BITS 112
#define MODES_SHORT_BYTES 7
#define MODES_LONG_BYTES 14
#define DEMOD_FULL_FRAME_US \
    (DEMOD_PREAMBLE_US + MODES_LONG_BITS * DEMOD_BIT_US)

static struct {
    uint32_t sample_rate_hz;
    uint64_t fp_samples_per_us;
    uint8_t preamble_threshold;
    struct {
        uint64_t preambles_detected;
        uint64_t candidates_incomplete;
        uint64_t candidates_unsupported_df;
        uint64_t candidates_crc_failed;
        uint64_t frames_validated;
    } stats;
} s_ctx = {
    .sample_rate_hz = 2000000,
    .fp_samples_per_us = 2ULL << 32,
    .preamble_threshold = 28
};

static const uint8_t fixture[14] = {
    FIXTURE_BYTES
};

static unsigned emitted;
static unsigned invalid;
static unsigned recovered;
static uint64_t ticks[1024];
static bool clocks[1024];
static int64_t receive_times[1024];

static void stats_lock(void) {}
static void stats_unlock(void) {}

static bool detect_preamble(
    const uint16_t *m, uint32_t n,
    uint32_t start, uint8_t *score,
    uint16_t *level)
{
    return demod1090_core_detect_preamble(
        s_ctx.sample_rate_hz,
        s_ctx.fp_samples_per_us,
        m, n, start, score, level);
}

static int slice_bits(
    const uint16_t *m, uint32_t n,
    uint32_t start, int bits, uint8_t *data)
{
    return demod1090_core_slice_bits(
        s_ctx.sample_rate_hz,
        s_ctx.fp_samples_per_us,
        m, n, start, bits, data);
}

static void emit_frame(
    const uint8_t *data, int len_bytes,
    uint8_t score, uint16_t level,
    int64_t rx_time_us, uint64_t beast_ticks,
    bool clock_valid)
{
    (void)score;
    (void)level;

    if (emitted >= 1024u)
        exit(2);

    ticks[emitted] = beast_ticks;
    clocks[emitted] = clock_valid;
    receive_times[emitted] = rx_time_us;
    emitted++;

    if (!adsbin_modes_crc_es_valid(data, len_bytes))
        invalid++;

    if (len_bytes == 14 &&
        memcmp(data, fixture, 14) == 0)
        recovered++;
}

static void reset_results(void)
{
    emitted = 0;
    invalid = 0;
    recovered = 0;
    memset(&s_ctx.stats, 0, sizeof(s_ctx.stats));
}

static void require(bool condition, const char *name)
{
    printf("%s: %s\n", name,
           condition ? "PASS" : "FAIL");
    if (!condition)
        exit(1);
}
"""

TESTS = r"""
#include "corpus.h"

static void background(uint16_t *m, size_t n)
{
    for (size_t i = 0; i < n; i++)
        m[i] = 100;
}

static void inject(
    uint16_t *m, unsigned start,
    const uint8_t *frame)
{
    const unsigned pulses[] = {0, 2, 7, 9};

    for (unsigned i = 0; i < 240; i++)
        m[start + i] = 100;

    for (unsigned i = 0; i < 4; i++)
        m[start + pulses[i]] = 1000;

    unsigned pos = start + 16;

    for (unsigned byte = 0; byte < 14; byte++) {
        for (int bit = 7; bit >= 0; bit--) {
            bool value = (frame[byte] >> bit) & 1;
            m[pos++] = value ? 1000 : 100;
            m[pos++] = value ? 100 : 1000;
        }
    }
}

static void run_scan(
    const uint16_t *samples, uint32_t count,
    bool clock_valid)
{
    process_magnitude(
        samples, count,
        1000000, 2000000, 1000000,
        clock_valid, 0, 0);
}

int main(void)
{
    uint16_t m[1024];

    background(m, 1024);
    reset_results();
    run_scan(m, 1024, true);
    require(emitted == 0, "Constant background");

    inject(m, 80, fixture);
    reset_results();
    run_scan(m, 1024, true);

    require(emitted == 1 && recovered == 1,
            "Clean frame recovery");

    require(ticks[0] == 6000480ULL,
            "Physical Beast timestamp");

    require(receive_times[0] == 1000040,
            "Receive timestamp");

    require(clocks[0], "Valid clock propagation");

    reset_results();
    run_scan(m, 1024, false);

    require(recovered == 1 && !clocks[0],
            "Invalid clock propagation");

    m[0] = m[2] = m[7] = m[9] = 1000;

    reset_results();
    run_scan(m, 1024, true);

    require(recovered == 1 && emitted == 1 &&
            s_ctx.stats.preambles_detected >= 2,
            "False-preamble masking corrected");

    uint8_t damaged[14];
    memcpy(damaged, fixture, 14);
    damaged[5] ^= 1;

    background(m, 1024);
    inject(m, 80, damaged);

    reset_results();
    run_scan(m, 1024, true);

    require(emitted == 0, "CRC-invalid rejection");

    require(s_ctx.stats.candidates_crc_failed >= 1,
            "CRC rejection counter");

    background(m, 1024);
    inject(m, 80, fixture);
    inject(m, 320, fixture);

    reset_results();
    run_scan(m, 1024, true);

    require(emitted == 2 && recovered == 2,
            "Consecutive valid frames");

    require(ticks[1] - ticks[0] == 1440,
            "Consecutive timestamp spacing");

    background(m, 1024);
    inject(m, 80, fixture);

    reset_results();
    run_scan(m, 250, true);

    require(emitted == 0,
            "Truncated frame rejection");

    require(s_ctx.stats.candidates_incomplete >= 1,
            "Incomplete candidate counter");

    /* Unsupported frame with a genuine preamble. */
    uint8_t unsupported[14];
    memcpy(unsupported, fixture, 14);
    unsupported[0] = 4u << 3;

    background(m, 1024);
    inject(m, 80, unsupported);

    reset_results();
    run_scan(m, 1024, true);

    require(emitted == 0,
            "Unsupported DF rejection");

    require(s_ctx.stats.candidates_unsupported_df >= 1,
            "Unsupported DF counter");

    reset_results();

    run_scan(corpus,
        sizeof(corpus) / sizeof(corpus[0]), true);

    printf("Corpus preambles: %llu\n",
        (unsigned long long)s_ctx.stats.preambles_detected);

    printf("Corpus recovered: %u\n", recovered);
    printf("Corpus emitted: %u\n", emitted);
    printf("Invalid emitted: %u\n", invalid);

    require(recovered == 100 && emitted == 100,
            "Full corpus recovery");

    require(invalid == 0,
            "No invalid emitted frames");

    require(s_ctx.stats.preambles_detected == 156,
            "Expected candidate count");

    printf("Incomplete candidates: %llu\n",
        (unsigned long long)s_ctx.stats.candidates_incomplete);

    printf("Unsupported candidates: %llu\n",
        (unsigned long long)s_ctx.stats.candidates_unsupported_df);

    printf("CRC-failed candidates: %llu\n",
        (unsigned long long)s_ctx.stats.candidates_crc_failed);

    printf("Validated frames: %llu\n",
        (unsigned long long)s_ctx.stats.frames_validated);

    uint64_t rejected =
        s_ctx.stats.candidates_incomplete +
        s_ctx.stats.candidates_unsupported_df +
        s_ctx.stats.candidates_crc_failed;

    require(rejected == 56,
            "Rejected candidate total");

    require(s_ctx.stats.frames_validated == 100,
            "Validated frame total");

    require(
        s_ctx.stats.preambles_detected ==
        rejected + s_ctx.stats.frames_validated,
        "Candidate accounting invariant");

    require(s_ctx.stats.frames_validated == emitted,
            "Validated/emitted accounting");

    bool timestamps_ok = true;

    for (unsigned i = 0; i < 100; i++) {
        if (ticks[i] !=
            (1000000ULL + expected_starts[i]) * 6ULL)
            timestamps_ok = false;
    }

    require(timestamps_ok,
            "All 100 corpus timestamps");

    puts("Scanner regression: PASS");

    return 0;
}
"""


def main():

    gcc = os.environ.get("ADSBIN_HOST_CC")

    if not gcc and os.name == "nt":
        candidate = Path(r"C:\msys64\ucrt64\bin\gcc.exe")
        if candidate.exists():
            gcc = str(candidate)

    gcc = gcc or shutil.which("gcc")
    assert gcc, "Native GCC unavailable"

    env = os.environ.copy()
    env["PATH"] = (
        str(Path(gcc).resolve().parent)
        + os.pathsep + env["PATH"]
    )

    source = (DEMOD / "demod1090.c").read_text(
        encoding="utf-8"
    )

    match = re.search(
        r"^static void process_magnitude\(.*?^\}",
        source, re.MULTILINE | re.DOTALL
    )

    assert match, "Scanner function not found"

    samples, expected = make_corpus()

    starts = [
        int(x[0]) if isinstance(x, (list, tuple))
        else int(x)
        for x in expected
    ]

    assert len(starts) == 100

    prefix = PREFIX.replace(
        "FIXTURE_BYTES",
        ", ".join(f"0x{x:02x}" for x in FRAME)
    )

    with tempfile.TemporaryDirectory() as directory:

        work = Path(directory)

        rows = [
            ", ".join(str(v) for v in samples[i:i+32])
            for i in range(0, len(samples), 32)
        ]

        (work / "corpus.h").write_text(
            "static const uint16_t corpus[] = {\n"
            + ",\n".join(rows)
            + "\n};\n"
            + "static const uint32_t expected_starts[] = {\n"
            + ", ".join(str(v) for v in starts)
            + "\n};\n",
            encoding="ascii"
        )

        test = work / "scanner_test.c"

        test.write_text(
            prefix + "\n" + match.group(0)
            + "\n" + TESTS,
            encoding="utf-8"
        )

        for opt in ("-O0", "-O2"):

            binary = work / (
                "scanner.exe" if os.name == "nt"
                else "scanner"
            )

            print("\n=== SCANNER " + opt + " ===",
                  flush=True)

            subprocess.run([
                gcc, "-std=c11", opt,
                "-Wall", "-Wextra", "-Werror",
                "-I", str(DEMOD),
                "-I", str(COMMON / "include"),
                str(test),
                str(DEMOD / "demod1090_core.c"),
                str(COMMON / "modes_crc.c"),
                "-o", str(binary)
            ], env=env, check=True)

            subprocess.run(
                [str(binary)], env=env, check=True
            )

    print("\nAll scanner regression tests passed.")


if __name__ == "__main__":
    main()
