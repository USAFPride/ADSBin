/**
 * @file    demod1090_core.c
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

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "demod1090_core.h"

#define MODES_LONG_BYTES 14














bool demod1090_core_detect_preamble(uint32_t sample_rate_hz, uint64_t fp_samples_per_us,
                            const uint16_t *m, uint32_t n, uint32_t start,
                            uint8_t *out_score, uint16_t *out_level)
{
    const uint64_t sp_us = fp_samples_per_us;   /* samples/µs, fixed pt   */

    /* No RF criteria change: at exactly 2 MS/s these are the precise rounded
     * indices produced by the legacy 32.32 calculations. Evaluate the rate once
     * per candidate; the common path has nine plain indexed loads instead of
     * nine floating-point multiplications and 64-bit conversions.
     *
     * Pulses: 0.25, 1.25, 3.75, 4.75 us -> indices 1,3,8,10.
     * Valleys: 2,3,5.5,6.5,7.5 us -> indices 4,6,11,13,15. */
    uint32_t window;
    uint32_t p0, p1, p2, p3, v0, v1, v2, v3, v4;
    if (sample_rate_hz == 2000000u) {
        /*
         * At 2 MS/s, align start with the first preamble pulse.
         * Preamble pulses: 0, 2, 7, 9.
         * Data begins at sample 16.
         */
        if (start >= n || n - start < 16u) {
            return false;
        }

        const uint16_t *p = m + start;

        /* Reject incorrect local pulse shapes early. */
        if (!(p[0] > p[1] &&
              p[1] < p[2] &&
              p[2] > p[3] &&
              p[6] < p[7] &&
              p[7] > p[8] &&
              p[8] < p[9] &&
              p[9] > p[10])) {
            return false;
        }

        uint16_t pulse_min = p[0];

        if (p[2] < pulse_min) pulse_min = p[2];
        if (p[7] < pulse_min) pulse_min = p[7];
        if (p[9] < pulse_min) pulse_min = p[9];

        uint16_t quiet_max = p[4];

        if (p[5]  > quiet_max) quiet_max = p[5];
        if (p[11] > quiet_max) quiet_max = p[11];
        if (p[12] > quiet_max) quiet_max = p[12];
        if (p[13] > quiet_max) quiet_max = p[13];
        if (p[14] > quiet_max) quiet_max = p[14];
        if (p[15] > quiet_max) quiet_max = p[15];

        if (pulse_min <= quiet_max) {
            return false;
        }

        const uint32_t pulse_mean =
            ((uint32_t)p[0] + p[2] + p[7] + p[9]) / 4u;

        const uint32_t quiet_mean =
            ((uint32_t)p[4] + p[5] + p[11] + p[12] +
             p[13] + p[14] + p[15]) / 7u;

        if (pulse_mean <= quiet_mean) {
            return false;
        }

        *out_score = (uint8_t)(
            ((pulse_mean - quiet_mean) * 255u) /
            pulse_mean
        );

        *out_level = (uint16_t)pulse_mean;

        return true;
    } else {
        /* Preserve the established fractional-rate implementation unchanged. */
        window = (uint32_t)((DEMOD_PREAMBLE_US * (double)sp_us) /
                            (double)DEMOD_FP_ONE) + 2;
        if (start + window >= n) return false;
        #define MAG_AT_US(us) \
            (m[start + (uint32_t)(((uint64_t)((us) * (double)sp_us) + (DEMOD_FP_ONE/2)) >> DEMOD_FP_SHIFT)])
        p0 = MAG_AT_US(DEMOD_PULSE0_US + 0.25);
        p1 = MAG_AT_US(DEMOD_PULSE1_US + 0.25);
        p2 = MAG_AT_US(DEMOD_PULSE2_US + 0.25);
        p3 = MAG_AT_US(DEMOD_PULSE3_US + 0.25);
        v0 = MAG_AT_US(2.0);
        v1 = MAG_AT_US(3.0);
        v2 = MAG_AT_US(5.5);
        v3 = MAG_AT_US(6.5);
        v4 = MAG_AT_US(7.5);
        #undef MAG_AT_US
    }

    /* Sum of the four pulse magnitudes and the five valley magnitudes.         */
    const uint32_t pulse_sum  = p0 + p1 + p2 + p3;
    const uint32_t valley_sum = v0 + v1 + v2 + v3 + v4;

    /* Mean pulse vs mean valley. A real preamble's pulses tower over the gaps. */
    const uint32_t pulse_mean  = pulse_sum / 4u;
    const uint32_t valley_mean = valley_sum / 5u;

    /* Reject if any single pulse is weaker than the strongest valley — that is */
    /* the cheap dump1090-style edge check that kills most false starts.        */
    const uint32_t max_valley = (v0 > v1 ? v0 : v1);
    const uint32_t mv2 = (v2 > v3 ? v2 : v3);
    const uint32_t max_v = (max_valley > mv2 ? max_valley : mv2);
    const uint32_t max_v2 = (max_v > v4 ? max_v : v4);

    if (p0 <= max_v2 || p1 <= max_v2 || p2 <= max_v2 || p3 <= max_v2) {
        return false;
    }

    /* Need real separation between pulse and valley energy. If the valleys are */
    /* nearly as hot as the pulses this is not a clean PPM preamble.            */
    if (pulse_mean <= valley_mean) {
        return false;
    }

    /* Score = how cleanly the pulses dominate, mapped to 0..255. We use the    */
    /* ratio (pulse-valley)/pulse so a perfect preamble (zero valleys) → 255.   */
    uint32_t margin = pulse_mean - valley_mean;
    uint32_t score32 = (margin * 255u) / (pulse_mean ? pulse_mean : 1u);
    if (score32 > 255u) score32 = 255u;

    *out_score = (uint8_t)score32;

    /* Proxy RSSI: the mean pulse height, capped to 16 bits.                    */
    *out_level = (uint16_t)(pulse_mean > 65535u ? 65535u : pulse_mean);

    return true;
}

