# WireGuard activation — staged development

> **Historical engineering record.** These staged development
> notes preserve the original implementation decisions and test
> evidence. They do not establish hardware qualification of the
> current standalone receiver firmware.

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

## Stage 5: experimental maintenance routing and authorization

VPN builds install project-local IPv4 hooks using ESP_IDF_LWIP_HOOK_FILENAME.
The IDF v6.0.3 default source route returns NULL when the link is down, which
means ordinary route fallback. The custom hook instead returns a private
ERR_RTE sink for unavailable tunnel-source routes. Other sources retain the
IDF default hook. Ingress checks reject physical IPv4 packets addressed to
the tunnel and decrypted packets with non-allowed source/destination pairs.
This supplements v0.4.8's destination-based inner packet validation. All
hook state is TCP/IP-thread owned. No global default-route change.

An optional single private IPv4 management host is stored as wg_mgmt_ip
via the existing authenticated config API and VPN tab. With the separate
ADSBIN_WG_REMOTE_WEB build opt-in, the manager adds its /32 and web_auth
allows that exact source and tunnel destination while the VPN is ready.
Existing login, Host, session, same-origin and AP-only setup restrictions
remain. Blank disables VPN web authorization. Reboot applies changes.
This does not authorize a whole subnet or arbitrary VPN peers. The UDM
must permit that source to the receiver TCP/80 and restrict other peers.
Do not expose HTTP to the Internet. Management is encrypted on the VPN
segment only; the home LAN hop is still HTTP.

This is uncompiled experimental code. Verify the hook actually appears in
the lwIP compile commands and link map, default source routing remains,
SYN/SYN-ACK traffic stays encrypted, unauthorized sources are rejected,
physical ingress spoofing is blocked, and TCP teardown/retransmissions
cannot leak. Check IPv6 handling, address collisions (use unique tunnel
IPs outside remote LAN), idle HTTP sockets, sink-netif behavior and
library compatibility. Do not enable remote-web for deployment yet.

## Stage 6: boot-applied VPN preference and status

The authenticated configuration API persists wg_enabled (string 0/1), default
OFF. The manager reads it once at startup; malformed or unreadable preference
fails closed. A VPN-capable build can now use the existing AP+STA web config
path without selecting the legacy STA-only build. In that build, disabled VPN
means Beast stays blocked, not plaintext LAN fallback. A separate non-VPN
build retains existing LAN behavior. Removed five obsolete compile-time VPN
credential/endpoint fields; do not use personalized sdkconfig secrets.
The authenticated status API reports active preference, state, tunnel and
resolved endpoint IPv4, last handshake, attempts, successful reconnects and
error code. No key material is returned. The UI distinguishes saved checkbox
from active boot state. Reboot applies settings; live mode switching is not
implemented. The remote-web opt-in and single-source allowlist are unchanged.
VPN configuration currently requires the HTTP development config build flag.
The status configured flag describes a validated active boot snapshot, not
unsaved or disabled configuration. Validate both build modes, fresh NVS,
malformed preference, saved ON/OFF across reboot, no cleartext fallback,
status JSON bounds, and browser controls. All hardware tests remain pending.

## Stage 7: authenticated reboot and diagnostics

GET /api/system/diagnostics provides firmware version, IDF/build identity,
ELF SHA-256, reset reason, uptime, internal/PSRAM heap and a bounded 96-entry
status-poll history. History is sampled only while authenticated status
requests occur, at changes in connection state/counters or every 30 seconds.
It is volatile, not a full serial log or unattended event recorder. No
arbitrary log strings, keys or network addresses are captured. No RF task
or global log interception; no flash writes. JSON construction and heap
sampling occur on the HTTP server task. Validate memory pressure under load.

POST /api/system/reboot requires existing authenticated same-origin checks
and an exact confirmation object. It schedules the existing hosted Wi-Fi
quiesce/restart path and reports success only if task creation succeeds.
No remote factory reset. Repeated requests are refused by reset-pending
state. Browser confirmation warns about losing the VPN when settings change.
The local physical recovery path is still required. System UI can retrieve
and download diagnostics; it clears diagnostic data on logout/session expiry.
Reboot, response delivery, hosted C6 recovery, and endpoint auth require
hardware validation. OTA and autonomous bounded event logging remain pending.

## Stage 8: signed OTA foundation

The optional ADSBIN_WEB_SIGNED_OTA flag requires IDF signature verification
on update and rollback support. Default OFF. No unsigned upload endpoint.
No signing keys, trust root, bootloader changes, eFuse operations or security
configuration changes are provisioned by this commit. First establish a
locally flashed, signed and confirmed baseline with a matching bootloader.
Upload refuses a running slot not marked VALID (including a fresh serial
flash without a valid OTA record), an already staged update or pending trial.
Only an application image for the same project is accepted after IDF image
and configured signature validation. Stream in 4 KiB chunks with incremental
erase and 120s deadline; upload occupies the HTTP server task and flash
operations can interrupt RF timing. No automatic reboot on upload.
The trial starts a 10-minute timer after application startup; the operator
must explicitly confirm after verifying remote access and receiver operation.
An unconfirmed reset rolls back with a compatible bootloader; expiry requests
rollback and reboot. This is not a watchdog for hangs before startup returns.
Rollback does not restore NVS or C6 firmware; release compatibility and
configuration migrations must be reviewed. Signed images alone do not prove
the candidate implements the trial protocol. The previous slot is retained
until a subsequent upload. Never deploy an untested image remotely.
Build, signer provisioning, bootstrap procedure, power-loss, rejected image,
timeout, rollback and full receiver regression tests remain outstanding.

## Stage 9: integration review and reversible validation preparation

Fixed persistent-key AES-GCM self-test nonce reuse, atomic restart claim,
configuration JSON secret wiping and duplicate fields, and moved trial timer
before app initialization. Rollback-marking failure now stops automatic
restart and reports recovery needed. These changes do not implement encrypted
NVS or end-to-end TLS. Added local build overlays for LAN, VPN and remote web
on P4 rev3.2; no change to default silicon family. See WIREGUARD_VALIDATION.md.
Hardware security, signing trust root/bootstrap and tests are still blocked
on local device/toolchain validation. Existing CI targets obsolete branch;
local builds are the initial gate. No eFuse or production changes.
