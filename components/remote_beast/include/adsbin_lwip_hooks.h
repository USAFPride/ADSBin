#pragma once
/* Included by ESP-IDF's lwip_default_hooks.h, not by application code. */
struct netif;
struct pbuf;
struct netif *adsbin_ip4_route_src(const ip4_addr_t *src, const ip4_addr_t *dest);
int adsbin_ip4_input(struct pbuf *p, struct netif *inp);
#undef LWIP_HOOK_IP4_ROUTE_SRC
#define LWIP_HOOK_IP4_ROUTE_SRC adsbin_ip4_route_src
#define LWIP_HOOK_IP4_INPUT(p, inp) adsbin_ip4_input((p), (inp))