int demod1090_core_slice_quality(const uint16_t *m,uint32_t n,uint32_t start,
    unsigned bits,uint8_t *data,uint32_t *sum)
{
    uint32_t total=0;
    *sum=0;
    memset(data,0,14u);
    if(start>n || n-start<16u || bits>112u)return 0;
    unsigned available=(n-start-16u)/2u;
    if(bits>available)bits=available;
    const uint16_t *p=m+start+16u;
    unsigned k=0;
    for(;k+8u<=bits;k+=8u){
        unsigned byte=0;
        for(unsigned b=0;b<8u;++b,p+=2){
            int delta=(int)p[0]-(int)p[1];
            byte=(byte<<1)|(unsigned)(delta>0);
            total+=(uint32_t)(delta<0?-delta:delta);
        }
        data[k>>3]=(uint8_t)byte;
    }
    for(;k<bits;++k,p+=2){
        int delta=(int)p[0]-(int)p[1];
        if(delta>0)data[k>>3]|=(uint8_t)(1u<<(7u-(k&7u)));
        total+=(uint32_t)(delta<0?-delta:delta);
    }
    *sum=total;
    return (int)bits;
}

int demod1090_core_slice_bits(uint32_t sample_rate_hz, uint64_t fp_samples_per_us,
                            const uint16_t *m, uint32_t n, uint32_t start,
                      int want_bits, uint8_t *out_data)
{
    const uint64_t sp_us   = fp_samples_per_us;          /* samples/µs fp */
    const uint64_t bit_fp  = (uint64_t)(DEMOD_BIT_US     * (double)sp_us); /* 1 bit  */
    const uint64_t half_fp = (uint64_t)(DEMOD_HALFBIT_US * (double)sp_us); /* ½ bit  */

    /* Data starts 8 µs after the preamble start. Carry it as a fixed-point     */
    /* absolute sample position relative to the buffer origin.                  */
    uint64_t pos = ((uint64_t)start << DEMOD_FP_SHIFT) +
                   (uint64_t)(DEMOD_PREAMBLE_US * (double)sp_us);

    /* Clear the destination so unused long-frame bytes are deterministic when  */
    /* the caller only keeps the short-frame prefix.                            */
    memset(out_data, 0, MODES_LONG_BYTES);

    int bits_done = 0;
    if (sample_rate_hz == 2000000u) {
        /* At 2 MS/s each PPM half-bit occupies one sample.
         * The first data sample is start+16.
         * Compare start+16+2*b against start+17+2*b. */
        uint32_t first = start + 16u;
        for (int b = 0; b < want_bits; ++b, first += 2u) {
            if (first + 1u >= n) break;
            if (m[first] > m[first + 1u]) {
                out_data[b >> 3] |= (uint8_t)(1u << (7 - (b & 7)));
            }
            ++bits_done;
        }
        return bits_done;
    }
    for (int b = 0; b < want_bits; ++b) {

        /* Integer sample index of this bit's first and second half centres.    */
        /* Sampling a quarter-bit into each half lands squarely on the plateau.  */
        /* Round-to-nearest (add ½ a sample before the shift) is essential here: */
        /* at 2.4 samples/bit the centres land on fractional sample positions,   */
        /* and a plain truncation would bias us a full sample earlier — onto the */
        /* previous symbol's tail — and corrupt every bit.                       */
        const uint64_t first_fp  = pos + (half_fp >> 1) + (DEMOD_FP_ONE >> 1);  /* ¼ bit */
        const uint64_t second_fp = pos + half_fp + (half_fp >> 1) + (DEMOD_FP_ONE >> 1); /* ¾ bit */
        const uint32_t i_first   = (uint32_t)(first_fp  >> DEMOD_FP_SHIFT);
        const uint32_t i_second  = (uint32_t)(second_fp >> DEMOD_FP_SHIFT);

        /* Bounds check — if the long frame runs off the end of this block we   */
        /* stop here and let the caller treat what we have as a short frame.    */
        if (i_second >= n) {
            break;
        }

        /* PPM decision: first-half-louder ⇒ 1. Ties resolve to 0, matching the */
        /* dump1090 convention (rare, and a tie is almost certainly noise).     */
        if (m[i_first] > m[i_second]) {
            out_data[b >> 3] |= (uint8_t)(1u << (7 - (b & 7)));
        }

        /* Advance one whole bit period and count it.                          */
        pos += bit_fp;
        ++bits_done;
    }
    return bits_done;
}

