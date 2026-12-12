#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Shared demodulator timing geometry. */
#define DEMOD_PREAMBLE_US        8.0    /**< Full preamble window length.        */
#define DEMOD_BIT_US             1.0    /**< One PPM data-bit symbol period.     */
#define DEMOD_HALFBIT_US         0.5    /**< Half-bit (the PPM decision window).  */
#define DEMOD_PULSE0_US          0.0
#define DEMOD_PULSE1_US          1.0
#define DEMOD_PULSE2_US          3.5
#define DEMOD_PULSE3_US          4.5
#define DEMOD_FP_SHIFT           32
#define DEMOD_FP_ONE             (1ull << DEMOD_FP_SHIFT)

#ifdef __cplusplus
extern "C" {
#endif

bool demod1090_core_detect_preamble(
    uint32_t sample_rate_hz,
    uint64_t fp_samples_per_us,
    const uint16_t *m,
    uint32_t n,
    uint32_t start,
    uint8_t *out_score,
    uint16_t *out_level);

int demod1090_core_slice_bits(
    uint32_t sample_rate_hz,
    uint64_t fp_samples_per_us,
    const uint16_t *m,
    uint32_t n,
    uint32_t start,
    int want_bits,
    uint8_t *out_data);

#ifdef __cplusplus
}
#endif

/* Two-tap envelope model for fractional alignment at exactly 2 MS/s.
 * Pulse energy spans two samples; estimate both taps from the preamble.
 * No sample-rate change or interpolation of the Beast sample clock.
 */
static inline bool demod1090_split_preamble(
    const uint16_t *m, uint32_t n, uint32_t j, uint8_t threshold,
    uint16_t *a, uint16_t *b, uint16_t *noise, uint8_t *score)
{
    if (j >= n || n - j < 16u) return false;
    const uint16_t *p = m + j;
    /* Cheap pair-energy screen, before averaging the remaining pulses. */
    uint32_t x = (uint32_t)p[0] + p[1];
    uint32_t y = (uint32_t)p[2] + p[3];
    uint32_t q = (uint32_t)p[4] + p[5];
    if (x <= q || y <= q) return false;
    uint32_t u = (uint32_t)p[7] + p[8];
    uint32_t v = (uint32_t)p[9] + p[10];
    uint32_t bg = ((uint32_t)p[4] + p[5] + p[6] + p[11] +
                   p[12] + p[13] + p[14] + p[15]) / 8u;
    uint32_t left = ((uint32_t)p[0] + p[2] + p[7] + p[9]) / 4u;
    uint32_t right = ((uint32_t)p[1] + p[3] + p[8] + p[10]) / 4u;
    if (left <= bg || right <= bg) return false;
    uint32_t aa = left - bg, bb = right - bg, energy = aa + bb;
    /* Only try split pulses, not arbitrary single-sample noise peaks. */
    if (aa * 5u < energy || bb * 5u < energy) return false;
    if (x <= 2u*bg + energy/2u || y <= 2u*bg + energy/2u ||
        u <= 2u*bg + energy/2u || v <= 2u*bg + energy/2u) return false;
    uint32_t quality = energy * 255u / (energy + 2u*bg);
    if (quality < threshold) return false;
    *a = (uint16_t)aa; *b = (uint16_t)bb;
    *noise = (uint16_t)bg; *score = (uint8_t)quality;
    return true;
}

static inline uint32_t demod1090_absdiff(uint32_t a, uint32_t b)
{
    return a > b ? a-b : b-a;
}

/* Two-state minimum absolute-error PPM sequence detector.
 * State is preceding data bit. The quiet preamble tail initializes
 * the first symbol with no preceding pulse. Traceback is bounded to
 * 112 bits; no heap allocation or look-ahead outside the frame.
 */
