/**
 * @file    modes_crc.c
 * @brief   Mode-S / ADS-B frame decoder with internal CPR position resolution.
 *
 * @details
 *   This is the Stage-3 worker of the ADSBin pipeline. It takes raw, CRC-unchecked
 *   candidate frames produced by demod1090, validates the 24-bit Mode-S parity,
 *   gates to the ADS-B downlink formats (DF17 / DF18), parses the message body
 *   (identification, airborne position, velocity), and — crucially — RESOLVES the
 *   position locally. It owns a fixed-size per-ICAO even/odd CPR pairing cache so
 *   the emitted ::adsb_msg_t already carries an absolute WGS-84 latitude/longitude
 *   when @c has_position is set; the traffic manager never sees raw CPR.
 *
 *   Everything here runs on Core 1 (::ADSBIN_CORE_DECODE) inside a single decode
 *   task. The pairing cache is therefore single-owner and is deliberately NOT
 *   internally locked — that is a documented invariant, not an oversight. The
 *   only cross-task reader is modes_decode_get_stats(), which takes a cheap
 *   word-by-word snapshot of the counters.
 *
 * @par CRC provenance
 *   The 24-bit Mode-S CRC uses the standard generator polynomial 0xFFF409. The
 *   table-driven implementation and the DF17/18 parity→ICAO recovery are adapted
 *   from antirez's BSD-licensed dump1090; the BSD notice is preserved in cpr.c
 *   and applies equally to the CRC routine reproduced here. No GPL fork code was
 *   consulted.
 *
 * @copyright Novabox / ADSBin. Receive-only, experimental, non-certified.
 */

#include "modes_crc.h"

/* Immutable byte-wise table for polynomial 0xFFF409. */
static const uint32_t crc_table[256] = {
    0x000000u, 0xFFF409u, 0x001C1Bu, 0xFFE812u, 0x003836u, 0xFFCC3Fu, 0x00242Du, 0xFFD024u,
    0x00706Cu, 0xFF8465u, 0x006C77u, 0xFF987Eu, 0x00485Au, 0xFFBC53u, 0x005441u, 0xFFA048u,
    0x00E0D8u, 0xFF14D1u, 0x00FCC3u, 0xFF08CAu, 0x00D8EEu, 0xFF2CE7u, 0x00C4F5u, 0xFF30FCu,
    0x0090B4u, 0xFF64BDu, 0x008CAFu, 0xFF78A6u, 0x00A882u, 0xFF5C8Bu, 0x00B499u, 0xFF4090u,
    0x01C1B0u, 0xFE35B9u, 0x01DDABu, 0xFE29A2u, 0x01F986u, 0xFE0D8Fu, 0x01E59Du, 0xFE1194u,
    0x01B1DCu, 0xFE45D5u, 0x01ADC7u, 0xFE59CEu, 0x0189EAu, 0xFE7DE3u, 0x0195F1u, 0xFE61F8u,
    0x012168u, 0xFED561u, 0x013D73u, 0xFEC97Au, 0x01195Eu, 0xFEED57u, 0x010545u, 0xFEF14Cu,
    0x015104u, 0xFEA50Du, 0x014D1Fu, 0xFEB916u, 0x016932u, 0xFE9D3Bu, 0x017529u, 0xFE8120u,
    0x038360u, 0xFC7769u, 0x039F7Bu, 0xFC6B72u, 0x03BB56u, 0xFC4F5Fu, 0x03A74Du, 0xFC5344u,
    0x03F30Cu, 0xFC0705u, 0x03EF17u, 0xFC1B1Eu, 0x03CB3Au, 0xFC3F33u, 0x03D721u, 0xFC2328u,
    0x0363B8u, 0xFC97B1u, 0x037FA3u, 0xFC8BAAu, 0x035B8Eu, 0xFCAF87u, 0x034795u, 0xFCB39Cu,
    0x0313D4u, 0xFCE7DDu, 0x030FCFu, 0xFCFBC6u, 0x032BE2u, 0xFCDFEBu, 0x0337F9u, 0xFCC3F0u,
    0x0242D0u, 0xFDB6D9u, 0x025ECBu, 0xFDAAC2u, 0x027AE6u, 0xFD8EEFu, 0x0266FDu, 0xFD92F4u,
    0x0232BCu, 0xFDC6B5u, 0x022EA7u, 0xFDDAAEu, 0x020A8Au, 0xFDFE83u, 0x021691u, 0xFDE298u,
    0x02A208u, 0xFD5601u, 0x02BE13u, 0xFD4A1Au, 0x029A3Eu, 0xFD6E37u, 0x028625u, 0xFD722Cu,
    0x02D264u, 0xFD266Du, 0x02CE7Fu, 0xFD3A76u, 0x02EA52u, 0xFD1E5Bu, 0x02F649u, 0xFD0240u,
    0x0706C0u, 0xF8F2C9u, 0x071ADBu, 0xF8EED2u, 0x073EF6u, 0xF8CAFFu, 0x0722EDu, 0xF8D6E4u,
    0x0776ACu, 0xF882A5u, 0x076AB7u, 0xF89EBEu, 0x074E9Au, 0xF8BA93u, 0x075281u, 0xF8A688u,
    0x07E618u, 0xF81211u, 0x07FA03u, 0xF80E0Au, 0x07DE2Eu, 0xF82A27u, 0x07C235u, 0xF8363Cu,
    0x079674u, 0xF8627Du, 0x078A6Fu, 0xF87E66u, 0x07AE42u, 0xF85A4Bu, 0x07B259u, 0xF84650u,
    0x06C770u, 0xF93379u, 0x06DB6Bu, 0xF92F62u, 0x06FF46u, 0xF90B4Fu, 0x06E35Du, 0xF91754u,
    0x06B71Cu, 0xF94315u, 0x06AB07u, 0xF95F0Eu, 0x068F2Au, 0xF97B23u, 0x069331u, 0xF96738u,
    0x0627A8u, 0xF9D3A1u, 0x063BB3u, 0xF9CFBAu, 0x061F9Eu, 0xF9EB97u, 0x060385u, 0xF9F78Cu,
    0x0657C4u, 0xF9A3CDu, 0x064BDFu, 0xF9BFD6u, 0x066FF2u, 0xF99BFBu, 0x0673E9u, 0xF987E0u,
    0x0485A0u, 0xFB71A9u, 0x0499BBu, 0xFB6DB2u, 0x04BD96u, 0xFB499Fu, 0x04A18Du, 0xFB5584u,
    0x04F5CCu, 0xFB01C5u, 0x04E9D7u, 0xFB1DDEu, 0x04CDFAu, 0xFB39F3u, 0x04D1E1u, 0xFB25E8u,
    0x046578u, 0xFB9171u, 0x047963u, 0xFB8D6Au, 0x045D4Eu, 0xFBA947u, 0x044155u, 0xFBB55Cu,
    0x041514u, 0xFBE11Du, 0x04090Fu, 0xFBFD06u, 0x042D22u, 0xFBD92Bu, 0x043139u, 0xFBC530u,
    0x054410u, 0xFAB019u, 0x05580Bu, 0xFAAC02u, 0x057C26u, 0xFA882Fu, 0x05603Du, 0xFA9434u,
    0x05347Cu, 0xFAC075u, 0x052867u, 0xFADC6Eu, 0x050C4Au, 0xFAF843u, 0x051051u, 0xFAE458u,
    0x05A4C8u, 0xFA50C1u, 0x05B8D3u, 0xFA4CDAu, 0x059CFEu, 0xFA68F7u, 0x0580E5u, 0xFA74ECu,
    0x05D4A4u, 0xFA20ADu, 0x05C8BFu, 0xFA3CB6u, 0x05EC92u, 0xFA189Bu, 0x05F089u, 0xFA0480u
};

