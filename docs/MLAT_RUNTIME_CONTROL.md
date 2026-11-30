# Runtime MLAT timestamp control

The Receiver page controls the emission of sample-derived timestamps in Beast TCP frames. It does not start or stop the remote MLAT client, assert synchronization, change the SDR configuration, or reset the sample clock.

- Build capability: CONFIG_ADSBIN_MLAT_EXPERIMENTAL plus Beast forwarding support. Builds without this capability remain disabled and reject runtime updates.
- First boot without a saved valid Beast destination and antenna position/elevation disables MLAT. Once prerequisites are saved, absent preferences auto-enable; explicit manual disable survives reboot. The `web_cfg/mlat_enabled` NVS u8 preference is loaded before the sender starts; unexpected read errors or invalid values disable output.
- Authenticated same-origin POST /api/mlat with {"enabled":true} or {"enabled":false} persists the preference before publishing the atomic runtime setting. GET /api/status reports mlat_supported and mlat_timestamps_enabled. Antenna saves cannot change this setting.
- The existing Beast encoder emits six zero timestamp bytes when disabled or when the frame's sample clock is invalid. The Mode S payload and escaping are unchanged. Frames already encoded/in flight when the preference changes may still arrive with the previous setting; subsequent encoding uses the current policy. The remote feeder may need time to resynchronize or reconnect; no claim of synchronization is made locally.
- No NVS accesses are added to the per-frame encoding path, USB acquisition or DSP.

## Hardware validation checklist

1. Build with existing experimental MLAT configuration and flash without erasing NVS. Verify RF 2 MS/s, Beast connection and timestamp output enabled by default.
2. Disable MLAT on Receiver. Verify the dashboard shows Disabled; ADS-B messages still arrive, and subsequent Beast frames contain zero timestamps.
3. Enable MLAT. Verify nonzero sample-derived timestamps resume for valid frames; no USB restart and no artificial clock reset. Check PiAware MLAT reports and allow time for synchronization. Inspect packet capture rather than assuming remote status from the icon.
4. Reboot while disabled, then enable and reboot; verify both settings persist. Confirm antenna location saves leave MLAT unchanged.
5. Confirm unauthenticated or cross-origin POSTs are rejected, and malformed/non-boolean values do not change state.
6. Build without CONFIG_ADSBIN_MLAT_EXPERIMENTAL: control is inactive, status reports unsupported/disabled, POST rejected, Beast frames retain zero timestamps.
7. Verify USB/DSP counters and throughput remain stable. Keep production DietPi feeder untouched; use the isolated ADSBin test feed.

Remote synchronization feedback and WireGuard activation are separate work.

## First-start policy

Beast requires an explicitly saved valid IPv4 destination and TCP port; there is no compile-time fallback. MLAT additionally requires a saved valid latitude, longitude and antenna elevation above MSL. Both automatically become eligible after successful saves and at reboot when no explicit off preference exists. Manual disable persists. Authentication, Wi-Fi and transport authorization remain required for actual forwarding. Test missing, partial, invalid and complete settings, and reboot in both manually disabled and enabled states. A destination change while connected is applied at next connection, as before.
