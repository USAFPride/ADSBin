# WireGuard integration validation — ESP-IDF 6.0.3

No firmware build or device testing has yet been performed for this branch.
Do not flash, merge or deploy based on static source review alone.

## First builds (Windows ESP-IDF terminal)

Keep existing sdkconfig, sdkconfig.defaults and production build directory.
Use a separate clean configuration and build directory for each mode. If
using local modified defaults, inspect them for conflicts first. The overlay
targets the rev3.2 test board; repository baseline for older silicon remains.

```powershell
git fetch origin
git switch feature/wireguard-activation
git pull --ff-only
idf.py --version
idf.py -B build-validation-lan -D SDKCONFIG=sdkconfig.validation.lan -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;tools/validation/sdkconfig.p4-v3.defaults;tools/validation/sdkconfig.lan.defaults" build
idf.py -B build-validation-vpn -D SDKCONFIG=sdkconfig.validation.vpn -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;tools/validation/sdkconfig.p4-v3.defaults;tools/validation/sdkconfig.vpn.defaults" build
idf.py -B build-validation-maint -D SDKCONFIG=sdkconfig.validation.maint -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;tools/validation/sdkconfig.p4-v3.defaults;tools/validation/sdkconfig.vpn.defaults;tools/validation/sdkconfig.maintenance.defaults" build
```

Review resolved configs: target esp32p4, REV_MIN_FULL=301, 16 MB flash,
USB DMA PSRAM, balanced USB FIFO, MLAT sample clock enabled and throughput
calibration disabled. No secure boot, flash encryption, anti-rollback or
signed OTA activation in this matrix. Do not proceed if values differ.
Verify the VPN compile commands include ESP_IDF_LWIP_HOOK_FILENAME on lwIP
sources and map contains adsbin_ip4_route_src/adsbin_ip4_input. Verify actual
compiled lwIP submodule and WireGuard component revision; dependency lock
is generated locally. Check all warnings and firmware size vs 3 MiB slot.
Check unsigned/no-rollback builds do not expose upload or confirmation.

## Security gates before off-site deployment

1. Use dedicated disposable UDM peer, test network and administrator password.
   No private keys in Git, CI, logs, chat, screenshots or firmware defaults.
2. HTTP login/configuration is not end-to-end TLS. The open recovery AP and
   private-LAN access policy remain development only. WireGuard protects only
   its tunnel segment. Restrict UDM access to the explicit management host and
   DietPi test port; never forward web or Beast ports publicly.
3. Vault AES-GCM key is stored in ordinary NVS. This is not hardware-backed
   encryption. Evaluate P4-supported NVS encryption schemes against the actual
   rev3.2 hardware; design backup/reprovisioning and partition migration before
   modifying flash. Do not enable flash encryption or burn eFuses in this task.
   Existing NVS auto-erase recovery also needs production review.
4. For reversible signed OTA, use IDF signed-app verification on update
   without hardware Secure Boot, with a locally held release signing key and
   matching initial signed firmware and rollback-enabled bootloader. The
   exact signing scheme, trust-root handling, initial VALID-state bootstrap
   and recovery process require a dedicated bench validation. No signing
   key generation or bootloader changes yet. Signed update verification is
   not physical-extraction protection.
5. Separate production provisioning/security work from initial VPN test.
   Require a password-protected/time-limited physical recovery AP and
   authenticated TLS (including browser trust plan) or another verified
   protected provisioning path before use with production credentials.

## Bench acceptance sequence

- LAN-only build regression first, then VPN build with saved preference OFF:
  no plaintext fallback; local recovery AP remains reachable.
- Save dedicated UDM DDNS, peer keys, tunnel address and DietPi test destination;
  enable on reboot. Verify time sync, actual handshake and link recovery.
- Capture traffic on the physical Wi-Fi side during connect, established
  transmission, tunnel loss/reconnect and overlapping-subnet tests. Require
  zero plaintext Beast or tunnel-source HTTP/TCP packets. Verify lwIP hook
  invocation and sink-netif behavior, IPv6 rejection and tunnel IP collisions.
- Enable remote-web only in the maintenance build. Verify authorized /32,
  unauthorized peers, forged physical ingress, login/Host/Origin/session
  checks and remote access from a genuinely external network.