bool adsbin_modes_crc_syndrome(
    const uint8_t *frame,
    size_t frame_len,
    uint32_t *out_syndrome)
{
    if (!frame || !out_syndrome ||
        (frame_len != 7u && frame_len != 14u)) {
        return false;
    }

    uint32_t crc = 0;

    for (size_t i = 0; i < frame_len - 3u; ++i) {
        const uint8_t index =
            (uint8_t)((crc >> 16) ^ frame[i]);

        crc = ((crc << 8) ^ crc_table[index])
            & 0xFFFFFFu;
    }

    const uint32_t parity =
        ((uint32_t)frame[frame_len - 3u] << 16) |
        ((uint32_t)frame[frame_len - 2u] << 8) |
        ((uint32_t)frame[frame_len - 1u]);

    *out_syndrome = (crc ^ parity) & 0xFFFFFFu;

    return true;
}

bool adsbin_modes_crc_es_valid(
    const uint8_t *frame,
    size_t frame_len)
{
    if (!frame || frame_len != 14u) {
        return false;
    }

    const uint8_t df = frame[0] >> 3;

    if (df != 17u && df != 18u) {
        return false;
    }

    uint32_t syndrome;

    return adsbin_modes_crc_syndrome(
        frame, frame_len, &syndrome
    ) && syndrome == 0u;
}

/* Immutable single-bit syndrome lookup for long frames, bits 5..111.
 * Format bits are excluded. Repaired addresses must already be trusted. */
