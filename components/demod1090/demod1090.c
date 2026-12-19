/**
 * @file    demod1090.c
 * @brief   1090ES Mode-S demodulator front end (plan S4.2) — Core-0 DSP.
 *
 * @details
 *   This is the real-time signal-processing stage of ADSBin. It pulls raw 8-bit
 *   I/Q blocks from usb_rtlsdr's ring, turns them into a magnitude envelope via
 *   a precomputed look-up table, hunts for the 8 µs Mode-S sync preamble,
 *   PPM-slices the bits that follow into a 56- or 112-bit candidate frame, and
 *   ships that frame BY VALUE to modes_decode. It does NO CRC, no DF parsing,
 *   no CPR — those live one stage downstream (plan S4.3).
 *
 *   WHY A LUT + CORRELATOR. At 2.4 Msps the magnitude of every sample would be
 *   a sqrt; precomputing all 65 536 (I,Q) results into a table turns the hot
 *   loop into a single load. The preamble detector and Manchester/PPM slicer
 *   are adapted from Salvatore Sanfilippo's (antirez) dump1090, whose BSD
 *   2-clause notice is reproduced below — but generalised so they work at our
 *   2.4 Msps rate (fractional samples-per-bit) rather than dump1090's classic
 *   2.0 Msps where one bit is exactly two samples.
 *
 *   REAL-TIME CONTRACT. This task runs on Core 0 alongside the USB ingest and
 *   MUST NEVER block: it pops the ring with a bounded timeout, and when the
 *   output queue is full it DROPS the candidate frame and bumps a counter
 *   instead of waiting. Every ring item is released the instant we finish
 *   reading it; we never retain the borrowed sample pointer.
 *
 *  ─────────────────────────────────────────────────────────────────────────
 *   Portions adapted from dump1090 by Salvatore Sanfilippo (antirez):
 *
 *   Copyright (c) 2012, Salvatore Sanfilippo <antirez@gmail.com>
 *   All rights reserved.
 *
 *   Redistribution and use in source and binary forms, with or without
 *   modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright notice,
 *       this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of the copyright holder nor the names of its
 *       contributors may be used to endorse or promote products derived from
 *       this software without specific prior written permission.
 *
 *   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 *   AND ANY EXPRESS OR IMPLIED WARRANTIES ARE DISCLAIMED. IN NO EVENT SHALL THE
 *   COPYRIGHT HOLDER BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 *   EXEMPLARY, OR CONSEQUENTIAL DAMAGES HOWEVER CAUSED AND ON ANY THEORY OF
 *   LIABILITY ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE.
 *  ─────────────────────────────────────────────────────────────────────────
 *
 * @copyright Novabox / ADSBin. Receive-only, experimental, non-certified.
 */

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "demod1090.h"
#include "demod1090_internal.h"
#include "demod1090_core.h"
#include "modes_crc.h"
#include "modes_validation.h"
#include "demod_stream.h"
#include "adsbin_types.h"
#include "adsbin_err.h"

/* Logging tag for this component. */
static const char *TAG = "demod1090";

/* The one and only demodulator instance. Zero-initialised => inited == false. */
static demod1090_ctx_t s_ctx;

/* RTL2832U offset-binary mid-scale. The dongle centres an "absolute zero" RF  */
/* sample near code 127.5 on both I and Q; we subtract it before computing power. */
#define DEMOD_DC_BIAS  127.5

/* How long the task waits on the ring before looping to re-check `running`.    */
/* Bounded so stop() is responsive; long enough that we rarely spin idle.       */
#define DEMOD_RING_WAIT_MS  20

/* ── Optional hot-path cycle profiler (OFF by default) ───────────────────────
 * Define DEMOD1090_PROFILE=1 (e.g. via a build flag) to log, once per second, the
 * average CPU cycles spent in block_to_magnitude() vs process_magnitude() per IQ
 * block. This is the measurement tool to decide whether the magnitude transform
 * is worth hand-vectorizing with the P4's PIE 128-bit SIMD: if process_magnitude
 * dwarfs block_to_magnitude (expected after the coarse pre-gate), SIMD on the
 * magnitude buys little and the effort belongs elsewhere. Reading the RISC-V
 * cycle CSR is a couple of instructions, so the probe is near-free even when on;
 * compiled out entirely when off. Never enable in a shipping build. */
#ifndef DEMOD1090_PROFILE
#define DEMOD1090_PROFILE 1
#endif

#if DEMOD1090_PROFILE
#include "esp_cpu.h"   /* esp_cpu_get_cycle_count() */
#include "esp_timer.h"
#endif

/* ═══════════════════════════════════════════════════════════════════════════
 *  Stats helpers — every counter touch goes through the mutex so get_stats and
 *  reset_stats see a coherent picture. The hot loop only ever *increments*, so
 *  contention is negligible (the readers are the slow status task).
 * ═══════════════════════════════════════════════════════════════════════════ */

/** @brief Take the stats lock (never from ISR; only task context here). */
static inline void stats_lock(void)
{
    if (s_ctx.stats_mux) {
        xSemaphoreTake(s_ctx.stats_mux, portMAX_DELAY);
    }
}