- Verify reboot, diagnostics, memory high-water marks and sustained 2 MS/s,
  USB/DSP drops, timestamps and Beast reconnects. Compare RF tests using the
  same antenna conditions; do not infer MLAT accuracy from synchronization.
- Signed OTA is a later isolated test: bootstrap confirmed signed baseline,
  reject unsigned/wrong-project/truncated images, power loss, no-confirm
  timeout, early startup hang/reset, successful confirm and rollback. Do not
  flash security-enabled firmware without a tested serial recovery path.

Do not start or modify production DietPi containers. Resume only the existing
ADSBin test bridge and PiAware instance after local receiver validation.

## Automated compile gate

The remote-build workflow now targets feature/wireguard-activation and relevant
pull requests to main using the ESP-IDF 6.0.3 container. Three independent jobs
build the same bench overlays and check resolved settings, application size,
and VPN hook compilation/map presence. No credentials, signing keys, flashing
or deployment. This gate does not establish runtime routing safety. Container
availability and dependency resolution are themselves subject to the first run.

## WireGuard native interface crash correction

Bench trace on 8112e57: ESP-IDF 6.0.3 DHCP callback dereferenced WireGuard's
native netif state as esp_netif_t during netif_set_addr. IDF lwipopts.h enables
LWIP_ESP_NETIF_DATA when ESP_NETIF_BRIDGE_EN or LWIP_PPP_SUPPORT is enabled.
Select bridge support (no bridge instantiated) to reserve a separate client
data slot; compile-time guard and CI configuration check enforce this.
Retained RTC marker suppresses VPN after abnormal warm reset while VPN enabled;
not guaranteed across power loss, and intentional software restart can retry.
Disable VPN, save and reboot to clear the marker. Test panic recovery on hardware.
Mask all three key inputs, omit saved public key from metadata, preserve blank
keys, and refuse saving when VPN capability status is unknown. Hardware retest
required; do not erase NVS or modify the UDM peer.

### Allowed-IP capacity

WireGuard 0.4.8 defaults to one allowed source IP per peer. The library's
initial tunnel /32 occupies it; adding Beast then returns ERR_MEM, exposed
as ESP_FAIL. Compile the managed component consistently with three slots
(tunnel, Beast and optional management /32); keep ingress and source-route
restrictions intact. VPN validation checks the actual compile commands.
A gateway UDP firewall exception may separately be required on isolated VLANs.

### VPN bench resource and privacy checks

The VPN overlay allocates 24 lwIP sockets and caps HTTP clients at eight
with LRU eviction. Browser status polling is single-flight. This is headroom,
not proof of leak-free operation; validate repeated refreshes and reconnects.
The standalone receiver does not include legacy traffic publishers.
Use the web dashboard and read-only serial diagnostics for receiver
health and resource monitoring.

## Standalone receiver validation baseline

The receiver cleanup removed unused radio modes, legacy output
publishers, obsolete airborne reference features and live test
frame injection.

The remaining firmware provides one 1090 MHz receive pipeline,
Beast TCP forwarding, local aircraft tracking, runtime network
configuration and optional WireGuard transport.

### Local compile validation

The following fresh ESP-IDF 6.0.3 profiles passed during the
standalone receiver cleanup:

| Profile | Build result | Configuration checks |
|---|---|---|
| LAN | PASS | PASS |
| VPN | PASS | PASS |
| Maintenance | PASS | PASS |

The offline host regression suite also passed.

These results establish local compilation and host regression
coverage only. They do not establish hardware acceptance,
long-duration stability, network recovery or MLAT qualification.

### Hardware regression acceptance

Before deploying the cleaned firmware:

1. Verify normal boot and existing runtime configuration.
2. Verify SDR acquisition at the configured sample rate.
3. Verify aircraft decoding and downstream Beast reception.
4. Verify Wi-Fi disconnect and reconnect recovery.
5. Verify WireGuard interruption and recovery.
6. Verify Beast reconnect and stale-frame discard behavior.
7. Verify that forwarding cannot bypass the intended VPN policy.
8. Verify local and VPN management authorization.
9. Verify that sensitive configuration fields remain protected.
10. Validate USB removal, replacement and recovery.
11. Compare acquisition and timestamp integrity with the
    previously validated receiver baseline.
12. Complete long-duration resource and temperature monitoring.

Signed OTA and any security provisioning changes require
separate acceptance procedures.

Do not publish deployment addresses, credentials, private keys
or unredacted device configuration exports.
