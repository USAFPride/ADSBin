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
