# WireGuard activation — staged development

First stage: read the existing authenticated web configuration (web_cfg) and
development vault (wg_private, optional wg_psk) into a bounded boot-time
snapshot. No network changes or new activation behavior in this stage.
The loader rejects missing or malformed settings, clears output on failure,
and provides explicit secret wiping. Never log the snapshot.

The existing experimental compile-time tunnel manager is unchanged. Do not
enable it for deployment: its default-route behavior and source-only socket
binding are not a verified VPN-only transport.

Next stages:
- Verify ESPHome 0.4.8 API and ESP-IDF 6.0.3/P4 enabled build.
- Replace legacy compile-time configuration; use a single owner for tunnel
  lifecycle, a reboot-applied configuration, and explicit enabled policy.
- Bind Beast sockets to the tunnel interface and verify route isolation,
  including overlapping Wi-Fi subnets, disconnects and queued TCP packets.
- Add authenticated non-secret status and configuration controls.
- Verify LAN-only regression, UDM handshake, PSK, reconnect, heap stability,
  USB sample rate and MLAT timestamps. Keep production DietPi untouched.

The existing HTTP development vault is not production-grade provisioning.
Use dedicated disposable test credentials only. No eFuse changes.

Tests required for the loader: valid saved settings with/without PSK, missing
private/public keys, bad key format, invalid IPv4/hostname/port, vault read
failure, and zeroed output on failure. Build and hardware tests outstanding.

## Stage 2: handshake-only manager

The pinned upstream v0.4.8 header and implementation were reviewed. PSK is
supported directly; allowed IPs must be added explicitly after connect.
The manager now uses saved settings at boot, serializes library operations
on the lwIP TCP/IP thread, and reuses its initialized context on reconnect.
It never installs a VPN default route. Beast readiness remains false in
WireGuard builds until interface-bound routing is implemented. Legacy build
opt-in still applies; saved changes require reboot. The legacy Kconfig
key/address fields are not used by the manager; removal and sender binding
migration follow in the routing stage. No live credential reload.

Build and handshake tests remain outstanding. In particular verify SNTP,
TCP/IP callback execution, DNS retries, reconnect cleanup and heap usage
on P4. This stage is not deployable as a remote feed.

## Stage 3: interface-bound Beast routing

The VPN build loads the saved Beast IPv4 destination at boot and adds that
single /32 as a peer AllowedIP. Destination IP changes require reboot.
The physical default route is not changed. The sender must acquire the
single route lease, set abortive SO_LINGER, bind SO_BINDTODEVICE using the
lwIP WireGuard interface name, and bind its saved tunnel source address.
No connection is attempted on binding failure. The VPN connect wait is
bounded to two seconds; peer loss revokes new leases and waits for socket
closure before removing the interface. Failed close deliberately retains
the lease until reboot rather than risk interface reuse. No fallback to LAN
in the VPN-enabled build. LAN-only build behavior is unchanged.

Reviewed Espressif lwIP upstream sockets.c and tcp_out.c for device binding
and bound-interface routing, plus ESP-IDF v6.0.3 LWIP_SO_LINGER Kconfig.
Exact installed lwIP revision and enabled build must still be verified.
Packet captures on an overlapping Wi-Fi subnet, tunnel loss/reconnect,
TCP retransmission and interface index reuse are mandatory before claiming
plaintext isolation. Runtime mode switching and obsolete Kconfig cleanup
remain pending. Do not deploy remotely before validation.

## Stage 4: DDNS recovery

The monitor resolves the saved endpoint to IPv4 before every new connection
cycle, outside the lwIP TCP/IP thread. The library receives a stable numeric
endpoint for each session, avoiding asynchronous hostname callbacks racing
with later attempts. DNS caching and record TTL are respected; a changed
DDNS address is not guaranteed to be visible before TTL expiry. No public
DNS resolver is hard-coded. Failed resolution, init or handshake uses
exponential retry delay (5 to 60 seconds); success resets the delay.
A peer with no valid recent handshake is treated as unavailable (180 seconds
maximum age, with a small future-time tolerance). Existing interface lease
and abortive TCP close rules are unchanged. Do not interpret this as an
instantaneous reachability test; the old session may still have valid keys
until rekey or freshness timeout. Validate DDNS IP changes and DNS outages
with the real UDM Pro and measure recovery time.

Remote maintenance is a separate routing requirement. The current HTTP
policy still rejects VPN addresses and the peer only permits the Beast
host /32. Merely adding a management AllowedIP and accepting a tunnel
local address is insufficient: even TCP SYN-ACK must route through the
VPN rather than the physical default. Before enabling management, implement
and verify source-aware return routing, ingress identity and an explicit
management source allowlist, plus UDM firewall policy. No HTTP auth checks
are relaxed at this stage. Maintain physical recovery and use a dedicated
disposable test peer; secure OTA and production provisioning are pending.
