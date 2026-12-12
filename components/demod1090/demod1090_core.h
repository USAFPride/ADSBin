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

/* Fused hard slicing and contrast, exact 2 MS/s PPM geometry. */
int demod1090_core_slice_quality(const uint16_t *m,uint32_t n,uint32_t start,
    unsigned bits,uint8_t *data,uint32_t *sum);
#ifndef ADSBIN_CONTRAST_MIN
#define ADSBIN_CONTRAST_MIN 768u
#endif
#ifndef ADSBIN_PROGRESSIVE_RECOVERY
#define ADSBIN_PROGRESSIVE_RECOVERY 0
#endif

/* Bounded dump1090-style recovery at 2 MS/s. The original buffer is read-only. */
bool demod1090_core_phase_retry(const uint16_t *m, uint32_t n,
                              uint32_t start, unsigned bits,
                              uint8_t *out_data);

/* Additional dump1090 preamble shape, with quiet-window screening. */
bool demod1090_core_reference_preamble(const uint16_t *m, uint32_t n,
    uint32_t start, uint8_t *score, uint16_t *level);

/* Previous-bit assisted slicing, adapted from dump1090.
 * Return true only if at least one decision differs from hard slicing. */
bool demod1090_core_weak_retry(const uint16_t *m, uint32_t n,
    uint32_t start, unsigned bits, uint16_t level, uint8_t *data);

/* Experimental reference-style recovery, fixed 2 MS/s.
 * Compile with -DADSBIN_REFERENCE_RECOVERY=0 for baseline comparison. */
bool demod1090_core_split_preamble(const uint16_t *m, uint32_t n,
    uint32_t start, uint8_t *score, uint16_t *level);
#ifndef ADSBIN_HEADER_RECOVERY
#define ADSBIN_HEADER_RECOVERY 1
#endif
#ifndef ADSBIN_FRAME_CONTRAST_GATE
#define ADSBIN_FRAME_CONTRAST_GATE 1
#endif
#ifndef ADSBIN_RECOVERY_NOISE_GATE
#define ADSBIN_RECOVERY_NOISE_GATE 1
#endif
#ifndef ADSBIN_REFERENCE_PRIMARY
#define ADSBIN_REFERENCE_PRIMARY 0
#endif
#ifndef ADSBIN_TWO_BIT_RECOVERY
#define ADSBIN_TWO_BIT_RECOVERY 0
#endif
#ifndef ADSBIN_REFERENCE_RECOVERY
#define ADSBIN_REFERENCE_RECOVERY 1
#endif
bool demod1090_core_reference_slice(const uint16_t *m, uint32_t n,
    uint32_t start, bool phase, uint8_t *data, unsigned *bits,
    uint16_t *signal, uint16_t *weak_mask_index);
#ifdef __cplusplus
}
#endif
