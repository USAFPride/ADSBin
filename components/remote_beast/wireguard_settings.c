/* Read the existing web configuration and development vault.
 * No compiled secret fallback, network activity or runtime activation. */
#include "wireguard_settings.h"
#include "device_security.h"
#include "nvs.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

void wireguard_settings_clear(wireguard_settings_t *settings)
{
    if (!settings) return;
    volatile unsigned char *p = (volatile unsigned char *)settings;
    for (size_t i = 0; i < sizeof(*settings); ++i) p[i] = 0;
}

static bool valid_key(const char *key)
{
    return strlen(key) == 44 && key[43] == '=' &&
        strspn(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") == 43;
}

static bool valid_endpoint(const char *endpoint)
{
    /* Hostname or IPv4, no scheme, port, whitespace or URL path. */
    size_t len = strlen(endpoint);
    if (!len || len > 128) return false;
    size_t label = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = endpoint[i];
        if (c == '.') {
            if (!label || endpoint[i-1] == '-') return false;
            label = 0;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-')) return false;
            if (!label && c == '-') return false;
            if (++label > 63) return false;
        }
    }
    return label && endpoint[len-1] != '-';
}

esp_err_t wireguard_settings_load(wireguard_settings_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    wireguard_settings_clear(out);
    if (!device_security_ready() || !device_security_configured())
        return ESP_ERR_INVALID_STATE;

    nvs_handle_t n;
    esp_err_t err = nvs_open("web_cfg", NVS_READONLY, &n);
    if (err != ESP_OK) return err;
    char port[6] = {0};
    size_t size = sizeof(out->public_key);
    err = nvs_get_str(n, "wg_public", out->public_key, &size);
    if (err == ESP_OK) {
        size = sizeof(out->endpoint);
        err = nvs_get_str(n, "wg_endpoint", out->endpoint, &size);
    }
    if (err == ESP_OK) {
        size = sizeof(out->local_ip);
        err = nvs_get_str(n, "wg_ip", out->local_ip, &size);
    }
    if (err == ESP_OK) {
        size = sizeof(port);
        err = nvs_get_str(n, "wg_port", port, &size);
    }
    nvs_close(n);
    if (err != ESP_OK) goto fail;

    struct in_addr ip;
    if (!valid_key(out->public_key) || !valid_endpoint(out->endpoint) ||
        inet_pton(AF_INET, out->local_ip, &ip) != 1 ||
        !port[0] || strspn(port, "0123456789") != strlen(port)) {
        err = ESP_ERR_INVALID_ARG;
        goto fail;
    }
    uint32_t addr = ntohl(ip.s_addr);
    unsigned long value = strtoul(port, NULL, 10);
    if (!addr || (addr >> 24) == 127 || (addr >> 28) >= 14 ||
        value < 1 || value > 65535) {
        err = ESP_ERR_INVALID_ARG;
        goto fail;
    }
    out->port = (uint16_t)value;
    err = device_security_get_secret("wg_private", out->private_key, sizeof(out->private_key));
    if (err != ESP_OK) goto fail;
    if (!valid_key(out->private_key)) {
        err = ESP_ERR_INVALID_ARG;
        goto fail;
    }
    err = device_security_get_secret("wg_psk", out->preshared_key, sizeof(out->preshared_key));
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        out->preshared_key[0] = 0;
        err = ESP_OK;
    }
    if (err != ESP_OK) goto fail;
    if (out->preshared_key[0] && !valid_key(out->preshared_key)) {
        err = ESP_ERR_INVALID_ARG;
        goto fail;
    }
    return ESP_OK;

fail:
    wireguard_settings_clear(out);
    return err;
}