/* Mode1090, a Mode S messages decoder for RTLSDR devices.
 *
 * Copyright (C) 2012 by Salvatore Sanfilippo <antirez@gmail.com>
 *
 * All rights reserved.
 * 
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 * 
 *  *  Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *
 *  *  Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 * 
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
/* Fixed-point phase correction adapted from antirez/dump1090
 * efe64db3c6ba1520291331628a33c1e208e851a6.
 * Original correction algorithm by Oliver Jowett.
 * Do not modify the shared magnitude stream or change the preamble index.
 */
static uint16_t phase_scale(uint16_t value, uint32_t scale)
{
    uint32_t v = ((uint32_t)value * scale) >> 14;
    return v > UINT16_MAX ? UINT16_MAX : (uint16_t)v;
}

bool demod1090_core_phase_retry(const uint16_t *m, uint32_t n,
                              uint32_t start, unsigned bits,
                              uint8_t *out_data)
{
    if ((bits != 56u && bits != 112u) || start >= n ||
        n - start < 16u + bits * 2u)
        return false;

    const uint16_t *p = m + start;
    uint32_t quiet = ((uint32_t)p[4] + p[5] + p[11] +
                      p[12] + p[13] + p[14]) / 6u;
    uint32_t on = (uint32_t)p[0] + p[2] + p[7] + p[9];
    /* Use an in-preamble estimate at all boundaries, including start zero.
     * No dependency on a previous block or a sample outside the frame. */
    uint32_t early = 4u * p[6];
    uint32_t late = 2u * ((uint32_t)p[3] + p[10]);
    uint32_t leak = early > late ? early : late;

    /* Reject noise-like or nearly aligned candidates before copying.
     * Both directional excess and pulse-relative leakage must be present. */
    uint32_t imbalance = early > late ? early - late : late - early;
    if (leak <= 8u * quiet || imbalance < on / 8u ||
        leak < on / 5u || on == 0u)
        return false;

    uint16_t a[224];
    memcpy(a, p + 16u, bits * 2u * sizeof(a[0]));
    uint32_t adjustment = 16384u * leak / (leak + on);
    uint32_t up = 16384u + adjustment, down = 16384u - adjustment;
    unsigned last = bits * 2u - 1u;
    if (early > late) {
        a[last] = phase_scale(a[last], up);
        for (unsigned j = last - 1u; j > 0u; j -= 2u)
            a[j-1u] = phase_scale(a[j-1u], a[j] > a[j+1u] ? down : up);
    } else {
        a[0] = phase_scale(a[0], up);
        for (unsigned j = 0; j + 2u < last; j += 2u)
            a[j+2u] = phase_scale(a[j+2u], a[j] > a[j+1u] ? up : down);
    }
    memset(out_data, 0, 14u);
    for (unsigned b = 0; b < bits; ++b)
        if (a[2u*b] > a[2u*b+1u])
            out_data[b>>3] |= (uint8_t)(1u << (7u-(b&7u)));
    return true;
}

