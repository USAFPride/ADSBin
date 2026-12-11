/**
 * @file    receiver_ref.h
 * @brief   ADSBin "receiver_ref" reference-position service (public contract).
 *
 * @details
 *   The receiver_ref component holds the receiver's *own* geographic reference
 *   position. For the MVP this is an OPTIONAL, manually configured lat/lon
 *   loaded from NVS (see the `config` component). Two downstream consumers
 *   read it:
 *
 *     - `modes_decode`  : when a valid reference exists it may use *local* CPR
 *                         decoding (single-message, faster) instead of, or in
 *                         addition to, *global* even/odd CPR pairing.
 *     - `traffic`       : early range/altitude culling of distant targets to
 *                         save CPU before expensive merges (see plan §5.2).
 *
 *   If NO valid reference is set the box still works fully: decode falls back
 *   to global CPR (absolute positions, no receiver_ref needed — plan §5.4) and the
 *   receiver-relative geometry is unavailable.
 *
 *   Later phases (post-MVP) replace the manual reference with a live source
 *   (on-board GPS or NMEA-in from a panel). The API is source-agnostic on
 *   purpose: producers call receiver_ref_update(); consumers call receiver_ref_get().
 *
 * @par Core affinity (plan §2)
 *   Lives on CORE 1 (config / housekeeping side). HOWEVER its getter is read
 *   from BOTH the Core-1 decode/traffic path and potentially the Core-0 DSP
 *   path, so all accessors are internally synchronized and safe to call from
 *   any task / core. Getters are non-blocking and never allocate.
 *
 * @note  This header is the single source of truth for ::receiver_ref_t, which
 *        is a CROSS-CUTTING type also consumed by `modes_decode` and
 *        `traffic`. They include this header; they do not redefine it.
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
 *  Types OWNED & exposed by this component
 * ─────────────────────────────────────────────────────────────────────────── */


/**
 * @brief The receiver_ref reference position (CROSS-CUTTING shared type).
 *
 * @details
 *   Geodetic WGS-84. `valid == false` means "no usable reference" and the
 *   lat/lon fields are undefined — consumers MUST check `valid` first.
 *   `altitude_m` is geometric (MSL) altitude in metres; it is OPTIONAL and
 *   may be NAN/ignored for a manual lat/lon-only entry (horizontal geometry only
 *   needs horizontal distance for MVP).
 *
 * @warning Treated as a value snapshot. receiver_ref_get() copies a coherent
 *          instance; never hold a pointer into the component's internal state.
 */
typedef struct {
    bool             valid;        /**< True if lat/lon are usable.              */
    double           lat_deg;      /**< Reference latitude,  WGS-84 degrees.     */
    double           lon_deg;      /**< Reference longitude, WGS-84 degrees.     */
    float            altitude_m;   /**< Geometric MSL altitude, metres (or NAN). */
    int64_t          updated_us;   /**< esp_timer_get_time() at last update.     */
} receiver_ref_t;

/* ───────────────────────────────────────────────────────────────────────────
 *  Lifecycle
 * ─────────────────────────────────────────────────────────────────────────── */

/**
 * @brief Initialize the receiver_ref service and seed it from persisted config.
 *
 * @details
 *   Creates internal synchronization, then loads the manual reference position
 *   (if any) from the `config` component and installs it as the initial fix.
 *   Idempotent: a second call returns ESP_OK without re-seeding.
 *
 * @return ESP_OK on success, or an esp_err_t from the underlying primitives.
 */
esp_err_t receiver_ref_init(void);

/* ───────────────────────────────────────────────────────────────────────────
 *  Producer API (configured receiver position)
 * ─────────────────────────────────────────────────────────────────────────── */

/**
 * @brief Install/replace the current reference from a manual lat/lon.
 *
 * Sets source = ::RECEIVER_REF_SOURCE_MANUAL, marks the fix valid, stamps the time,
 * and (when @p persist is true) writes it back through `config` to NVS.
 *
 * @param lat_deg  WGS-84 latitude  [-90, 90].
 * @param lon_deg  WGS-84 longitude [-180, 180].
 * @param persist  If true, also persist via config_set_* / config_commit().
 * @return ESP_OK; ESP_ERR_INVALID_ARG if lat/lon are out of range.
 */
esp_err_t receiver_ref_set_manual(double lat_deg, double lon_deg, bool persist);

/**
 * @brief Push a fresh fix from a live source (future GPS / NMEA producers).
 *
 * Source-agnostic update path. Copies @p ref into the component (re-stamping
 * `updated_us` if zero). Updates the in-memory reference; never persisted.
 *
 * @param ref  Non-NULL reference snapshot to install.
 * @return ESP_OK; ESP_ERR_INVALID_ARG on NULL or invalid coordinates.
 */
esp_err_t receiver_ref_update(const receiver_ref_t *ref);



/* ───────────────────────────────────────────────────────────────────────────
 *  Consumer API  (modes_decode, traffic)  — non-blocking, any core
 * ─────────────────────────────────────────────────────────────────────────── */

/**
 * @brief Copy a coherent snapshot of the current reference position.
 *
 * @param out_ref  Non-NULL destination; populated even when invalid (so the
 *                 caller can read `valid`/`source`). Always safe to call.
 * @return ESP_OK; ESP_ERR_INVALID_ARG if @p out_ref is NULL.
 */
esp_err_t receiver_ref_get(receiver_ref_t *out_ref);



#ifdef __cplusplus
}
#endif
