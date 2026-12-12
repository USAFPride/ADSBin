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