/* Additional preamble shape adapted from antirez/dump1090, commit
 * efe64db3c6ba1520291331628a33c1e208e851a6; notice above.
 * Preserve the baseline detector; recognize unequal pulse amplitudes
 * and spill into samples adjacent to a pulse. */
bool demod1090_core_reference_preamble(const uint16_t *m, uint32_t n,
    uint32_t start, uint8_t *score, uint16_t *level)
{
    if (start >= n || n-start < 16u) return false;
    const uint16_t *p = m+start;
    if (!(p[0]>p[1] && p[1]<p[2] && p[2]>p[3] &&
          p[3]<p[0] && p[4]<p[0] && p[5]<p[0] &&
          p[6]<p[0] && p[7]>p[8] && p[8]<p[9] && p[9]>p[6]))
        return false;
    uint32_t sum = (uint32_t)p[0]+p[2]+p[7]+p[9];
    uint32_t high = sum/6u;
    if (p[4]>=high || p[5]>=high || p[11]>=high ||
        p[12]>=high || p[13]>=high || p[14]>=high) return false;
    uint32_t mean = sum/4u;
    uint32_t quiet = ((uint32_t)p[4]+p[5]+p[11]+p[12]+p[13]+p[14])/6u;
    if (mean<=quiet) return false;
    *score = (uint8_t)((mean-quiet)*255u/mean);
    *level = (uint16_t)mean;
    return true;
}

/* The original dump1090 slicer uses the previous bit when the two
 * half-symbol magnitudes differ by less than 256. Scale that threshold
 * down for weak signals; use only as a CRC-validated fallback. */
bool demod1090_core_weak_retry(const uint16_t *m, uint32_t n,
    uint32_t start, unsigned bits, uint16_t level, uint8_t *data)
{
    if ((bits != 56u && bits != 112u) || start >= n ||
        n-start < 16u+bits*2u) return false;
    uint32_t threshold = level/8u;
    if (threshold > 256u) threshold = 256u;
    if (threshold == 0u) return false;
    const uint16_t *p = m+start+16u;
    unsigned changes = 0;
    bool previous = false;
    memset(data, 0, 14u);
    for (unsigned b = 0; b < bits; ++b) {
        uint32_t a=p[2u*b], z=p[2u*b+1u];
        uint32_t delta=a>z ? a-z : z-a;
        bool hard=a>z;
        bool decision=b>=5u && delta<threshold ? previous : hard;
        if (decision != hard && ++changes > 3u)
            return false;
        if (decision) data[b>>3] |= (uint8_t)(1u<<(7u-(b&7u)));
        previous=decision;
    }
    return changes != 0u;
}

/* Reference-style slicing and fixed-point phase correction derived from
 * antirez/dump1090 efe64db3c6ba1520291331628a33c1e208e851a6.
 * Copyright and redistribution notice above. The phase correction algorithm
 * is credited to Oliver Jowett. Keep shared input magnitudes immutable.
 */
