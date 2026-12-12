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

#ifdef __cplusplus
}
#endif
