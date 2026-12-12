/*
 * ADSBin continuous magnitude-stream bookkeeping.
 * Single demodulator-task ownership.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define DEMOD_STREAM_TAIL 239u

typedef struct {
    uint16_t samples[DEMOD_STREAM_TAIL];
    uint32_t count;
    uint32_t last_seq;
    uint64_t next_pair;
    int64_t first_us;
    bool clock_valid;
    bool have_block;
} demod_stream_t;

static inline void demod_stream_reset(demod_stream_t *s)
{
    memset(s, 0, sizeof(*s));
}

static inline bool demod_stream_contiguous(
    const demod_stream_t *s,
    uint32_t seq,
    uint64_t first_pair,
    bool clock_valid)
{
    return s->have_block &&
           seq == (uint32_t)(s->last_seq + 1u) &&
           first_pair == s->next_pair &&
           clock_valid == s->clock_valid;
}

static inline void demod_stream_save(
    demod_stream_t *s,
    const uint16_t *m,
    uint32_t n,
    uint32_t consumed,
    uint32_t seq,
    uint64_t first_pair,
    int64_t first_us,
    bool clock_valid)
{
    if (consumed > n ||
        n - consumed > DEMOD_STREAM_TAIL) {
        demod_stream_reset(s);
        return;
    }

    s->count = n - consumed;

    if (s->count)
        memcpy(s->samples, m + consumed,
               s->count * sizeof(uint16_t));

    s->last_seq = seq;
    s->next_pair = first_pair + n;
    s->first_us = first_us + (int64_t)(consumed / 2u);
    s->clock_valid = clock_valid;
    s->have_block = true;
}