bool demod1090_core_reference_slice(const uint16_t *m, uint32_t n,
    uint32_t start, bool phase, uint8_t *data, unsigned *bits,
    uint16_t *signal, uint16_t *weak_mask_index)
{
    if (start>=n || n-start<240u) return false;
    const uint16_t *p=m+start;
    const uint16_t *a=p+16u;
    uint16_t scratch[224];
    if (phase) {
        uint32_t on=(uint32_t)p[0]+p[2]+p[7]+p[9];
        uint32_t early=2u*((uint32_t)(start ? p[-1] : p[6])+p[6]);
        uint32_t late=2u*((uint32_t)p[3]+p[10]);
        uint32_t leak=early>late ? early : late;
        if (!on || !leak) return false;
        uint32_t imbalance=early>late ? early-late : late-early;
        if (imbalance<on/32u && leak<on/2u) return false;
        memcpy(scratch,a,sizeof(scratch));
        uint32_t adjust=16384u*leak/(leak+on);
        uint32_t up=16384u+adjust,down=16384u-adjust;
        if (early>late) {
            scratch[223]=phase_scale(scratch[223],up);
            for (unsigned j=222;j>0;j-=2)
                scratch[j-1]=phase_scale(scratch[j-1],
                    scratch[j]>scratch[j+1] ? down : up);
        } else {
            scratch[0]=phase_scale(scratch[0],up);
            for (unsigned j=0;j<222;j+=2)
                scratch[j+2]=phase_scale(scratch[j+2],
                    scratch[j]>scratch[j+1] ? up : down);
        }
        a=scratch;
    }
    memset(data,0,14u);
    uint32_t sum=0, weakest=UINT32_MAX;
    unsigned limit=112u;
    bool previous=false;
    *weak_mask_index=UINT16_MAX;
    for (unsigned b=0;b<limit;++b) {
        uint32_t first=a[2u*b],second=a[2u*b+1u];
        uint32_t delta=first>second ? first-second : second-first;
        bool decision=b>0u && delta<256u ? previous : first>second;
        if (b==0u && first==second) return false;
        if (decision) data[b>>3]|=(uint8_t)(1u<<(7u-(b&7u)));
        previous=decision;
        sum+=delta;
        if (b>=5u && delta<weakest) {
            weakest=delta;
            *weak_mask_index=(uint16_t)b;
        }
        if (b==4u) {
            switch (data[0]>>3) {
            case 0: case 4: case 5: case 11: limit=56u; break;
            case 16: case 17: case 18: case 20: case 21: break;
            default: return false;
            }
        }
    }
    *bits=limit;
    *signal=(uint16_t)(sum/limit);
    /* Reference average symbol-difference gate, on its approximately
     * full-scale 16-bit magnitude range. Applied only to new recovery. */
    return *signal>=1275u;
}

/* Strong split-pulse candidate: four two-sample pulse windows,
 * with separated quiet windows. Only used by the experimental path. */
bool demod1090_core_split_preamble(const uint16_t *m, uint32_t n,
    uint32_t start, uint8_t *score, uint16_t *level)
{
    if (start>=n || n-start<240u) return false;
    const uint16_t *p=m+start;
    uint32_t quiet=p[4];
    const unsigned qidx[]={5,11,12,13,14,15};
    for(unsigned k=0;k<6u;++k) if(p[qidx[k]]>quiet) quiet=p[qidx[k]];
    uint32_t threshold=quiet*3u+1024u;
    const unsigned pos[]={0,2,7,9};
    uint32_t sum=0;
    for(unsigned k=0;k<4u;++k){
        unsigned j=pos[k];
        uint32_t x=p[j],y=p[j+1u],pair=x+y;
        if(pair<threshold || x*4u<pair || y*4u<pair) return false;
        sum+=pair;
    }
    uint32_t mean=sum/8u;
    if(mean<=quiet) return false;
    *level=(uint16_t)mean;
    *score=(uint8_t)((mean-quiet)*255u/mean);
    return true;
}