static inline int demod1090_split_slice(
    const uint16_t *m, uint32_t n, uint32_t j, int bits,
    uint16_t a, uint16_t b, uint16_t noise, uint8_t *data)
{
    if (j >= n || n-j < 16u || bits < 1 || bits > 112) return 0;
    uint32_t available = (n-j-16u)/2u;
    if ((uint32_t)bits > available) bits = (int)available;
    uint8_t back[112];
    uint32_t cost[2] = {0x3fffffffu, 0u};
    for (int i=0; i<bits; ++i) {
        uint32_t x=m[j+16u+2u*(uint32_t)i];
        uint32_t y=m[j+17u+2u*(uint32_t)i];
        uint32_t next[2];
        back[i]=0;
        for (unsigned bit=0; bit<2; ++bit) {
            uint32_t first=(uint32_t)noise+(bit?a:0u);
            uint32_t second=(uint32_t)noise+(bit?b:a);
            uint32_t c0=cost[0]+demod1090_absdiff(x,first+b);
            uint32_t c1=cost[1]+demod1090_absdiff(x,first);
            unsigned prev=c1<c0;
            next[bit]=(prev?c1:c0)+demod1090_absdiff(y,second);
            back[i]|=(uint8_t)(prev<<bit);
        }
        cost[0]=next[0]; cost[1]=next[1];
    }
    for (unsigned i=0; i<14; ++i) data[i]=0;
    unsigned bit=cost[1]<cost[0];
    for (int i=bits-1; i>=0; --i) {
        if (bit) data[i>>3]|=(uint8_t)(1u<<(7-(i&7)));
        bit=(back[i]>>bit)&1u;
    }
    return bits;
}

/*
 * Three-tap preamble fit and two-state sequence detection, inspired by
 * Adafruit modes_core.h (Copyright (c) 2026 Tim Cocks for Adafruit Industries,
 * MIT). Independently fitted coefficients for samples 0..14 (no sample
 * before the current scan position needed). See demod_phase_license.txt.
 *
 * Model: m[k] = d + a*c[k+1] + b*c[k] + e*c[k-1].
 * This path never changes the sample clock or accesses the next frame.
 */
typedef struct {
    int32_t d, a, b, e;
} demod1090_phase_fit_t;

static inline bool demod1090_three_preamble(
    const uint16_t *m, uint32_t n, uint32_t j, uint8_t threshold,
    demod1090_phase_fit_t *f, uint8_t *score)
{
    if (j >= n || n-j < 16u) return false;
    const uint16_t *p = m+j;
    /* Pair peaks above local quiet samples; no global noise gate. */
    uint32_t q=((uint32_t)p[4]+p[5]+p[12]+p[13]+p[14])/5u;
    uint32_t h0=p[0]>p[1]?p[0]:p[1];
    uint32_t h2=p[2]>p[3]?p[2]:p[3];
    uint32_t h7=p[7]>p[8]?p[7]:p[8];
    uint32_t h9=p[9]>p[10]?p[9]:p[10];
    if (h0<=q || h2<=q || h7<=q || h9<=q) return false;
    uint32_t peak=(h0+h2+h7+h9)/4u;
    if ((peak-q)*255u < (uint32_t)threshold*peak) return false;
    /* Least squares inverse of the 15 x 4 preamble design matrix,
     * scaled by 52. Derived using exact rational arithmetic. */
    static const int8_t fit[4][15]={
        {0,-2,0,2,8,8,4,0,-2,0,2,8,8,8,8},
        {0,14,0,-14,-4,-4,24,0,14,0,-14,-4,-4,-4,-4},
        {13,2,13,-2,-8,-8,-4,13,2,13,-2,-8,-8,-8,-8},
        {0,8,0,18,-6,-6,-16,0,8,0,18,-6,-6,-6,-6}
    };
    int32_t v[4]={0};
    for (unsigned r=0;r<4;++r) {
        for (unsigned k=0;k<15;++k) v[r]+=fit[r][k]*(int32_t)p[k];
        v[r]/=52;
    }
    /* Prefer the physical center sample, allowing either half-sample
     * tie. Mild negative side lobes are allowed, large misfits are not. */
    if (v[0]<0 || v[2]<=0 || v[1]>v[2]+v[2]/8 ||
        v[3]>v[2]+v[2]/8 || v[1]<-v[2]/3 || v[3]<-v[2]/3)
        return false;
    int32_t amp=v[1]+v[2]+v[3];
    if (amp<=0 || amp>196605) return false;
    uint32_t err=0;
    const uint32_t chips=0xA140u;
    for (unsigned k=0;k<15;++k) {
        int32_t pred=v[0]+v[1]*(int32_t)((chips>>(14-k))&1u)
          +v[2]*(int32_t)((chips>>(15-k))&1u)
          +v[3]*(int32_t)(k?((chips>>(16-k))&1u):0u);
        int32_t delta=pred-p[k];
        err+=(uint32_t)(delta<0?-delta:delta);
    }
    if (err > (uint32_t)amp*2u) return false;
    f->d=v[0]; f->a=v[1]; f->b=v[2]; f->e=v[3];
    *score=(uint8_t)((peak-q)*255u/peak);
    return true;
}

