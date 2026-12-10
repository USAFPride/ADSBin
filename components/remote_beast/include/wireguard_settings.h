#pragma once
#include <stdint.h>
#include "esp_err.h"

/* Boot-time configuration snapshot. Never serialize or log this struct.
 * Caller must clear it after use. Activation and live reload are separate. */
typedef struct {
    char private_key[45];
    char public_key[45];
    char preshared_key[45];
    char endpoint[129];
    char local_ip[16];
    uint16_t port;
} wireguard_settings_t;

esp_err_t wireguard_settings_load(wireguard_settings_t *out);
void wireguard_settings_clear(wireguard_settings_t *settings);
