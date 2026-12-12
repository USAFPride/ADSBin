#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Compute the Mode S parity syndrome.
 * Returns false for invalid arguments or lengths.
 * A zero syndrome means direct parity matches.
 * Nonzero syndromes require DF-specific interpretation.
 */
bool adsbin_modes_crc_syndrome(
    const uint8_t *frame,
    size_t frame_len,
    uint32_t *out_syndrome);

/*
 * Strict direct-parity validation for 112-bit DF17/18.
 * Does not perform address-parity validation or correction.
 */
bool adsbin_modes_crc_es_valid(
    const uint8_t *frame,
    size_t frame_len);

#ifdef __cplusplus
}
#endif