/* Distinguish a leading shoulder of a three-tap pulse from a true
 * two-tap split. Do not move pure two-tap frames: their fitted leading
 * or trailing tap is zero, even when the second sample is stronger.
 * This only selects the scan position, never synthesizes a clock tick.
 * A candidate at the next scan position can be deferred to the next
 * contiguous block if its data window is not complete yet. */
static inline bool demod1090_next_center(
    const uint16_t *m, uint32_t n, uint32_t j, uint8_t threshold)
{
    if (j >= n || n-j < 17u) return false;
    if (m[j] >= m[j+1u]) return false;
    demod1090_phase_fit_t f;
    uint8_t score;
    return demod1090_three_preamble(m,n,j+1u,threshold,&f,&score) &&
        f.a > f.b/8 && f.e > f.b/8 &&
        f.b >= f.a && f.b >= f.e;
}

static inline uint32_t demod1090_phase_error(int32_t expected, uint16_t observed)
{
    int32_t delta=expected-(int32_t)observed;
    return (uint32_t)(delta<0?-delta:delta);
}

/* L1 metric avoids float operations and unbounded squared-error sums.
 * For bit i, samples 15+2i and 16+2i depend only on bits i-1 and i.
 * Terminal cost uses the last in-frame sample; no post-frame read. */
static inline int demod1090_three_slice(
    const uint16_t *m, uint32_t n, uint32_t j, int bits,
    const demod1090_phase_fit_t *f, uint8_t *data)
{
    if (j>=n || (bits!=56 && bits!=112) ||
        n-j<16u+2u*(uint32_t)bits) return 0;
    const uint16_t *p=m+j;
    const int32_t d=f->d,a=f->a,b=f->b,e=f->e;
    uint32_t cost[2];
    uint8_t back[112]={0};
    for (int bit=0;bit<2;++bit)
        cost[bit]=demod1090_phase_error(d+a*bit,p[15])+
            demod1090_phase_error(d+a*(1-bit)+b*bit,p[16]);
    for (int i=1;i<bits;++i) {
        uint32_t next[2];
        for (int bit=0;bit<2;++bit) {
            uint32_t best=0;
            for (int prev=0;prev<2;++prev) {
                uint32_t metric=cost[prev]+
                    demod1090_phase_error(d+a*bit+b*(1-prev)+e*prev,p[15+2*i])+
                    demod1090_phase_error(d+a*(1-bit)+b*bit+e*(1-prev),p[16+2*i]);
                if (prev==0 || metric<best) {
                    best=metric;
                    if (prev) back[i]|=(uint8_t)(1u<<bit);
                    else back[i]&=(uint8_t)~(1u<<bit);
                }
            }
            next[bit]=best;
        }
        cost[0]=next[0]; cost[1]=next[1];
    }
    for (int bit=0;bit<2;++bit)
        cost[bit]+=demod1090_phase_error(d+b*(1-bit)+e*bit,p[15+2*bits]);
    unsigned bit=cost[1]<cost[0];
    for (unsigned i=0;i<14;++i) data[i]=0;
    for (int i=bits-1;i>=0;--i) {
        if (bit) data[i>>3]|=(uint8_t)(1u<<(7-(i&7)));
        bit=(back[i]>>bit)&1u;
    }
    return bits;
}
