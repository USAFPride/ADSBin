/*
 * ADSBin receive-only Mode S transport validation.
 *
 * Single-owner cache: accessed only by the demodulator task.
 * Direct parity establishes trust; address parity never renews it.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "modes_crc.h"

#define MODES_ICAO_CACHE_SIZE 1024u
#ifndef MODES_ICAO_TTL_US
#define MODES_ICAO_TTL_US 60000000LL
#endif

typedef struct {
    int64_t seen_us;
    uint32_t address;
} modes_icao_entry_t;

typedef struct {
    modes_icao_entry_t entries[MODES_ICAO_CACHE_SIZE];
} modes_icao_cache_t;

static inline unsigned modes_icao_slot(uint32_t address)
{
    return ((address * 2654435761u) >> 24) * 4u;
}

static inline bool modes_icao_address_valid(uint32_t address)
{
    return address != 0u && address < 0xFFFFFFu;
}

static inline void modes_icao_learn(
    modes_icao_cache_t *cache,
    uint32_t address,
    int64_t now_us)
{
    if (!modes_icao_address_valid(address) || now_us < 0)
        return;

    unsigned base=modes_icao_slot(address), victim=base;
    bool available=false;
    for(unsigned k=base;k<base+4u;++k){
        modes_icao_entry_t *e=&cache->entries[k];
        if(e->address==address){victim=k;break;}
        if(!e->address || e->seen_us>now_us ||
           now_us-e->seen_us>=MODES_ICAO_TTL_US){
            if(!available){victim=k;available=true;}
        }else if(!available && e->seen_us<cache->entries[victim].seen_us)
            victim=k;
    }
    cache->entries[victim].address=address;
    cache->entries[victim].seen_us=now_us;
}

static inline bool modes_icao_known(
    const modes_icao_cache_t *cache,
    uint32_t address,
    int64_t now_us)
{
    if (!modes_icao_address_valid(address) || now_us < 0)
        return false;

    unsigned base=modes_icao_slot(address);
    for(unsigned k=base;k<base+4u;++k){
        const modes_icao_entry_t *e=&cache->entries[k];
        if(e->address==address && e->seen_us>=0 && now_us>=e->seen_us &&
           now_us-e->seen_us<MODES_ICAO_TTL_US)return true;
    }
    return false;
}

static inline unsigned modes_transport_length(uint8_t df)
{
    switch (df) {
    case 0:
    case 4:
    case 5:
    case 11:
        return 7;

    case 16:
    case 17:
    case 18:
    case 20:
    case 21:
        return 14;

    default:
        return 0;
    }
}

static inline bool modes_transport_validate(
    modes_icao_cache_t *cache,
    const uint8_t *data,
    size_t len,
    int64_t now_us)
{
    if (!cache || !data || (len != 7u && len != 14u))
        return false;

    const uint8_t df = data[0] >> 3;

    if (modes_transport_length(df) != len)
        return false;

    uint32_t syndrome;

    if (!adsbin_modes_crc_syndrome(data, len, &syndrome))
        return false;

    switch (df) {
    case 17:
    case 11: {
        const uint32_t address =
            ((uint32_t)data[1] << 16) |
            ((uint32_t)data[2] << 8) |
            (uint32_t)data[3];

        /* dump1090 accepts small DF11 interrogator overlays for known
         * aircraft. Such replies never establish or renew address trust. */
        if (syndrome != 0u)
            return df == 11u && syndrome < 128u &&
                modes_icao_known(cache, address, now_us);

        if (!modes_icao_address_valid(address)) return false;
        modes_icao_learn(cache, address, now_us);
        return true;
    }

    case 18:
        /* DF18 address semantics vary by control field.
         * Do not use these frames to establish ICAO trust.
         */
        return syndrome == 0;

    case 0:
    case 4:
    case 5:
    case 16:
    case 20:
    case 21:
        /*
         * The syndrome must match a recently established ICAO.
         * Do not refresh trust from an address-parity message.
         * Comm-B data-parity overlays are not separately accepted.
         */
        return modes_icao_known(cache, syndrome, now_us);

    default:
        return false;
    }
}

/* Classification of an unsuccessful hard-decision candidate, not proof
 * that an unknown address-parity candidate is a real transmission. */
static inline bool modes_transport_unknown_icao(const modes_icao_cache_t *cache,
    const uint8_t *data,size_t len,int64_t now_us)
{
    uint32_t crc;
    if(!adsbin_modes_crc_syndrome(data,len,&crc))return false;
    unsigned df=data[0]>>3;
    if(df==11u && crc>0u && crc<128u){
        uint32_t aa=((uint32_t)data[1]<<16)|((uint32_t)data[2]<<8)|data[3];
        return modes_icao_address_valid(aa)&&!modes_icao_known(cache,aa,now_us);
    }
    if(df==0u||df==4u||df==5u||df==16u||df==20u||df==21u)
        return modes_icao_address_valid(crc)&&!modes_icao_known(cache,crc,now_us);
    return false;
}
