#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
esp_err_t remote_wireguard_start(void);
bool remote_wireguard_peer_up(void);

/* Destination in network byte order; one sender lease until socket close. */
bool remote_wireguard_acquire_route(uint32_t destination, char name[16], char source[16]);
void remote_wireguard_release_route(void);

/* Network-byte-order endpoints; only the configured management host. */
bool remote_wireguard_management_allowed(uint32_t peer, uint32_t local);

/* Nonsecret status snapshot. State points to a fixed literal. */
typedef struct {
    bool supported, enabled, connected, configured, remote_web_supported;
    const char *state;
    int32_t last_error;
    uint32_t attempts, reconnects;
    int64_t last_handshake;
    char tunnel_ip[16], endpoint_ip[16];
} remote_wireguard_status_t;
void remote_wireguard_get_status(remote_wireguard_status_t *out);
