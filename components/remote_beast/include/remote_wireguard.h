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
