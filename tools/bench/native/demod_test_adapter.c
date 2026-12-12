#include <stdint.h>
#include <stdbool.h>
#include "demod1090_core.h"

#ifdef _WIN32
#define TEST_EXPORT __declspec(dllexport)
#else
#define TEST_EXPORT __attribute__((visibility("default")))
#endif

TEST_EXPORT int test_detect(
    const uint16_t *samples,
    uint32_t count,
    uint32_t start,
    uint8_t *score,
    uint16_t *level)
{
    return demod1090_core_detect_preamble(
        2000000u,
        2ULL << 32,
        samples,
        count,
        start,
        score,
        level
    ) ? 1 : 0;
}

TEST_EXPORT int test_slice(
    const uint16_t *samples,
    uint32_t count,
    uint32_t start,
    int bits,
    uint8_t *data)
{
    return demod1090_core_slice_bits(
        2000000u,
        2ULL << 32,
        samples,
        count,
        start,
        bits,
        data
    );
}
