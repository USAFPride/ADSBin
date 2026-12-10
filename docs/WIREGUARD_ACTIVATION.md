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
