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
#include "modes_validation.h"
#include "demod_stream.h"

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
        uint64_t candidates_unknown_icao;
        uint64_t frames_validated;
        uint64_t phase_recovered;
        uint64_t crc_recovered;
        uint64_t reference_preambles;
        uint64_t reference_valid;
        uint64_t weak_recovered;
        uint64_t df11_overlay;
        uint64_t advanced_recovered;
        uint64_t split_candidates;
        uint64_t split_recovered;
        uint64_t unknown_df[32];
        uint64_t unknown_quality[4];
        uint64_t unknown_level[4];
        uint64_t unknown_symbol[4];
        uint64_t header_recovered;
        uint64_t noise_recovery_skipped;
        uint64_t df11_direct;
        uint64_t frame_contrast_valid[4];
        uint64_t frame_contrast_rejected[4];
        uint64_t validated_df[32];
    } stats;
} s_ctx = {
    .sample_rate_hz = 2000000,
    .fp_samples_per_us = 2ULL << 32,
    .preamble_threshold = 28
};

static const uint8_t fixture[14] = {
    FIXTURE_BYTES
};

static unsigned recovery_pressure;
static uint64_t sliced_bits;
static unsigned emitted;
static unsigned invalid;
static unsigned recovered;
static unsigned last_length;
static uint8_t last_frame[14];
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
    sliced_bits += (unsigned)bits;
    return demod1090_core_slice_bits(
        s_ctx.sample_rate_hz,
        s_ctx.fp_samples_per_us,
        m, n, start, bits, data);
}

static int test_slice_quality(const uint16_t *m,uint32_t n,uint32_t start,
    unsigned bits,uint8_t *data,uint32_t *sum)
{
    sliced_bits+=bits;
    return demod1090_core_slice_quality(m,n,start,bits,data,sum);
}
#define demod1090_core_slice_quality test_slice_quality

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

    last_length = (unsigned)len_bytes;
    memcpy(last_frame, data, (size_t)len_bytes);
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
    sliced_bits = 0;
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
        clock_valid, 0, 0, false);
}