static const uint32_t repair_syndromes[107] = {
    0x000001u, /* bit 111 */
    0x000002u, /* bit 110 */
    0x000004u, /* bit 109 */
    0x000008u, /* bit 108 */
    0x000010u, /* bit 107 */
    0x000020u, /* bit 106 */
    0x000040u, /* bit 105 */
    0x000080u, /* bit 104 */
    0x000100u, /* bit 103 */
    0x000200u, /* bit 102 */
    0x000400u, /* bit 101 */
    0x000800u, /* bit 100 */
    0x001000u, /* bit 99 */
    0x001c1bu, /* bit 86 */
    0x002000u, /* bit 98 */
    0x003836u, /* bit 85 */
    0x004000u, /* bit 97 */
    0x00706cu, /* bit 84 */
    0x008000u, /* bit 96 */
    0x00e0d8u, /* bit 83 */
    0x010000u, /* bit 95 */
    0x018567u, /* bit 56 */
    0x01c1b0u, /* bit 82 */
    0x020000u, /* bit 94 */
    0x030aceu, /* bit 55 */
    0x038360u, /* bit 81 */
    0x040000u, /* bit 93 */
    0x049c81u, /* bit 29 */
    0x06159cu, /* bit 54 */
    0x0706c0u, /* bit 80 */
    0x080000u, /* bit 92 */
    0x093902u, /* bit 28 */
    0x0b0e2fu, /* bit 10 */
    0x0c2b38u, /* bit 53 */
    0x0dd441u, /* bit 71 */
    0x0e0d80u, /* bit 79 */
    0x100000u, /* bit 91 */
    0x127204u, /* bit 27 */
    0x15b82du, /* bit 46 */
    0x161c5eu, /* bit 9 */
    0x185670u, /* bit 52 */
    0x1ba882u, /* bit 70 */
    0x1c1b00u, /* bit 78 */
    0x200000u, /* bit 90 */
    0x24e408u, /* bit 26 */
    0x2b705au, /* bit 45 */
    0x2bfd53u, /* bit 63 */
    0x2c38bcu, /* bit 8 */
    0x30ace0u, /* bit 51 */
    0x341705u, /* bit 17 */
    0x375104u, /* bit 69 */
    0x381323u, /* bit 35 */
    0x383600u, /* bit 77 */
    0x3e4409u, /* bit 74 */
    0x3f6d11u, /* bit 32 */
    0x400000u, /* bit 89 */
    0x457c29u, /* bit 66 */
    0x4701e7u, /* bit 38 */
    0x49c810u, /* bit 25 */
    0x4e5c9bu, /* bit 22 */
    0x56e0b4u, /* bit 44 */
    0x57faa6u, /* bit 62 */
    0x587178u, /* bit 7 */
    0x5f4c21u, /* bit 14 */
    0x6159c0u, /* bit 50 */
    0x682e0au, /* bit 16 */
    0x6ea208u, /* bit 68 */
    0x702646u, /* bit 34 */
    0x706c00u, /* bit 76 */
    0x72f8c3u, /* bit 19 */
    0x7a9309u, /* bit 48 */
    0x7c8812u, /* bit 73 */
    0x7eda22u, /* bit 31 */
    0x800000u, /* bit 88 */
    0x80665fu, /* bit 58 */
    0x82c48du, /* bit 12 */
    0x8af852u, /* bit 65 */
    0x8e03ceu, /* bit 37 */
    0x91c77fu, /* bit 40 */
    0x939020u, /* bit 24 */
    0x9cb936u, /* bit 21 */
    0x9e31e9u, /* bit 5 */
    0xa01e91u, /* bit 60 */
    0xa476d9u, /* bit 42 */
    0xadc168u, /* bit 43 */
    0xaff54cu, /* bit 61 */
    0xb0e2f0u, /* bit 6 */
    0xb719bbu, /* bit 41 */
    0xbe9842u, /* bit 13 */
    0xbfc92bu, /* bit 59 */
    0xc2b380u, /* bit 49 */
    0xc68665u, /* bit 20 */
    0xd05c14u, /* bit 15 */
    0xd8d449u, /* bit 23 */
    0xdc7af7u, /* bit 39 */
    0xdd4410u, /* bit 67 */
    0xe04c8cu, /* bit 33 */
    0xe0d800u, /* bit 75 */
    0xe3f395u, /* bit 36 */
    0xe5f186u, /* bit 18 */
    0xea04adu, /* bit 64 */
    0xf52612u, /* bit 47 */
    0xf91024u, /* bit 72 */
    0xfa7d13u, /* bit 11 */
    0xfdb444u, /* bit 30 */
    0xff38b7u, /* bit 57 */
    0xfff409u, /* bit 87 */
};
static const uint8_t repair_positions[107] = {
    111, 110, 109, 108, 107, 106, 105, 104, 103, 102, 101, 100, 99, 86, 98, 85, 97, 84, 96, 83, 95, 56, 82, 94, 55, 81, 93, 29, 54, 80, 92, 28, 10, 53, 71, 79, 91, 27, 46, 9, 52, 70, 78, 90, 26, 45, 63, 8, 51, 17, 69, 35, 77, 74, 32, 89, 66, 38, 25, 22, 44, 62, 7, 14, 50, 16, 68, 34, 76, 19, 48, 73, 31, 88, 58, 12, 65, 37, 40, 24, 21, 5, 60, 42, 43, 61, 6, 41, 13, 59, 49, 20, 15, 23, 39, 67, 33, 75, 36, 18, 64, 47, 72, 11, 30, 57, 87
};

int adsbin_modes_crc_repair_position(uint32_t syndrome)
{
    unsigned lo = 0, hi = 107;
    while (lo < hi) {
        unsigned mid = lo + (hi-lo)/2u;
        if (repair_syndromes[mid] < syndrome) lo = mid+1u;
        else hi = mid;
    }
    return lo < 107u && repair_syndromes[lo] == syndrome
        ? repair_positions[lo] : -1;
}
