/**
 * @file    adsbin_config.h
 * @brief   ADSBin persistent settings store (NVS-backed) — public contract.
 *
 * @details
 *   Single source of truth for all operator-tunable settings, persisted in
 *   NVS (plan §4.7). Mirrors LidarAGL's NVS philosophy: load defaults at boot,
 *   allow override via serial command / hold-at-boot, commit back to flash.
 *
 *   Settings covered: tuner gain, receiver reference position, traffic table limits
 *
 *   Access model:
 *     - At boot, call config_init() once. It opens NVS and loads the live
 *       config (falling back to compiled defaults for any missing key).
 *     - Readers call config_get() for a coherent snapshot, or the typed
 *       convenience getters for single fields. Reads are cheap (RAM copy).
 *     - Writers mutate via the typed setters (RAM only), then call
 *       config_commit() to flush dirty keys to NVS atomically.
 *
 * @par Core affinity (plan §2)
 *   CORE 1 (config / housekeeping). Accessors are internally synchronized and
 *   safe from any task; commits perform flash I/O and must NOT be called from
 *   the Core-0 hard-real-time DSP path.
 *
 * @note  ::adsbin_config_t and its sub-types are OWNED here. The receiver_ref
 *        component consumes ::receiver_ref_t (defined by `receiver_ref`), not this
 *        struct; this header only stores the scalar lat/lon it persists.
 *
 * @copyright Novabox / ADSBin. Receive-only, experimental, non-certified.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ───────────────────────────────────────────────────────────────────────────
 *  Compile-time defaults (overridable via menuconfig later; concrete here so
 *  implementers and the bench harness agree on out-of-box behaviour)
 * ─────────────────────────────────────────────────────────────────────────── */

#define ADSBIN_CFG_NVS_NAMESPACE        "adsbin"     /**< NVS namespace.        */
#define ADSBIN_CFG_GAIN_AUTO            (-1)         /**< Sentinel: AGC/auto.   */
#define ADSBIN_CFG_DEFAULT_GAIN_TENTHDB (496)        /**< 49.6 dB, AGC off §5.3 */

/* ───────────────────────────────────────────────────────────────────────────
 *  Types OWNED & exposed by this component
 * ─────────────────────────────────────────────────────────────────────────── */

/**
 * @brief The complete persisted configuration snapshot (OWNED here).
 *
 * @details
 *   Plain-old-data so it can be memcpy'd to/from callers and (de)serialized to
 *   NVS field-by-field. Gain is in tenths-of-dB to stay integer-exact with the
 *   R820T2 gain table; ::ADSBIN_CFG_GAIN_AUTO selects tuner AGC.
 */
typedef struct {
    /* ── Tuner / RF (consumed by usb_rtlsdr) ─────────────────────────────── */
    int32_t  tuner_gain_tenth_db;   /**< Fixed gain ×10 dB, or GAIN_AUTO.     */
    /* ── Receiver reference manual reference (seeds the `receiver_ref` component) ─────────── */
    bool     ref_valid;             /**< True if a manual lat/lon is stored.  */
    double   ref_lat_deg;           /**< Manual reference latitude  (WGS-84). */
    double   ref_lon_deg;           /**< Manual reference longitude (WGS-84). */

    /* ── Traffic table limits (consumed by traffic) ───────────────────── */
    uint32_t target_expiry_s;       /**< Drop targets unheard for N seconds.  */
    uint32_t max_targets;           /**< Hard cap on traffic table size.      */

} adsbin_config_t;

/* ───────────────────────────────────────────────────────────────────────────
 *  Lifecycle
 * ─────────────────────────────────────────────────────────────────────────── */

/**
 * @brief Initialize NVS and load the live configuration.
 *
 * Initializes the NVS subsystem if needed, opens the ADSBin namespace, and
 * loads every key into the in-RAM config — substituting compiled defaults for
 * any key not yet present in flash. Idempotent.
 *
 * @return ESP_OK on success; an esp_err_t from the NVS layer otherwise.
 */
esp_err_t config_init(void);

/**
 * @brief Reset the in-RAM config to compiled defaults (does NOT auto-commit).
 *
 * Call config_commit() afterwards to persist the factory reset.
 *
 * @return ESP_OK.
 */
esp_err_t config_reset_defaults(void);

/* ───────────────────────────────────────────────────────────────────────────
 *  Bulk access
 * ─────────────────────────────────────────────────────────────────────────── */

/**
 * @brief Copy a coherent snapshot of the entire live configuration.
 * @param out_cfg  Non-NULL destination struct.
 * @return ESP_OK; ESP_ERR_INVALID_ARG if @p out_cfg is NULL.
 */
esp_err_t config_get(adsbin_config_t *out_cfg);

/**
 * @brief Replace the entire live configuration (RAM only; commit to persist).
 * @param cfg  Non-NULL, validated source struct.
 * @return ESP_OK; ESP_ERR_INVALID_ARG on NULL or out-of-range fields.
 */
esp_err_t config_set(const adsbin_config_t *cfg);

/**
 * @brief Flush all dirty keys to NVS atomically.
 *
 * Performs flash I/O — Core-1 only; never call from the DSP path.
 *
 * @return ESP_OK; an esp_err_t from nvs_commit() on failure.
 */
esp_err_t config_commit(void);

/* ───────────────────────────────────────────────────────────────────────────
 *  Typed convenience getters/setters (RAM only; pair with config_commit)
 * ─────────────────────────────────────────────────────────────────────────── */

int32_t  config_get_tuner_gain(void);                       /**< ×10 dB or AUTO.   */
esp_err_t config_set_tuner_gain(int32_t gain_tenth_db);     /**< Set tuner gain.   */


/**
 * @brief Read the stored manual reference position.
 * @param out_lat   Non-NULL latitude out  (untouched if !valid).
 * @param out_lon   Non-NULL longitude out (untouched if !valid).
 * @return true if a valid manual reference is stored.
 */
bool config_get_ref_position(double *out_lat, double *out_lon);

/**
 * @brief Store (or clear) the manual reference position in RAM.
 * @param lat    WGS-84 latitude  [-90, 90].
 * @param lon    WGS-84 longitude [-180, 180].
 * @param valid  False clears the stored reference (lat/lon ignored).
 * @return ESP_OK; ESP_ERR_INVALID_ARG if valid && coords out of range.
 */
esp_err_t config_set_ref_position(double lat, double lon, bool valid);

#ifdef __cplusplus
}
#endif