static void stream_feed(
    demod_stream_t *s,
    const uint16_t *m,
    uint32_t n,
    uint32_t seq,
    uint64_t pair,
    bool valid)
{
    uint16_t joined[2048];

    if (!demod_stream_contiguous(s, seq, pair, valid))
        demod_stream_reset(s);

    const uint32_t prefix = s->count;

    if (prefix + n > 2048u)
        exit(2);

    memcpy(joined, s->samples,
           prefix * sizeof(uint16_t));

    memcpy(joined + prefix, m,
           n * sizeof(uint16_t));

    uint64_t origin = pair - prefix;

    int64_t us = prefix
        ? s->first_us
        : (int64_t)(origin / 2u);

    uint32_t total = prefix + n;

    uint32_t consumed = process_magnitude(
        joined, total, us, 2000000u,
        origin, valid, 0, 0, true);

    demod_stream_save(
        s, joined, total, consumed,
        seq, origin, us, valid);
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
    unsupported[0] = 6u << 3;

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

    require(s_ctx.stats.preambles_detected >= 156 && s_ctx.stats.preambles_detected <= 1000,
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

    require(rejected >= 56 && rejected <= 900,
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


    /*
     * Validate the policy independently using a fresh cache.
     * Parity construction uses the shared syndrome primitive;
     * independent polynomial CRC tests are run separately.
     */
    static modes_icao_cache_t policy_cache;
    const uint32_t address = 0xABC123u;

    uint8_t candidate[14] = {0};
    uint32_t residue;

    const uint8_t ap_formats[] = {0, 4, 5, 16, 20, 21};

    require(!modes_icao_known(&policy_cache, address, 1000),
            "Empty ICAO cache");

    for (unsigned i = 0; i < sizeof(ap_formats); i++) {
        memset(candidate, 0, sizeof(candidate));

        candidate[0] = ap_formats[i] << 3;
        candidate[1] = 0x12;
        candidate[2] = 0x34;

        unsigned len = modes_transport_length(ap_formats[i]);

        require(adsbin_modes_crc_syndrome(
                    candidate, len, &residue),
                "AP syndrome calculation");

        residue ^= address;

        candidate[len-3] = (uint8_t)(residue >> 16);
        candidate[len-2] = (uint8_t)(residue >> 8);
        candidate[len-1] = (uint8_t)residue;

        require(!modes_transport_validate(
                    &policy_cache, candidate, len, 1000),
                "Unknown AP address rejected");

        require(modes_transport_validate(
                    &policy_cache, fixture, 14, 1000),
                "DF17 establishes ICAO trust");

        require(modes_transport_validate(
                    &policy_cache, candidate, len, 2000),
                "Known AP address accepted");

        require(!modes_transport_validate(
                    &policy_cache, candidate, len,
                    1000 + MODES_ICAO_TTL_US),
                "Expired AP address rejected");

        require(!modes_transport_validate(
                    &policy_cache, candidate, len, 999),
                "Backward time rejected");

        candidate[2] ^= 1;

        require(!modes_transport_validate(
                    &policy_cache, candidate, len, 2000),
                "Corrupted AP frame rejected");

        memset(&policy_cache, 0, sizeof(policy_cache));
    }

    /* Conservative DF11 direct-parity acceptance. */
    memset(candidate, 0, sizeof(candidate));

    candidate[0] = 11u << 3;
    candidate[1] = 0xAB;
    candidate[2] = 0xC1;
    candidate[3] = 0x23;

    require(adsbin_modes_crc_syndrome(candidate, 7, &residue),
            "DF11 parity generation");

    candidate[4] = (uint8_t)(residue >> 16);
    candidate[5] = (uint8_t)(residue >> 8);
    candidate[6] = (uint8_t)residue;

    require(modes_transport_validate(
                &policy_cache, candidate, 7, 1000),
            "DF11 zero syndrome accepted");

    require(modes_icao_known(&policy_cache, address, 1000),
            "DF11 establishes ICAO trust");

    candidate[6] ^= 1;

    require(modes_transport_validate(
                &policy_cache, candidate, 7, 2000),
            "DF11 known-aircraft overlay accepted");
    require(!modes_transport_validate(
                &policy_cache, candidate, 7, 1000+MODES_ICAO_TTL_US),
            "DF11 overlay does not renew trust");
    modes_icao_cache_t empty_cache = {0};
    require(!modes_transport_validate(
                &empty_cache, candidate, 7, 2000),
            "DF11 unknown-aircraft overlay rejected");
    candidate[6] ^= 0x80u;
    require(!modes_transport_validate(
                &policy_cache, candidate, 7, 2000),
            "DF11 out-of-range overlay rejected");
    candidate[6] ^= 0x80u;

    candidate[6] ^= 1;

    /* Exercise a real short-frame scanner emission. */
    background(m, 1024);
    inject(m, 80, candidate);

    reset_results();
    run_scan(m, 1024, true);

    require(emitted == 1 && last_length == 7,
            "DF11 short frame emitted");

    require(memcmp(last_frame, candidate, 7) == 0,
            "Short-frame payload integrity");

    require(ticks[0] == 6000480ULL,
            "Short-frame timestamp integrity");

    /* Exercise a short DF4 address-parity frame. */
    memset(candidate, 0, sizeof(candidate));

    candidate[0] = 4u << 3;
    candidate[1] = 0x12;
    candidate[2] = 0x34;

    require(adsbin_modes_crc_syndrome(candidate, 7, &residue),
            "DF4 parity generation");

    residue ^= address;

    candidate[4] = (uint8_t)(residue >> 16);
    candidate[5] = (uint8_t)(residue >> 8);
    candidate[6] = (uint8_t)residue;

    background(m, 1024);
    inject(m, 80, candidate);

    reset_results();
    run_scan(m, 1024, true);

    require(emitted == 1 && last_length == 7,
            "Known-address DF4 emitted");

    require(memcmp(last_frame, candidate, 7) == 0,
            "DF4 payload integrity");

    require(ticks[0] == 6000480ULL,
            "DF4 timestamp integrity");

    puts("Additional Mode S validation: PASS");


    /*
     * Split one long frame at every possible internal
     * sample boundary. Every split must recover exactly
     * one frame with the same absolute Beast timestamp.
     */
    background(m, 1024);
    inject(m, 80, fixture);

    bool boundary_ok = true;

    for (unsigned split = 1; split < 240; split++) {

        demod_stream_t s = {0};
        const unsigned cut = 80 + split;

        reset_results();

        stream_feed(&s, m, cut,
                    1, 1000000, true);

        stream_feed(&s, m + cut, 1024 - cut,
                    2, 1000000 + cut, true);

        if (emitted != 1 || recovered != 1 ||
            invalid != 0 || ticks[0] != 6000480ULL ||
            !clocks[0]) {
            printf("Boundary failure at split %u\n", split);
            boundary_ok = false;
            break;
        }
    }

    require(boundary_ok,
            "All 239 long-frame split positions");

    /* A discontinuity must never manufacture a frame. */

    for (unsigned mode = 0; mode < 3; mode++) {

        demod_stream_t s = {0};

        reset_results();

        stream_feed(&s, m, 200,
                    1, 1000000, true);

        stream_feed(
            &s, m + 200, 824,
            mode == 0 ? 3 : 2,
            mode == 1 ? 1000201 : 1000200,
            mode == 2 ? false : true);

        require(emitted == 0,
                "Discontinuous boundary rejected");
    }

    /* Several small contiguous chunks. */

    demod_stream_t fragmented = {0};

    reset_results();

    for (unsigned pos = 0, seq = 1;
         pos < 1024;
         pos += 64, seq++) {

        stream_feed(
            &fragmented, m + pos, 64,
            seq, 1000000 + pos, true);
    }

    require(emitted == 1 && recovered == 1,
            "Multiple small contiguous blocks");

    require(ticks[0] == 6000480ULL,
            "Fragmented frame timestamp");

    /* Consecutive frames must not be emitted twice. */

    background(m, 1024);
    inject(m, 80, fixture);
    inject(m, 320, fixture);

    demod_stream_t consecutive = {0};
    reset_results();

    for (unsigned pos = 0, seq = 1;
         pos < 1024;
         pos += 128, seq++) {

        stream_feed(
            &consecutive, m + pos, 128,
            seq, 1000000 + pos, true);
    }

    require(emitted == 2 && recovered == 2,
            "No duplicate boundary emissions");

    require(ticks[1] - ticks[0] == 1440,
            "Continuous timestamp spacing");

    /* Weak frame in an otherwise high-power block.
     * The former block-average gate could reject it.
     */

    for (unsigned i = 0; i < 1024; i++)
        m[i] = 20000;

    inject(m, 80, fixture);

    reset_results();
    run_scan(m, 1024, true);

    require(emitted == 1 && recovered == 1,
            "Weak frame in high-mean block");

    require(ticks[0] == 6000480ULL,
            "Weak-frame timestamp integrity");

    puts("Continuous stream regression: PASS");

    /* A directional leakage retry must be deterministic and non-mutating. */
    background(m, 1024);
    inject(m, 80, fixture);
    m[83] = m[90] = 420;
    uint16_t before[1024];
    memcpy(before, m, sizeof(m));
    uint8_t recovered_phase[14];
    require(demod1090_core_phase_retry(m, 1024, 80, 112, recovered_phase),
            "Directional phase correction attempted");
    require(memcmp(before, m, sizeof(m)) == 0,
            "Phase correction preserves stream");
    require(memcmp(recovered_phase, fixture, 14) == 0,
            "Phase corrected payload integrity");
    require(!demod1090_core_phase_retry(m, 200, 80, 112, recovered_phase),
            "Phase retry bounds");
    require(!demod1090_core_phase_retry(m, 1024, 80, 55, recovered_phase),
            "Phase retry invalid length");

    /* Unsupported DF 31 must cost only the five-bit header slice.
     * Measure requested bits rather than host wall-clock time. */
    background(m, 1024);
    uint8_t unsupported_workload[14];
    memcpy(unsupported_workload, fixture, 14);
    unsupported_workload[0] |= 0xF8u;
    inject(m, 80, unsupported_workload);
    reset_results();
    run_scan(m, 1024, true);
    require(emitted == 0 &&
            s_ctx.stats.candidates_unsupported_df >= 1,
            "Early unsupported_workload DF rejection");
    require(sliced_bits <=
            5u*s_ctx.stats.preambles_detected+
            112u*(s_ctx.stats.preambles_detected-
                  s_ctx.stats.candidates_unsupported_df),
            "Bounded unsupported_workload DF slice work");
    printf("Unsupported DF workload: %llu requested bits\n",
           (unsigned long long)sliced_bits);

    /* Verify the entire generated syndrome table independently. */
    for (unsigned bit=5; bit<112; ++bit) {
        uint8_t altered[14];
        memcpy(altered, fixture, 14);
        altered[bit>>3] ^= (uint8_t)(1u<<(7u-(bit&7u)));
        uint32_t residue;
        require(adsbin_modes_crc_syndrome(altered, 14, &residue) &&
                adsbin_modes_crc_repair_position(residue) == (int)bit,
                "Single-bit syndrome mapping");
    }

    /* First learn a valid address; then invert one weak payload bit. */
    background(m, 1024);
    inject(m, 80, fixture);
    inject(m, 320, fixture);
    unsigned weak = 320u+16u+2u*40u;
    bool original = (fixture[5]&0x80u)!=0;
    m[weak] = original ? 480 : 520;
    m[weak+1] = original ? 520 : 480;
    reset_results();
    run_scan(m, 1024, true);
    require(emitted == 2 && recovered == 2 &&
            s_ctx.stats.crc_recovered == 1,
            "Known-aircraft weak single-bit recovery");
    require(ticks[1]-ticks[0] == 1440,
            "Repaired frame timestamp integrity");

    /* Unequal pulse levels and ringing at the end of the preamble. */
    background(m, 1024);
    inject(m, 80, fixture);
    m[95] = 1100;
    reset_results();
    run_scan(m, 1024, true);
    require(emitted == 1 && recovered == 1 &&
            s_ctx.stats.reference_preambles >= 1 &&
            s_ctx.stats.reference_valid == 1,
            "Reference preamble recovery");
    require(ticks[0] == 6000480ULL, "Reference preamble timestamp");

    /* Two weak errors in a run of identical bits: one-bit repair cannot
     * resolve them, but previous-bit slicing can recover the run. */
    background(m, 1024);
    inject(m, 80, fixture);
    inject(m, 320, fixture);
    unsigned run_bit=0;
    for (unsigned b=33; b<111; ++b) {
        unsigned a=(fixture[(b-1u)>>3]>>(7u-((b-1u)&7u)))&1u;
        unsigned z=(fixture[b>>3]>>(7u-(b&7u)))&1u;
        unsigned k=(fixture[(b+1u)>>3]>>(7u-((b+1u)&7u)))&1u;
        if (a==z && z==k) { run_bit=b; break; }
    }
    require(run_bit != 0u, "Synthetic repeated-bit run");
    for (unsigned b=run_bit; b<run_bit+2u; ++b) {
        unsigned idx=320u+16u+2u*b;
        bool one=(fixture[b>>3]>>(7u-(b&7u)))&1u;
        m[idx]=one ? 490 : 510;
        m[idx+1u]=one ? 510 : 490;
    }
    reset_results();
    run_scan(m, 1024, true);
    require(emitted==2 && recovered==2 &&
            s_ctx.stats.weak_recovered==1,
            "Weak-bit fallback recovers repeated symbols");
    require(ticks[1]-ticks[0]==1440, "Weak retry timestamp");

    /* A single weak ICAO bit can be recovered only to a known address. */
    background(m, 1024);
    inject(m, 80, fixture);
    inject(m, 320, fixture);
    unsigned address_bit = 12u;
    unsigned address_sample = 320u+16u+2u*address_bit;
    bool address_one = (fixture[address_bit>>3]>>(7u-(address_bit&7u)))&1u;
    m[address_sample] = address_one ? 490 : 510;
    m[address_sample+1u] = address_one ? 510 : 490;
    reset_results();
    run_scan(m, 1024, true);
    require(emitted==2 && recovered==2 && s_ctx.stats.crc_recovered==1,
            "Weak ICAO bit recovery");
    require(s_ctx.stats.validated_df[17]==2, "DF17 count");
    require(ticks[1]-ticks[0]==1440, "Address repair timestamp");

    /* Reference-style slicing with full-scale synthetic symbols. */
    background(m, 1024);
    inject(m, 80, fixture);
    for (unsigned k=0;k<240u;++k) m[80u+k]*=20u;
    uint8_t ref_data[14];
    unsigned ref_bits=0;
    uint16_t ref_signal=0, ref_weak=0;
    require(demod1090_core_reference_slice(m,1024,80,false,
                ref_data,&ref_bits,&ref_signal,&ref_weak),
            "Reference high-contrast frame");
    require(ref_bits==112u && memcmp(ref_data,fixture,14)==0,
            "Reference payload and length");
    require(!demod1090_core_reference_slice(m,200,80,true,
                ref_data,&ref_bits,&ref_signal,&ref_weak),
            "Reference phase bounds");
    background(m,1024);
    require(!demod1090_core_reference_slice(m,1024,80,false,
                ref_data,&ref_bits,&ref_signal,&ref_weak),
            "Reference noise rejection");

    background(m,1024);
    inject(m,80,fixture);
    recovery_pressure=2;
    reset_results();
    run_scan(m,1024,true);
    require(emitted==1 && recovered==1,"Clean frame under recovery pressure");
    recovery_pressure=0;
    static modes_icao_cache_t collision_cache;
    uint32_t collision_a=0xABC123u, collision_b=collision_a+1u;
    while(modes_icao_slot(collision_a)!=modes_icao_slot(collision_b))++collision_b;
    modes_icao_learn(&collision_cache,collision_a,1000);
    modes_icao_learn(&collision_cache,collision_b,1001);
    require(modes_icao_known(&collision_cache,collision_a,1002) &&
            modes_icao_known(&collision_cache,collision_b,1002),"ICAO collision retention");
#if ADSBIN_HEADER_RECOVERY
    background(m,1024);
    inject(m,80,fixture);
    inject(m,400,fixture);
    for(unsigned k=0;k<240u;++k){m[80+k]*=10u;m[400+k]*=10u;}
    /* invert DF bit 0 (17 -> 1), with low contrast */
    m[416]=1000;m[417]=1001;
    reset_results();
    run_scan(m,1024,true);
    require(recovered==2 && emitted==2,"Weak DF header recovery");
#endif
    background(m,1024);
    inject(m,80,fixture);
    uint8_t quality_bytes[14];
    uint32_t quality_sum=0;
    require(demod1090_core_slice_quality(m,1024,80,112,quality_bytes,&quality_sum)==112 &&
            quality_sum==112u*900u && memcmp(quality_bytes,fixture,14)==0,
            "Fused slicer exact payload and contrast");
    require(demod1090_core_slice_quality(m,100,80,112,quality_bytes,&quality_sum)==2 &&
            quality_sum==1800u,"Fused slicer truncated bounds");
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
        r"^static uint32_t process_magnitude\(.*?^\}",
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

        for opt, recovery, primary, two in (
            ("-O0","0","0","0"),("-O2","0","0","0"),
            ("-O0","1","0","0"),("-O2","1","0","0"),
            ("-O2","1","1","0"),("-O2","1","0","1")):

            binary = work / (
                "scanner.exe" if os.name == "nt"
                else "scanner"
            )

            print("\n=== SCANNER " + opt + " ===",
                  flush=True)

            subprocess.run([
                gcc, "-std=c11", opt, "-DADSBIN_REFERENCE_RECOVERY="+recovery,
                "-DADSBIN_REFERENCE_PRIMARY="+primary,"-DADSBIN_TWO_BIT_RECOVERY="+two,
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