/** @brief Release the stats lock. */
static inline void stats_unlock(void)
{
    if (s_ctx.stats_mux) {
        xSemaphoreGive(s_ctx.stats_mux);
    }
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Magnitude LUT.
 *
 *  Build a 128×128 table mapping folded I/Q amplitudes to magnitude.
 *  We index it as lut[(folded_I << 7) | folded_Q]. The DC bias is removed first; the result
 *  is scaled so the largest achievable magnitude (a corner of the I/Q square)
 *  maps to ~65535, giving the correlation sums the widest dynamic range without
 *  overflowing a uint16 per sample.
 * ═══════════════════════════════════════════════════════════════════════════ */
static uint16_t mag_row[256];
static uint8_t mag_col[256];

static esp_err_t build_mag_lut(void)
{
    /* 32 KiB — allocate from internal RAM so the Core-0 hot loop never eats a */
    /* PSRAM cache miss on a per-sample lookup.                                 */
    s_ctx.mag_lut = (uint16_t *)heap_caps_malloc(DEMOD_MAG_LUT_SIZE * sizeof(uint16_t),
                                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_ctx.mag_lut) {
        ESP_LOGE(TAG, "mag LUT alloc failed (%u bytes)",
                 (unsigned)(DEMOD_MAG_LUT_SIZE * sizeof(uint16_t)));
        return ESP_ERR_NO_MEM;
    }

    /* The maximum centred magnitude: the farthest corner from the DC bias. We  */
    /* normalise against it so a strong burst sits near full-scale uint16.      */
    const double max_i = (255.0 - DEMOD_DC_BIAS);
    const double max_q = (255.0 - DEMOD_DC_BIAS);
    const double max_mag = sqrt(max_i * max_i + max_q * max_q);
    const double scale  = 65535.0 / max_mag;

    for (unsigned v=0;v<256u;++v) {
        unsigned folded=(v ^ ((v>>7)-1u)) & 127u;
        mag_row[v]=(uint16_t)(folded<<7);
        mag_col[v]=(uint8_t)folded;
    }
    /* Fill every (I,Q) combination once. This is the only sqrt-per-sample we   */
    /* will ever pay — the hot loop is pure table loads after this.             */
    for (int i = 0; i < 128; ++i) {
        const double fi = (double)i + 0.5; /* folded magnitude */
        for (int q = 0; q < 128; ++q) {
            const double fq = (double)q + 0.5;
            double m = sqrt(fi * fi + fq * fq) * scale;  /* scaled magnitude    */
            if (m > 65535.0) m = 65535.0;                /* clamp to uint16     */
            s_ctx.mag_lut[(i << 7) | q] = (uint16_t)(m + 0.5);
        }
    }
    return ESP_OK;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Magnitude conversion for one IQ block.
 *
 *  Walk the interleaved I,Q,I,Q… bytes and emit one magnitude per IQ pair into
 *  the reusable scratch buffer. The scratch is allocated once at init and reused across
 *  blocks so steady-state runs allocate nothing.
 *
 *  @return number of magnitude samples written, or 0 on alloc failure.
 * ═══════════════════════════════════════════════════════════════════════════ */
static uint32_t block_to_magnitude(const uint8_t *iq, uint32_t n_bytes)
{
    /* Each IQ pair (two bytes) yields exactly one magnitude sample. Odd tail   */
    /* bytes (should never happen) are ignored.                                 */
    const uint32_t n_samples = n_bytes >> 1;
    if (n_samples == 0) {
        return 0;
    }

    /* Fixed allocation at init; malformed/oversized blocks are rejected. */
    if ((n_bytes & 1u) || n_samples > DEMOD_MAX_IQ_PAIRS ||
        n_samples + DEMOD_STREAM_TAIL > s_ctx.mag_cap)
        return 0;

    /* The hot transform: two byte loads + one LUT load per output sample. The  */
    /* compiler unrolls this nicely; we keep locals to avoid repeated globals.  */
    const uint16_t *lut = s_ctx.mag_lut;
    uint16_t       *out = s_ctx.mag;
    const uint16_t *rows=mag_row;
    const uint8_t *cols=mag_col;
    uint32_t k=0;
    for(;k+4u<=n_samples;k+=4u,iq+=8u,out+=4u){
        out[0]=lut[rows[iq[0]]|cols[iq[1]]];
        out[1]=lut[rows[iq[2]]|cols[iq[3]]];
        out[2]=lut[rows[iq[4]]|cols[iq[5]]];
        out[3]=lut[rows[iq[6]]|cols[iq[7]]];
    }
    for(;k<n_samples;++k,iq+=2u,++out)
        *out=lut[rows[iq[0]]|cols[iq[1]]];
    return n_samples;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Preamble correlation.
 *
 *  The Mode-S preamble is four 0.5 µs pulses with leading edges at 0, 1, 3.5
 *  and 4.5 µs inside an 8 µs window. We score a candidate start index by
 *  comparing the energy in the four "pulse" slots against the energy in the
 *  guaranteed-quiet "valley" slots that separate them. A genuine preamble has
 *  high pulses and deep valleys; noise and continuous signals do not.
 *
 *  This is the dump1090 idea, but the slot centres are computed from the
 *  fractional samples-per-µs so it is correct at 2.4 Msps.
 *
 *  @param m      magnitude buffer
 *  @param n      number of valid magnitude samples
 *  @param start  candidate preamble start (sample index)
 *  @param out_score  0..255 correlation quality on success
 *  @param out_level  representative burst magnitude (proxy RSSI)
 *  @return true if @p start looks like a valid preamble.
 * ═══════════════════════════════════════════════════════════════════════════ */
static bool detect_preamble(const uint16_t *m, uint32_t n, uint32_t start,
                            uint8_t *out_score, uint16_t *out_level)
{
    return demod1090_core_detect_preamble(
        s_ctx.sample_rate_hz,
        s_ctx.fp_samples_per_us,
        m, n, start, out_score, out_level);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  PPM bit slicing.
 *
 *  After a valid preamble the data begins exactly 8 µs after `start`. Each bit
 *  is a 1 µs PPM symbol: more energy in the first half-bit than the second ⇒ 1,
 *  otherwise ⇒ 0. We advance the read position with a fixed-point phase
 *  accumulator so the half-bit sample points stay aligned across all 112 bits
 *  even though one bit is a non-integer 2.4 samples wide.
 *
 *  We always slice the full 112 bits if the buffer allows; the caller decides
 *  short vs long. Returns the number of bits actually sliced (≤ want_bits).
 * ═══════════════════════════════════════════════════════════════════════════ */
static int slice_bits(const uint16_t *m, uint32_t n, uint32_t start,
                      int want_bits, uint8_t *out_data)
{
    return demod1090_core_slice_bits(
        s_ctx.sample_rate_hz,
        s_ctx.fp_samples_per_us,
        m, n, start, want_bits, out_data);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Emit a candidate frame to the output queue (non-blocking, drop-on-full).
 * ═══════════════════════════════════════════════════════════════════════════ */
static void emit_frame(const uint8_t *data, int len_bytes, uint8_t score,
                       uint16_t level, int64_t rx_time_us,
                       uint64_t beast_ticks, bool beast_clock_valid)
{
    /* Assemble the POD frame on the stack; it is copied by value into the queue.*/
    modes_frame_t f;
    memset(&f, 0, sizeof(f));
    memcpy(f.data, data, (size_t)len_bytes);
    f.len_bytes      = (uint8_t)len_bytes;
    f.df             = (uint8_t)(data[0] >> 3);   /* precomputed downlink format */
    f.preamble_score = score;
    f.signal_level   = level;
    f.rx_time_us     = rx_time_us;
    f.beast_ticks    = beast_ticks;
    f.beast_clock_valid = beast_clock_valid;

    /* Non-blocking send: on Core 0 we MUST NOT wait. A full queue means
       modes_decode is behind, so we drop and count rather than stall ingest.   */
    if (xQueueSend(s_ctx.out_queue, &f, 0) == pdTRUE) {
        stats_lock();
        s_ctx.stats.frames_emitted++;
        if (len_bytes == MODES_SHORT_BYTES) s_ctx.stats.frames_56bit++;
        else                                s_ctx.stats.frames_112bit++;
        s_ctx.stats.last_signal_level = level;
        stats_unlock();
    } else {
        stats_lock();
        s_ctx.stats.queue_overflows++;
        stats_unlock();
    }
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Process one magnitude buffer end to end: scan for preambles, slice, emit.
 *
 *  @param m            magnitude samples for the block
 *  @param n            number of magnitude samples
 *  @param block_t_us   capture time of the block's first sample
 *  @param rate_hz      sample rate (to map a sample offset back to a timestamp)
 * ═══════════════════════════════════════════════════════════════════════════ */
static unsigned recovery_pressure; /* DSP-task owned, 0..2 */

static uint32_t process_magnitude(const uint16_t *m, uint32_t n,
                              int64_t block_t_us, uint32_t rate_hz,
                              uint64_t first_pair, bool sample_clock_valid,
                              uint64_t cal_first_ticks, uint32_t cal_rate_sps,
                              bool continuous)
{
    /* Magnitude samples spanned by a full preamble+long frame, by just the     */
    /* preamble, and by a short (56-bit) frame. Precomputed once and reused for  */
    /* both the per-hit skip distance and the scan-window limit below.           */
    const uint32_t full_span =
        (uint32_t)(DEMOD_FULL_FRAME_US * (double)rate_hz / 1e6) + 4;

    const uint32_t short_span =
        (uint32_t)((DEMOD_PREAMBLE_US + (double)MODES_SHORT_BITS * DEMOD_BIT_US)
                   * (double)rate_hz / 1e6) + 4;

    /* We only need room for the SHORTEST emittable frame to begin scanning at a */
    /* position. A long candidate that runs off the block tail is handled        */
    /* gracefully: slice_bits() bounds-checks and returns fewer bits, which we   */
    /* then classify as short or skip. Limiting the window to the long span      */
    /* instead would silently drop every short frame in the last ~110 µs of      */
    /* every block — a real recall loss on continuous air.                       */
    const bool carry_enabled =
        continuous && rate_hz == 2000000u;

    if (carry_enabled ? n < 240u : n <= short_span)
        return 0;

    /* Local counters batched so we touch the mutex once per block, not per hit.*/
    static modes_icao_cache_t icao_cache;
    uint64_t local_preambles = 0;
    uint64_t local_incomplete = 0;
    uint64_t local_unsupported = 0;
    uint64_t local_crc_failed = 0;
    uint64_t local_unknown_icao = 0;
    uint64_t local_validated = 0;
    uint64_t local_phase_recovered = 0;
    uint64_t local_fractional_attempted=0,local_fractional_recovered=0;
    uint64_t local_ap_weak_attempted=0,local_ap_weak_recovered=0;
    uint64_t local_ap_shadow=0,local_icao_shadow=0;
    uint64_t local_crc_recovered = 0;
    uint64_t local_reference_preambles = 0;
    uint64_t local_reference_valid = 0;
    uint64_t local_weak_recovered = 0;
    uint64_t local_df11_overlay = 0;
    uint32_t local_df[32] = {0};
    uint16_t unknown_df[32]={0},unknown_quality[4]={0},unknown_level[4]={0},unknown_symbol[4]={0};
    uint32_t local_header=0,local_noise_skip=0,local_df11_direct=0;
    uint16_t contrast_valid[4]={0},contrast_rejected[4]={0};

    /* Per-bit sample stride in microseconds, used to timestamp each frame at   */
    /* its true preamble position rather than the block start.                  */
    const double us_per_sample = 1e6 / (double)rate_hz;

    /* Scan window: leave room for at least a short frame after every candidate. */
    /* (Longer candidates that overrun the tail are truncated by slice_bits.)    */
    const uint32_t scan_end = carry_enabled
        ? n - 239u
        : n - short_span;

    /* At most one recovery attempt per 128 input samples. */
    unsigned shift=recovery_pressure;
    uint32_t phase_budget = (n / 128u) >> shift;
    uint32_t phase_checks = (n / 32u) >> shift;
    uint32_t reference_budget = (n / 256u) >> shift;
#if ADSBIN_FRACTIONAL_RETRY
    uint32_t fractional_budget=shift?0u:n/1024u;
#endif
    uint32_t repair_budget = (n / 128u) >> shift;
#if ADSBIN_SHADOW_RECOVERY
    uint32_t shadow_budget=shift?0u:n/1024u;
#endif
    uint32_t weak_budget = (n / 128u) >> shift;
#if ADSBIN_DF11_WEAK_RETRY
    uint32_t df11_budget=shift?0u:n/512u;
    weak_budget-=df11_budget;
#endif
#if ADSBIN_WEAK_ES_PRIORITY && ADSBIN_REFERENCE_RECOVERY
    uint32_t es_reserved = shift ? 0u : n / 512u;
#endif
#if ADSBIN_HEADER_RECOVERY
    uint32_t header_budget = (n / 512u) >> shift;
#endif
#if ADSBIN_REFERENCE_RECOVERY
    uint32_t advanced_budget = (n / 128u) >> shift;
#if ADSBIN_WEAK_ES_PRIORITY
    advanced_budget-=es_reserved;
#endif
    uint32_t split_budget = shift ? 0u : n / 512u;
    uint64_t local_advanced = 0, local_split = 0, local_split_valid = 0;
#endif
    uint32_t j = 0;
    while (j < scan_end) {

        uint8_t  score = 0;
        uint16_t level = 0;
        bool reference_hit = false;
#if ADSBIN_REFERENCE_RECOVERY
        bool split_hit = false;
#endif

        /*
         * Necessary condition of the 2 MS/s detector.
         * Never reject a candidate based on block-average power.
         */
        if (rate_hz == 2000000u &&
            (m[j] <= m[j+1u] || m[j+2u] <= m[j+1u] ||
             m[j+2u] <= m[j+3u] || m[j+7u] <= m[j+8u] ||
             m[j+9u] <= m[j+8u])) {
#if ADSBIN_REFERENCE_RECOVERY
            if (split_budget && m[j]>512u && m[j+1u]>512u &&
                m[j]>m[j+4u] && m[j+1u]>m[j+4u] && n-j>=240u &&
                (uint32_t)m[j]+m[j+1u] > 3u*(uint32_t)m[j+4u]+1024u &&
                (uint32_t)m[j+2u]+m[j+3u] > 3u*(uint32_t)m[j+5u]+1024u &&
                (uint32_t)m[j+7u]+m[j+8u] >= 3u*(uint32_t)m[j+4u]+1024u &&
                (uint32_t)m[j+9u]+m[j+10u] >= 3u*(uint32_t)m[j+4u]+1024u &&
                demod1090_core_split_preamble(m,n,j,&score,&level)) {
                --split_budget;
                ++local_split;
                split_hit=true;
            } else
#endif
            {
                ++j;
                continue;
            }
        }

        /* Full preamble correlation. On a miss, step one sample and keep hunting.*/
        if (
#if ADSBIN_REFERENCE_RECOVERY
            !split_hit &&
#endif
            !(rate_hz==2000000u ? demod1090_core_preamble_after_edges(m+j,&score,&level) :
              detect_preamble(m,n,j,&score,&level))) {
            /* Both detectors share the pulse gate above. */
            if (rate_hz != 2000000u || !reference_budget ||
                !demod1090_core_reference_after_edges(m+j,&score,&level)) {
                ++j;
                continue;
            }
            --reference_budget;
            ++local_reference_preambles;
            reference_hit = true;
        }

        /* Threshold the correlation quality against the configured minimum.    */
        if (score < s_ctx.preamble_threshold) {
            ++j;
            continue;
        }

        ++local_preambles;

        /* Timestamp this frame: block start plus the preamble's sample offset. */
        const int64_t rx_us = block_t_us + (rate_hz == 2000000u
            ? (int64_t)((j+1u)/2u)
            : (int64_t)((double)j * us_per_sample + 0.5));
        /* 12 MHz Beast time from preamble sample number (not USB callback).
         * Split division before multiplication to avoid long-uptime overflow. */
        const uint64_t sample = first_pair + j;
        uint64_t beast_ticks = (rate_hz == 2000000u
            ? sample * 6ULL
            : (sample / rate_hz) * 12000000ULL +
              ((sample % rate_hz) * 12000000ULL) / rate_hz) & 0xFFFFFFFFFFFFULL;
        bool clock_valid = sample_clock_valid;
#if defined(CONFIG_ADSBIN_MLAT_CALIBRATE_THROUGHPUT)
        /* Rate snapshot is from the exact IQ block used for decoding.
         * Until the first 10s calibration window completes, suppress ticks. */
        clock_valid = sample_clock_valid && cal_rate_sps != 0;
        if (clock_valid) {
            beast_ticks = (cal_first_ticks +
                ((uint64_t)j * 12000000ULL) / cal_rate_sps) & 0xFFFFFFFFFFFFULL;
        }
#else
        (void)cal_first_ticks;
        (void)cal_rate_sps;
#endif

        uint8_t data[MODES_LONG_BYTES];
        bool primary_valid=false;
#if ADSBIN_REFERENCE_PRIMARY
        if (rate_hz==2000000u && !recovery_pressure) {
            unsigned bits=0;
            uint16_t signal=0,weakest=0;
            if (demod1090_core_reference_slice(m,n,j,false,data,&bits,&signal,&weakest) &&
                bits==112u && (data[0]>>3)==17u &&
                adsbin_modes_crc_es_valid(data,14u)) {
                uint32_t addr=((uint32_t)data[1]<<16)|((uint32_t)data[2]<<8)|data[3];
                primary_valid=modes_icao_known(&icao_cache,addr,rx_us);
            }
        }
#endif
        int got = primary_valid ? 112 : slice_bits(m, n, j,
            rate_hz == 2000000u ? 5 : MODES_LONG_BITS, data);
        unsigned frame_len = got >= 5 ? modes_transport_length(data[0] >> 3) : 0u;
        unsigned hard_len=frame_len;
        uint32_t hard_sum=0;
        bool have_hard_sum=false;
        if (!primary_valid && frame_len && rate_hz == 2000000u){
            got=demod1090_core_slice_quality(m,n,j,frame_len*8u,data,&hard_sum);
            have_hard_sum=got==(int)(frame_len*8u);
        }
        unsigned failure = got < 5 ? 1u : !frame_len ? 2u :
            got < (int)(frame_len * 8u) ? 1u : 3u;
        uint32_t hard_syndrome=0;
        bool have_syndrome=failure==3u &&
            adsbin_modes_crc_syndrome(data,frame_len,&hard_syndrome);
        bool valid=have_syndrome &&
            modes_transport_validate_syndrome(&icao_cache,data,frame_len,rx_us,hard_syndrome);
        bool unknown_icao=!valid && have_syndrome &&
            modes_transport_unknown_icao_syndrome(&icao_cache,data,rx_us,hard_syndrome);
        unsigned initial_df=got>=5 ? data[0]>>3 : 0u;
        uint32_t header_sum=0,header_min=UINT32_MAX;
        unsigned header_bit=0;
        if(!valid && rate_hz==2000000u){
            for(unsigned b=0;b<5u;++b){
                const uint16_t *p=m+j+16u+2u*b;
                uint32_t d=p[0]>p[1]?p[0]-p[1]:p[1]-p[0];
                header_sum+=d;
                if(d<header_min){header_min=d;header_bit=b;}
            }
        }
        (void)header_bit;
        bool recovery_noise=false;
#if ADSBIN_RECOVERY_NOISE_GATE
        recovery_noise=rate_hz==2000000u && score<64u && header_sum<5u*256u;
#endif
        /* Full-frame contrast on failed complete hard slices. Never reject
         * already validated frames on contrast. */
        uint32_t frame_mean=UINT32_MAX;
        if(have_hard_sum)frame_mean=hard_sum/(hard_len*8u);
#if ADSBIN_FRAME_CONTRAST_GATE
        if(unknown_icao && initial_df!=11u && frame_mean<ADSBIN_CONTRAST_MIN)
            recovery_noise=true;
#endif
#if ADSBIN_PROGRESSIVE_RECOVERY
        if(unknown_icao && initial_df!=11u && header_sum<5u*ADSBIN_CONTRAST_MIN &&
           frame_mean<1275u)recovery_noise=true;
#endif
        if(recovery_noise)++local_noise_skip;

        /* A single phase retry per candidate, with a hard per-block budget.
         * Try the original length when known; otherwise try long only.
         * Never use corrected address parity to establish trust. */
        if (!valid && !recovery_noise && rate_hz == 2000000u && phase_budget && phase_checks) {
            --phase_checks;
            unsigned retry_len = frame_len == 7u ? 7u : 14u;
            uint8_t corrected[MODES_LONG_BYTES];
#if !ADSBIN_PHASE_BUDGET_ELIGIBLE
            --phase_budget;
#endif
            if (demod1090_core_phase_retry(m, n, j, retry_len * 8u, corrected)) {
#if ADSBIN_PHASE_BUDGET_ELIGIBLE
                --phase_budget;
#endif
                uint8_t retry_df = corrected[0] >> 3;
                if (((retry_len == 14u && (retry_df == 17u || retry_df == 18u)) ||
                     (retry_len == 7u && retry_df == 11u) ||
                     (retry_len == 14u && (retry_df==16u||retry_df==20u||retry_df==21u)) ||
                     (retry_len == 7u && (retry_df==0u||retry_df==4u||retry_df==5u))) &&
                    modes_transport_validate_recovered(&icao_cache, corrected, retry_len, rx_us)) {
                    memcpy(data, corrected, retry_len);
                    frame_len = retry_len;
                    valid = true;
                    ++local_phase_recovered;
                }
            }
        }
        /* Single-bit repair for DF17, including a damaged ICAO address.
         * Require a weak symbol and an independently known repaired address.
         * No DF correction, cache learning or timestamp changes. */
        if (!valid && failure == 3u && rate_hz == 2000000u &&
            frame_len == 14u && (data[0] >> 3) == 17u && repair_budget) {
            --repair_budget;
            if (have_syndrome) {
                int bit = adsbin_modes_crc_repair_position(hard_syndrome);
                if (bit >= 5) {
                    const uint16_t *p = m+j+16u+2u*(unsigned)bit;
                    uint32_t delta = p[0]>p[1] ? p[0]-p[1] : p[1]-p[0];
                    if (delta*4u <= level) {
                        uint8_t mask = (uint8_t)(1u<<(7u-((unsigned)bit&7u)));
                        data[(unsigned)bit>>3] ^= mask;
                        uint32_t repaired_addr = ((uint32_t)data[1]<<16) |
                            ((uint32_t)data[2]<<8) | data[3];
                        valid = modes_icao_known(&icao_cache, repaired_addr, rx_us) &&
                                adsbin_modes_crc_es_valid(data, 14u);
                        if (valid) ++local_crc_recovered;
                        else data[(unsigned)bit>>3] ^= mask;
                    }
                }
            }
        }
#if ADSBIN_AP_WEAK_RECOVERY
        if(!valid && have_syndrome && unknown_icao && rate_hz==2000000u &&
           frame_len==14u && (initial_df==20u||initial_df==21u) &&
           !recovery_pressure && repair_budget && frame_mean>=1275u){
            --repair_budget;
            ++local_ap_weak_attempted;
            uint32_t weakest=UINT32_MAX;
            unsigned bit=5u;
            for(unsigned k=5u;k<112u;++k){
                const uint16_t *p=m+j+16u+2u*k;
                uint32_t delta=p[0]>p[1]?p[0]-p[1]:p[1]-p[0];
                if(delta<weakest){weakest=delta;bit=k;}
            }
            if(weakest<256u && weakest*4u<=level &&
               modes_transport_repair_ap_weak(&icao_cache,data,14u,bit,rx_us)){
                valid=true;++local_crc_recovered;++local_ap_weak_recovered;
            }
        }
#endif
        /* Short DF11: try only the weakest address/parity symbol.
         * Known address and zero full parity required; no trust renewal. */
        if(!valid && failure==3u && frame_len==7u && (data[0]>>3)==11u &&
           rate_hz==2000000u && repair_budget){
            --repair_budget;
            unsigned bit=8u;
            uint32_t weakest=UINT32_MAX;
            for(unsigned b=8u;b<56u;++b){
                const uint16_t *p=m+j+16u+2u*b;
                uint32_t d=p[0]>p[1]?p[0]-p[1]:p[1]-p[0];
                if(d<weakest){weakest=d;bit=b;}
            }
            if(weakest<256u && weakest*4u<=level){
                uint8_t mask=(uint8_t)(1u<<(7u-(bit&7u)));
                data[bit>>3]^=mask;
                uint32_t addr=((uint32_t)data[1]<<16)|((uint32_t)data[2]<<8)|data[3];
                uint32_t crc;
                valid=modes_icao_known(&icao_cache,addr,rx_us) &&
                    adsbin_modes_crc_syndrome(data,7u,&crc) && crc==0u;
                if(valid)++local_crc_recovered;
                else data[bit>>3]^=mask;
            }
        }
#if ADSBIN_DF11_WEAK_RETRY
        if(!valid && have_syndrome && initial_df==11u && frame_len==7u &&
           rate_hz==2000000u && !recovery_pressure && df11_budget){
            --df11_budget;
            uint8_t retry[14];
            if(demod1090_core_weak_retry(m,n,j,56u,level,retry) &&
               (retry[0]>>3)==11u){
                uint32_t addr=((uint32_t)retry[1]<<16)|((uint32_t)retry[2]<<8)|retry[3];
                uint32_t crc;
                if(modes_icao_known(&icao_cache,addr,rx_us) &&
                   adsbin_modes_crc_syndrome(retry,7u,&crc) && crc==0u){
                    memcpy(data,retry,7u);valid=true;++local_weak_recovered;
                }
            }
        }
#endif
        /* Keep the previously verified single-bit recovery path first.
         * Weak-bit retry is a separate, bounded direct-parity fallback. */
        if (!valid && failure == 3u && rate_hz == 2000000u &&
            frame_len == 14u && (data[0] >> 3) == 17u && weak_budget) {
            uint32_t addr = ((uint32_t)data[1]<<16) |
                            ((uint32_t)data[2]<<8) | data[3];
            --weak_budget;
            uint8_t weak_data[MODES_LONG_BYTES];
            if (modes_icao_known(&icao_cache, addr, rx_us) &&
                demod1090_core_weak_retry(m, n, j, 112u, level, weak_data) &&
                memcmp(weak_data, data, 4u) == 0 &&
                adsbin_modes_crc_es_valid(weak_data, 14u)) {
                memcpy(data, weak_data, 14u);
                valid = true;
                ++local_weak_recovered;
            }
        }
#if ADSBIN_HEADER_RECOVERY
        if(!valid && rate_hz==2000000u && header_budget && !recovery_pressure &&
           n-j>=240u && header_min<256u && header_min*4u<=level &&
           header_sum>=1024u && score>=64u){
            unsigned alternate_df=initial_df^(1u<<(4u-header_bit));
            unsigned len=alternate_df==11u?7u:
                (alternate_df==17u||alternate_df==18u)?14u:0u;
            if(len){
                --header_budget;
                uint8_t alternate[14];
                if(slice_bits(m,n,j,(int)(len*8u),alternate)==(int)(len*8u)){
                    alternate[0]^=(uint8_t)(1u<<(7u-header_bit));
                    uint32_t crc,addr=((uint32_t)alternate[1]<<16)|
                        ((uint32_t)alternate[2]<<8)|alternate[3];
                    if((alternate[0]>>3)==alternate_df &&
                       modes_icao_known(&icao_cache,addr,rx_us) &&
                       adsbin_modes_crc_syndrome(alternate,len,&crc) && crc==0u){
                        memcpy(data,alternate,len);frame_len=len;valid=true;
                        ++local_header;
                    }
                }
            }
        }
#endif
#if ADSBIN_REFERENCE_RECOVERY
        /* Two reference-style attempts, only after the established decoder
         * fails. This preserves weak frames already accepted by that path.
         * No frame may bypass transport validation or CRC revalidation. */
        bool reserved_es=false;
#if ADSBIN_WEAK_ES_PRIORITY
        reserved_es=have_syndrome && (initial_df==17u||initial_df==11u) &&
            frame_mean>=768u && score>=64u && es_reserved;
#endif
        if (!valid && !recovery_noise && rate_hz==2000000u && (advanced_budget||reserved_es) &&
            n-j>=240u) {
#if ADSBIN_WEAK_ES_PRIORITY
            if(reserved_es)--es_reserved;
            else
#endif
            --advanced_budget;
            for (unsigned attempt=0;attempt<2u && !valid;++attempt) {
                uint8_t candidate[14];
                unsigned bits=0;
                uint16_t signal=0,weakest=UINT16_MAX;
                if (!demod1090_core_reference_slice(m,n,j,attempt!=0,
                    candidate,&bits,&signal,&weakest)) continue;
                unsigned len=bits/8u;
                unsigned df=candidate[0]>>3;
                if (modes_transport_validate_recovered(&icao_cache,candidate,len,rx_us)) {
                    valid=true;
                    if (attempt) ++local_phase_recovered;
                    else ++local_weak_recovered;
                } else if (len==14u && (df==17u || df==18u)) {
                    uint32_t syndrome;
                    if (adsbin_modes_crc_syndrome(candidate,len,&syndrome)) {
                        int bit=adsbin_modes_crc_repair_position(syndrome);
                        if (bit>=5) {
                            const uint16_t *p=m+j+16u+2u*(unsigned)bit;
                            uint32_t delta=p[0]>p[1] ? p[0]-p[1] : p[1]-p[0];
                            uint8_t mask=(uint8_t)(1u<<(7u-((unsigned)bit&7u)));
                            candidate[(unsigned)bit>>3]^=mask;
                            uint32_t addr=((uint32_t)candidate[1]<<16)|
                                ((uint32_t)candidate[2]<<8)|candidate[3];
                            /* Relax to half the preamble level for known
                             * DF17; unknown DF17/DF18 only payload/parity,
                             * weakest symbol and strong frame-wide contrast.
                             * Repaired frames never establish ICAO trust. */
                            bool known=df==17u && modes_icao_known(&icao_cache,addr,rx_us);
                            bool confidence=(known && delta*2u<=level) ||
                                (bit>=32 && (unsigned)bit==weakest &&
                                 delta<256u && signal>=2550u);
                            if (confidence && adsbin_modes_crc_es_valid(candidate,len)) {
                                valid=true;
                                ++local_crc_recovered;
                            }
                        }
                    }
                }
                if (valid) {
                    memcpy(data,candidate,len);
                    frame_len=len;
                    ++local_advanced;
                }
            }
        }
#endif
#if ADSBIN_FRACTIONAL_RETRY
        if(!valid && have_syndrome && rate_hz==2000000u && fractional_budget &&
           (initial_df==11u||initial_df==17u) && frame_mean>=768u && score>=64u &&
           modes_icao_known(&icao_cache,((uint32_t)data[1]<<16)|((uint32_t)data[2]<<8)|data[3],rx_us)){
            --fractional_budget;
            ++local_fractional_attempted;
            uint8_t candidate[14];
            for(unsigned dir=0;dir<2u&&!valid;++dir){
                if(!demod1090_core_fractional_slice(m,n,j,frame_len*8u,dir!=0,candidate))continue;
                uint32_t addr=((uint32_t)candidate[1]<<16)|((uint32_t)candidate[2]<<8)|candidate[3],crc;
                if((candidate[0]>>3)==initial_df && modes_icao_known(&icao_cache,addr,rx_us) &&
                   adsbin_modes_crc_syndrome(candidate,frame_len,&crc)&&crc==0u){
                    memcpy(data,candidate,frame_len);valid=true;++local_phase_recovered;++local_fractional_recovered;
                }
            }
        }
#endif
#if ADSBIN_TWO_BIT_RECOVERY
        if (!valid && failure==3u && frame_len==14u && (data[0]>>3)==17u &&
            rate_hz==2000000u && !recovery_pressure && repair_budget) {
            --repair_budget;
            uint32_t addr=((uint32_t)data[1]<<16)|((uint32_t)data[2]<<8)|data[3];
            if (modes_icao_known(&icao_cache,addr,rx_us)) {
                unsigned first=112u,second=112u;
                uint32_t best=UINT32_MAX,next=UINT32_MAX,sum=0;
                for(unsigned b=0;b<112u;++b){
                    const uint16_t *p=m+j+16u+2u*b;
                    uint32_t d=p[0]>p[1]?p[0]-p[1]:p[1]-p[0];
                    sum+=d;
                    if(b<32u)continue;
                    if(d<best){next=best;second=first;best=d;first=b;}
                    else if(d<next){next=d;second=b;}
                }
                if(first<112u && second<112u && next<256u &&
                   next*4u<=level && sum>=112u*2550u){
                    uint8_t a=(uint8_t)(1u<<(7u-(first&7u)));
                    uint8_t b=(uint8_t)(1u<<(7u-(second&7u)));
                    data[first>>3]^=a; data[second>>3]^=b;
                    if(adsbin_modes_crc_es_valid(data,14u)){
                        valid=true;++local_crc_recovered;
                    }else{data[first>>3]^=a;data[second>>3]^=b;}
                }
            }
        }
#endif
        if (!valid) {
#if ADSBIN_SHADOW_RECOVERY
            if(have_syndrome && unknown_icao && rate_hz==2000000u && frame_mean>=1275u && !recovery_pressure){
                unsigned df=initial_df;
                if(df==0u||df==4u||df==5u||df==16u||df==20u||df==21u){
                    if(modes_icao_known_for(&icao_cache,hard_syndrome,rx_us,MODES_ICAO_SHADOW_TTL_US))++local_icao_shadow;
                }
                if(shadow_budget && frame_len==14u && (df==20u||df==21u)){
                    --shadow_budget;++local_ap_weak_attempted;
                    unsigned bit=5u;uint32_t weakest=UINT32_MAX;
                    for(unsigned k=5u;k<112u;++k){
                        const uint16_t *p=m+j+16u+2u*k;
                        uint32_t delta=p[0]>p[1]?p[0]-p[1]:p[1]-p[0];
                        if(delta<weakest){weakest=delta;bit=k;}
                    }
                    if(weakest<256u && weakest*4u<=level){
                        uint8_t trial[14];memcpy(trial,data,14u);
                        if(modes_transport_repair_ap_weak(&icao_cache,trial,14u,bit,rx_us))++local_ap_shadow;
                    }
                }
            }
#endif
            if (failure == 1u) ++local_incomplete;
            else if (failure == 2u) ++local_unsupported;
            else {
                ++local_crc_failed;
                if(frame_mean!=UINT32_MAX)++contrast_rejected[frame_mean<256u?0u:frame_mean<768u?1u:frame_mean<1275u?2u:3u];
                if(unknown_icao){
                    ++local_unknown_icao;
                    ++unknown_df[initial_df];
                    ++unknown_quality[score>>6];
                    ++unknown_level[level<1024u?0u:level<4096u?1u:level<16384u?2u:3u];
                    uint32_t mean=header_sum/5u;
                    ++unknown_symbol[mean<256u?0u:mean<1275u?1u:mean<4096u?2u:3u];
                }
            }
            ++j;
            continue;
        }

        ++local_validated;
        if(rate_hz==2000000u && n-j>=16u+16u*frame_len){
            uint32_t sum=hard_sum,bits=frame_len*8u;
            if(!have_hard_sum || frame_len!=hard_len){
                sum=0;
                for(unsigned bit=0;bit<bits;++bit){
                    const uint16_t *p=m+j+16u+2u*bit;
                    sum+=p[0]>p[1]?p[0]-p[1]:p[1]-p[0];
                }
            }
            uint32_t mean=sum/bits;
            ++contrast_valid[mean<256u?0u:mean<768u?1u:mean<1275u?2u:3u];
        }
#if ADSBIN_REFERENCE_RECOVERY
        if (split_hit) ++local_split_valid;
#endif
        ++local_df[data[0] >> 3];
        if (reference_hit) ++local_reference_valid;
        if ((data[0] >> 3) == 11u) {
            uint32_t syndrome;
            if (adsbin_modes_crc_syndrome(data, 7u, &syndrome)){
                if(syndrome)++local_df11_overlay;
                else ++local_df11_direct;
            }
        }

        emit_frame(data, (int)frame_len, score, level,
                   rx_us, beast_ticks, clock_valid);

        /*
         * Advance exactly past a validated frame at 2 MS/s.
         * Retain the conservative geometry for other sample rates.
         */
        j += (rate_hz == 2000000u)
            ? (16u + frame_len * 16u)
            : (frame_len == MODES_SHORT_BYTES
                ? short_span : full_span);
    }

    /* Fold the per-block preamble tally into the shared stats once.            */
    if (local_preambles) {
        stats_lock();
        s_ctx.stats.preambles_detected += local_preambles;
        s_ctx.stats.candidates_incomplete += local_incomplete;
        s_ctx.stats.candidates_unsupported_df += local_unsupported;
        s_ctx.stats.candidates_crc_failed += local_crc_failed;
        s_ctx.stats.candidates_unknown_icao += local_unknown_icao;
        s_ctx.stats.frames_validated += local_validated;
        s_ctx.stats.phase_recovered += local_phase_recovered;
        s_ctx.stats.fractional_attempted+=local_fractional_attempted;
        s_ctx.stats.fractional_recovered+=local_fractional_recovered;
        s_ctx.stats.ap_weak_attempted+=local_ap_weak_attempted;
        s_ctx.stats.ap_weak_recovered+=local_ap_weak_recovered;
        s_ctx.stats.ap_shadow_matches+=local_ap_shadow;
        s_ctx.stats.icao_shadow_matches+=local_icao_shadow;
        s_ctx.stats.crc_recovered += local_crc_recovered;
        s_ctx.stats.reference_preambles += local_reference_preambles;
        s_ctx.stats.reference_valid += local_reference_valid;
        s_ctx.stats.weak_recovered += local_weak_recovered;
        s_ctx.stats.df11_overlay += local_df11_overlay;
#if ADSBIN_REFERENCE_RECOVERY
        s_ctx.stats.advanced_recovered += local_advanced;
        s_ctx.stats.split_candidates += local_split;
        s_ctx.stats.split_recovered += local_split_valid;
#endif
        s_ctx.stats.header_recovered+=local_header;
        s_ctx.stats.noise_recovery_skipped+=local_noise_skip;
        s_ctx.stats.df11_direct+=local_df11_direct;
        for (unsigned df=0; df<32u; ++df){
            s_ctx.stats.validated_df[df] += local_df[df];
            s_ctx.stats.unknown_df[df] += unknown_df[df];
        }
        for(unsigned k=0;k<4u;++k){
            s_ctx.stats.unknown_quality[k]+=unknown_quality[k];
            s_ctx.stats.unknown_level[k]+=unknown_level[k];
            s_ctx.stats.unknown_symbol[k]+=unknown_symbol[k];
            s_ctx.stats.frame_contrast_valid[k]+=contrast_valid[k];
            s_ctx.stats.frame_contrast_rejected[k]+=contrast_rejected[k];
        }
        stats_unlock();
    }
    return j;
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  The Core-0 demod task.
 *
 *  Loops: pop an IQ block (bounded wait), magnitude-convert it, scan it, then
 *  IMMEDIATELY return the ring item. Never blocks on output. Exits cleanly when
 *  demod1090_stop() clears `running`.
 * ═══════════════════════════════════════════════════════════════════════════ */
static void demod_task(void *arg)
{
    (void)arg;
    demod_stream_t stream_state = {0};
    s_ctx.task_alive = true;
#if DEMOD1090_PROFILE
    unsigned pressured_blocks=0, high_blocks=0;
#endif
    ESP_LOGI(TAG, "demod task up on core %d", (int)xPortGetCoreID());

    while (s_ctx.running) {

        /* Pop the next ring item. RingbufferReturnItem must follow on success.*/
        size_t item_size = 0;
        void  *item = xRingbufferReceive(s_ctx.iq_ring, &item_size,
                                         pdMS_TO_TICKS(DEMOD_RING_WAIT_MS));
        if (!item) {
            /* Timed out with no data — loop to re-check `running`. Not an error.*/
            continue;
        }

        /* The ring item IS an iq_block_t whose .samples points just past it in */
        /* the same allocation (per the usb_rtlsdr contract).                   */
        const iq_block_t *blk = (const iq_block_t *)item;
        const uint8_t *samples = blk->samples;
        const uint32_t n_bytes = blk->n_bytes;
        const int64_t  t_cap   = blk->t_capture_us;
        const uint32_t blk_seq = blk->seq;
        /* Metadata must be copied before recycling the borrowed IQ ring item. */
        /* Clock validity latches false, so it cannot signal a second gap. */
        if (blk->stream_gap) demod_stream_reset(&stream_state);
        const uint64_t first_pair = blk->sample_index;
        const bool sample_clock_valid = blk->sample_clock_valid;
        const uint64_t cal_first_ticks = blk->cal_beast_ticks;
        const uint32_t cal_rate_sps = blk->cal_rate_sps;

        /* Detect a sequence gap: usb_rtlsdr bumps seq monotonically, so a jump */
        /* greater than 1 means it dropped block(s) into the ring overflow.     */
        /* Track that as iq_blocks_dropped on our side too. State lives in the  */
        /* context (not function statics) so a stop()/start() cycle starts fresh*/
        /* and never reports a phantom gap across the restart boundary.         */
        uint64_t dropped = 0;
        if (s_ctx.have_seq) {
            uint32_t distance = blk_seq - s_ctx.last_seq;
            if (distance > 1u && distance < 0x80000000u)
                dropped = distance - 1u;
        }
        s_ctx.last_seq = blk_seq;
        s_ctx.have_seq = true;

        /* Convert to magnitude. On alloc failure we still must return the item.*/
#if DEMOD1090_PROFILE
        uint32_t prof_c0 = esp_cpu_get_cycle_count();
#endif
        uint32_t n_samples = 0;
        if (samples && n_bytes >= 2) {
            n_samples = block_to_magnitude(samples, n_bytes);
        }
#if DEMOD1090_PROFILE
        uint32_t prof_c1 = esp_cpu_get_cycle_count();
#endif

        /* Return the ring item NOW — we have copied everything we need into the*/
        /* scratch magnitude buffer and never retain the borrowed samples.      */
        vRingbufferReturnItem(s_ctx.iq_ring, item);
        size_t free_item = xRingbufferGetCurFreeSize(s_ctx.iq_ring);
        recovery_pressure = free_item < 32768u ? 2u : free_item < 65536u ? 1u : 0u;
#if DEMOD1090_PROFILE
        if(recovery_pressure)++pressured_blocks;
        if(recovery_pressure==2u)++high_blocks;
#endif

        /* Roll the consumed/dropped/sample counters in one locked section.     */
        stats_lock();
        s_ctx.stats.iq_blocks_consumed++;
        s_ctx.stats.iq_blocks_dropped += dropped;
        s_ctx.stats.samples_processed += n_samples;
        stats_unlock();

        /* Run the detector over the magnitude envelope (lock-free hot path).   */
#if DEMOD1090_PROFILE
        uint32_t prof_c2 = esp_cpu_get_cycle_count();
#endif
        if (n_samples) {
#if !defined(CONFIG_ADSBIN_MLAT_CALIBRATE_THROUGHPUT)
            if (s_ctx.sample_rate_hz == 2000000u) {
                if (!demod_stream_contiguous(
                        &stream_state, blk_seq,
                        first_pair, sample_clock_valid)) {
                    demod_stream_reset(&stream_state);
                }

                const uint32_t prefix = stream_state.count;
                uint64_t origin_pair = first_pair;
                int64_t origin_us = t_cap;

                if (prefix) {
                    memmove(s_ctx.mag + prefix, s_ctx.mag,
                            n_samples * sizeof(uint16_t));
                    memcpy(s_ctx.mag, stream_state.samples,
                           prefix * sizeof(uint16_t));

                    origin_pair -= prefix;
                    origin_us = stream_state.first_us;
                }

                const uint32_t total = prefix + n_samples;

                const uint32_t consumed = process_magnitude(
                    s_ctx.mag, total, origin_us,
                    s_ctx.sample_rate_hz, origin_pair,
                    sample_clock_valid, 0, 0, true);

                demod_stream_save(
                    &stream_state, s_ctx.mag, total,
                    consumed, blk_seq, origin_pair,
                    origin_us, sample_clock_valid);
            } else
#endif
            {
                demod_stream_reset(&stream_state);
                process_magnitude(
                    s_ctx.mag, n_samples, t_cap,
                    s_ctx.sample_rate_hz, first_pair,
                    sample_clock_valid,
                    cal_first_ticks, cal_rate_sps, false);
            }
        } else {
            demod_stream_reset(&stream_state);
        }
#if DEMOD1090_PROFILE
        uint32_t prof_c3 = esp_cpu_get_cycle_count();
        /* Publish numeric totals only. Reporting belongs to Core 1. */
        static unsigned profile_count;
        static uint64_t mag_cycles,scan_cycles;
        mag_cycles+=(uint32_t)(prof_c1-prof_c0);
        scan_cycles+=(uint32_t)(prof_c3-prof_c2);
        if(++profile_count>=128u){
            unsigned watermark=(unsigned)uxTaskGetStackHighWaterMark(NULL);
            stats_lock();
            s_ctx.stats.profile_mag_cycles+=mag_cycles;
            s_ctx.stats.profile_scan_cycles+=scan_cycles;
            s_ctx.stats.profile_blocks+=profile_count;
            s_ctx.stats.pressure_blocks+=pressured_blocks;
            s_ctx.stats.pressure_high_blocks+=high_blocks;
            s_ctx.stats.stack_free_bytes=watermark;
            stats_unlock();
            profile_count=0;mag_cycles=0;scan_cycles=0;
            pressured_blocks=0;high_blocks=0;
        }
#endif
    }

    /* Clean exit: signal the joiner and self-delete.                          */
    ESP_LOGI(TAG, "demod task exiting");
    s_ctx.task_alive = false;
    s_ctx.task = NULL;
    vTaskDelete(NULL);
}

/* ═══════════════════════════════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════════════════════════════ */

esp_err_t demod1090_init(const demod1090_config_t *cfg)
{
    /* Reject double-init; deinit first if you want fresh config.              */
    if (s_ctx.inited) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Start from a clean slate so a previous failed init leaves no debris.    */
    memset(&s_ctx, 0, sizeof(s_ctx));

    /* Resolve configuration, applying documented defaults for zeroed fields.  */
    s_ctx.sample_rate_hz     = (cfg && cfg->sample_rate_hz)   ? cfg->sample_rate_hz
                                                              : ADSB_SAMPLE_RATE_HZ;
    s_ctx.task_core_id       = (cfg) ? cfg->task_core_id      : ADSBIN_CORE_DSP;
    s_ctx.task_priority      = (cfg && cfg->task_priority)    ? cfg->task_priority
                                                              : DEMOD_DEFAULT_PRIORITY;
    s_ctx.task_stack_size    = (cfg && cfg->task_stack_size)  ? cfg->task_stack_size
                                                              : DEMOD_DEFAULT_STACK;
    s_ctx.preamble_threshold = (cfg && cfg->preamble_threshold) ? cfg->preamble_threshold
                                                                : DEMOD_DEFAULT_PREAMBLE;

    /* Validate the sample rate: we need at least ~2 samples per µs to recover  */
    /* the 0.5 µs half-bit PPM symbols at all.                                  */
    if (s_ctx.sample_rate_hz < 2000000u) {
        ESP_LOGE(TAG, "sample rate %u too low for PPM (need >= 2 Msps)",
                 (unsigned)s_ctx.sample_rate_hz);
        return ESP_ERR_INVALID_ARG;
    }

    /* Precompute the DSP geometry: samples-per-µs in 32.32 fixed point and a   */
    /* rounded integer copy for coarse span math.                              */
    const double sp_us = (double)s_ctx.sample_rate_hz / 1e6;
    s_ctx.fp_samples_per_us = (uint64_t)(sp_us * (double)DEMOD_FP_ONE);

    /* Stats mutex first so any later failure path can still be torn down.      */
    s_ctx.stats_mux = xSemaphoreCreateMutex();
    if (!s_ctx.stats_mux) {
        ESP_LOGE(TAG, "stats mutex alloc failed");
        return ESP_ERR_NO_MEM;
    }

    /* Build the 32 KiB magnitude LUT.                                          */
    esp_err_t err = build_mag_lut();
    if (err != ESP_OK) {
        vSemaphoreDelete(s_ctx.stats_mux);
        s_ctx.stats_mux = NULL;
        return err;
    }

    s_ctx.mag_cap = DEMOD_MAX_IQ_PAIRS + DEMOD_STREAM_TAIL;
    s_ctx.mag = heap_caps_malloc(s_ctx.mag_cap * sizeof(uint16_t),
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_ctx.mag) {
        heap_caps_free(s_ctx.mag_lut);
        s_ctx.mag_lut = NULL;
        s_ctx.mag_cap = 0;
        vSemaphoreDelete(s_ctx.stats_mux);
        s_ctx.stats_mux = NULL;
        return ESP_ERR_NO_MEM;
    }

    /* Counters start clean.                                                    */
    memset(&s_ctx.stats, 0, sizeof(s_ctx.stats));

    s_ctx.inited = true;
    ESP_LOGI(TAG, "init ok: %u sps, %.3f samples/us, threshold %u",
             (unsigned)s_ctx.sample_rate_hz, sp_us,
             (unsigned)s_ctx.preamble_threshold);
    return ESP_OK;
}

esp_err_t demod1090_start(RingbufHandle_t iq_ring, QueueHandle_t out_frame_queue)
{
    /* Must be initialised, have valid handles, and not already running.        */
    if (!s_ctx.inited || !iq_ring || !out_frame_queue) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_ctx.running || s_ctx.task) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Stash the borrowed IPC handles (owned by usb_rtlsdr / main respectively).*/
    s_ctx.iq_ring   = iq_ring;
    s_ctx.out_queue = out_frame_queue;
    s_ctx.running   = true;

    /* Reset ring-sequence tracking so the first block of this run never looks  */
    /* like it followed a gap.                                                  */
    s_ctx.last_seq  = 0;
    s_ctx.have_seq  = false;

    /* Pin the task to the configured core. We are the producer of frames and a */
    /* hard-real-time consumer of IQ, so we live on ADSBIN_CORE_DSP in prod.    */
    BaseType_t ok = xTaskCreatePinnedToCore(
        demod_task, "demod1090",
        s_ctx.task_stack_size,
        NULL, s_ctx.task_priority, &s_ctx.task,
        s_ctx.task_core_id);

    if (ok != pdPASS) {
        /* Roll back so a retry is clean.                                       */
        s_ctx.running   = false;
        s_ctx.iq_ring   = NULL;
        s_ctx.out_queue = NULL;
        s_ctx.task      = NULL;
        ESP_LOGE(TAG, "task create failed");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "started (core %u, prio %u, stack %u)",
             (unsigned)s_ctx.task_core_id, (unsigned)s_ctx.task_priority,
             (unsigned)s_ctx.task_stack_size);
    return ESP_OK;
}

esp_err_t demod1090_stop(void)
{
    /* Nothing running ⇒ trivially stopped.                                     */
    if (!s_ctx.running && !s_ctx.task) {
        return ESP_OK;
    }

    /* Ask the task to drain and exit, then wait for it to actually leave its   */
    /* loop. The task self-deletes and clears task_alive on the way out.        */
    s_ctx.running = false;

    /* Bounded join: poll task_alive. The task wakes at least every            */
    /* DEMOD_RING_WAIT_MS, so this resolves quickly without a join primitive.   */
    const TickType_t poll = pdMS_TO_TICKS(2);
    int guard = 0;
    while (s_ctx.task_alive && guard++ < 2000 /* ~4 s ceiling */) {
        vTaskDelay(poll);
    }

    s_ctx.iq_ring   = NULL;
    s_ctx.out_queue = NULL;
    s_ctx.task      = NULL;

    ESP_LOGI(TAG, "stopped");
    return ESP_OK;
}

void demod1090_deinit(void)
{
    /* Always stop the task first so nothing touches the buffers we free.       */
    if (s_ctx.running || s_ctx.task) {
        (void)demod1090_stop();
    }

    /* Release the magnitude scratch and LUT.                                   */
    if (s_ctx.mag) {
        heap_caps_free(s_ctx.mag);
        s_ctx.mag     = NULL;
        s_ctx.mag_cap = 0;
    }
    if (s_ctx.mag_lut) {
        heap_caps_free(s_ctx.mag_lut);
        s_ctx.mag_lut = NULL;
    }

    /* Tear down the stats mutex last.                                          */
    if (s_ctx.stats_mux) {
        vSemaphoreDelete(s_ctx.stats_mux);
        s_ctx.stats_mux = NULL;
    }

    s_ctx.inited = false;
    ESP_LOGI(TAG, "deinit complete");
}

void demod1090_get_stats(demod1090_stats_t *out)
{
    if (!out) {
        return;
    }
    /* Coherent snapshot under the same lock the hot loop uses to mutate.       */
    stats_lock();
    *out = s_ctx.stats;
    stats_unlock();
}

void demod1090_reset_stats(void)
{
    stats_lock();
    memset(&s_ctx.stats, 0, sizeof(s_ctx.stats));
    stats_unlock();
}
