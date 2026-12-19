# Production acceptance

The release uses a random per-device WPA2 setup AP credential. Obtain it locally by sending +APCODE over the physical UART. Do not include its output in support logs. Existing administration and upstream network credentials are preserved. Factory reset regenerates the setup credential. HTTP management remains trusted-network only; WireGuard protects the configured remote route. The reversible AES-GCM vault does not protect against physical flash extraction. Hardware-backed encryption and secure boot are deferred under the accepted threat model; no eFuse programming is performed.

## Hardware gates

- Verify configured device boots, upstream DHCP, dashboard login and Beast connection without re-entering saved settings.
- Verify setup AP rejects unauthenticated association, accepts the local UART credential, and permits authenticated provisioning. Verify invalid upstream credentials restore the previous network. Verify a fresh/reset unit can be claimed only through the protected AP; use a spare board or backed-up test device for reset.
- Disconnect and restore upstream Wi-Fi, then disable and restore the VPN peer. Check automatic reconnect, bounded queue handling, no stale replay, and local dashboard availability. Compare receiver and bridge counters; confirm PiAware MLAT synchronized using actual feeder status, not just a VPN handshake.
- Observe monotonic diagnostic intervals and report duration. A delayed task wakeup is not proof of RF loss; inspect USB, DSP and forwarding counters independently.
- Verify C6 firmware against the board vendor's exact revision and matching ESP-Hosted host protocol before any coprocessor update. Capture backup and rollback instructions first. Existing mismatch warning remains a release caveat until resolved. Do not flash a generic C6 image.
- Run overnight soak; inspect minimum and final heap, USB gaps, pressure, local and Beast drops, reconnects and timestamp continuity. Keep all deployment addresses, keys, credentials and receiver coordinates out of public artifacts.

## Accepted credential-storage threat model (2D)

Hardware-backed NVS encryption, full flash encryption, secure boot and permanent debug restrictions are optional future enhancements, not release gates for this deployment. Retain AES-256-GCM secret storage and PBKDF2-HMAC-SHA256 administrator password hashing at 200,000 rounds. No eFuse writes, partition changes or HTTPS. The encryption key resides in ordinary NVS; physical flash extraction or unauthorized firmware can recover secrets. Local HTTP can expose credentials to an observer on the management path. Use trusted management networks, unique per-device VPN credentials, restricted destination/port firewall policies and an isolated Wi-Fi network. Revoke the peer and rotate affected credentials if a device is lost. Protect backups and physical UART access. Do not claim resistance to physical extraction.

NVS initialization errors must preserve the existing partition rather than silently erase credentials. Deliberate physical factory reset remains supported. A fresh claim/reset test on a spare or securely backed-up device remains an acceptance gate.

## C6 recovery gate (2E)

Board: Waveshare ESP32-P4-WIFI6-DEV-KIT. Vendor [FAQ](https://docs.waveshare.com/ESP32-P4-WIFI6-DEV-KIT/FAQ) and [board documentation](https://www.waveshare.com/wiki/ESP32-P4-WIFI6-DEV-KIT). The reported coprocessor version 0.0.0 is not proof of the actual installed version. Current P4 runtime reports host 2.13.0; manifest pins package 2.13.1. Preserve the working image. Identify exact board revision, factory C6 image and flash layout, confirm vendor-supported programming access and recovery procedure, and verify a backup before selecting a matching ESP-Hosted slave build. Do not flash a generic C6 image or infer compatibility from package version alone. After a supported update validate SDIO transport and buffer metadata, AP and station, Wi-Fi rollback/recovery, VPN, Beast, MLAT, and USB continuity. No coprocessor update is performed by this commit.

## Diagnostic acceptance (2F)

Boot timing separates password KDF and AEAD self-test time; no security rounds changed. Late diagnostic wakeups now report elapsed FreeRTOS ticks, delay count and longest individual wall-clock sleep. Compare tick elapsed time with monotonic elapsed time before attributing a delay to task starvation or tick loss. Do not raise diagnostic task priority without evidence or change RF task affinity. Record USB/DSP/Beast drops and MLAT successes independently. Raw third-party logs still require local review before sharing.

## Consolidated acceptance (2G)

Baseline d7bace2: operator confirmed clean web interface, Beast and MLAT recovery, synchronized feedback; serial capture showed 11/11 successful polls, no reported USB/DSP/Beast drops, and one delayed diagnostic wakeup. All three build profiles and offline tests passed for that baseline. These results do not validate subsequent firmware. Record the exact flashed commit and CI result, verify existing credentials and UI, repeat interrupted Wi-Fi/VPN/feedback and reboot checks, then run 12–24 hours uninterrupted. Compare RF sample rate, drop counters, memory floor, MLAT synchronization and recurring out-of-order timestamps. Factory reset on a spare or recoverable device and C6 recovery remain unverified. Do not claim full hardware acceptance until these checks are documented; C6 mismatch remains a known caveat, not evidence of a failed RF pipeline.

## PR 31 hardware checklist

Record pass, fail or untested for each item. Identify the exact source revision, local changes, image digest, IDF version, P4 revision, profile and elapsed time. Record sanitized counts and timings only. Obtain separate authorization for device, network and reset operations.

- [ ] Boot an already configured receiver. Record both crypto timing fields, time to dashboard and first Beast connection. Compare with the earlier 12,544 ms observation under matching conditions. Verify a correct password works, an incorrect one fails and saved credentials survive restart.
- [ ] Verify protected AP association and physical credential retrieval privately. Check invalid console input cannot dispatch a suffix. On an authorized test unit verify password change, session invalidation, provisioning rollback and physical reset. Never reset an in-service unit for this check.
- [ ] Check public map origin, positions, track expiry and bounded health. Check logged-out, wrong-origin and expired sessions cannot read diagnostics or change mode. Verify private status and settings stay private.
- [ ] In System refresh diagnostics, apply each mode, inspect at least two complete reporting intervals, then reboot from Debug and confirm Normal. Check late-wakeup warnings, startup timing and MLAT feedback remain available. Review serial output and diagnostic downloads locally for sensitive values.
- [ ] On each applicable profile verify station reconnect, dashboard availability, USB unplug/replug, Beast reconnect, queue recovery and absence of stale replay. Verify LAN has no VPN capability, VPN restricts routes and maintenance allows only the configured management peer.
- [ ] With authorized downstream observation, compare actual MLAT synchronization, feedback freshness, loss and recovery. Record timestamp anomalies independently. Leave timestamp ordering and C6 firmware unchanged.
- [ ] Run 12–24 hours uninterrupted on the candidate. Record sample rate, validated frames, USB/DSP/queue/Beast loss, reconnects, heap minimum, largest free block, task delays and reset reason. Investigate unexplained drops, recurring timing errors, resets or declining memory before acceptance.
- [ ] Record the C6 version warning, untested recovery cases, CI results and operator disposition. Keep advanced demodulation deferred until PR #31 acceptance and merge.

## SDIO receive queue follow-up

The December 13–15 maintenance soak included one reported SDIO receive queue error. No timestamp, recurrence pattern or direct association with frame queue loss was established. Treat the Hosted SDIO receive queue separately from the USB IQ ring, validated frame queue and TCP sender queue. During the [retest](HARDWARE_VALIDATION.md#login-isolation-acceptance) record sanitized event counts and times alongside station, VPN, feedback and Beast behavior. Keep the C6 image intact. Version identification, board-specific backup and recovery remain deferred under the C6 recovery gate.

## PR 31 extended reliability acceptance

**Passed for the tested maintenance image, December 15–17, 2026.** The operator supplied aggregate results independently calculated in ChatGPT from 280,155 serial log lines. This record uses those aggregates without importing the log. The receiver ran 48 h 6 min 59 s without an unexpected reboot. This satisfies the operator's 48–50 h reliability gate. The earlier plan targeted a full 50 h 16 min and no unplanned reconnects. The shorter run included one spontaneous outage, accounted for below. This disposition covers sustained operation and login isolation only. Other checklist items require their own evidence.

The December 15 local build used ESP-IDF 6.0.3, ESP32-P4 minimum revision 3.01 and the maintenance overlay on VPN. It identified itself as `ba05628-dirty` at base `ba05628a7bc02795271f726ee36998fec557d6fd` with uncommitted PR changes including login isolation. The preserved pair in `kat-local/reliability31-maintenance` matches the local validation record.

| Artifact | SHA-256 |
|---|---|
| adsbin.elf (operator-identified) | `8B500DBFE194EADDBC8336470698B970EB3B4A9BF29B5B899904919D90E78E22` |
| adsbin.bin (1,260,064 bytes) | `1E8EBA7556D71382F91A71343FBEBEEAD4AD1771A5746CDD9E7CD60814ADF36C` |

The dirty version cannot uniquely identify a source tree. No contemporaneous clean commit or complete hashed source snapshot was supplied. See [local validation](HARDWARE_VALIDATION.md#pr-31-final-local-validation) for the separate rebuild. No subsequent artifact inherits this hardware result.

### Acquisition and processing

| Measure | Result |
|---|---|
| RF windows and validated Mode S/ADS-B frames | 17,316 windows, 4,168,227 frames |
| USB transfers and bytes | 21,139,277 transfers, 692,691,828,736 bytes |
| IQ pairs and mean sample rate | 346,345,914,368 pairs, 1,999,987 SPS |
| Valid frames/s | 24.07 average, 105.39 peak |
| USB intervals | 8.192 ms mean, 10.140 ms maximum, zero over 12 ms |
| USB, DSP, frame queue and local traffic drops | Zero each |
| Incomplete frames, short transfers, resubmission failures and demodulation pressure events | Zero each |
| Sampled peak depths | Frame queue 17/256, Beast 5 |
| Demodulation stack headroom | 2,052 bytes |

Rates above are the supplied averages. Dividing the reported totals by all 173,219 seconds of uptime gives 1,999,468 SPS and 24.063 frames/s. Exact averaging intervals are unavailable.

The [prior 50 h 16 min run](PERFORMANCE_BASELINE.md) saw about 4.115 million validated frames and 599 frame queue drops in two bursts. Neither loss burst pattern nor the previously observed authentication-associated stalls recurred. Maximum observed Beast queue age fell from 14,844.231 ms to 184.735 ms, about 98.76%. Durations, traffic volumes and conditions were comparable but unequal. These observations do not prove a single cause for the earlier stalls.

### Login isolation and forwarding

All 11 completed authentications dispatched completion and released the request. Ten overlapped Debug windows. Duration ranged from 15.506 to 19.002 s with 6,176 bytes of worker stack headroom. During monitored login windows there were zero frame queue drops and maximum Beast age was 45.357 ms (8.466 ms for the final operation's overlapping windows). The operator confirmed continuing public map updates. Window maxima include other work in those windows.

Traffic accepted and processed 4,168,121 frames. Beast sent 4,168,108 (99.99969% within complete traffic windows). The other 13 occurred offline. Beast recorded zero queue drops, backpressure events, partial writes or failed frame writes. RF and traffic reporting windows have different boundaries. Subtracting the two totals does not measure loss.

### December 16 network recovery

| Time | Event | Elapsed |
|---|---|---|
| 03:00:28 | Wi-Fi disconnected, reason 4 | 0 s |
| 03:00:32 | Reassociated | 4 s |
| 03:00:33 | DHCP acquired | 5 s |
| 03:00:35 | WireGuard handshake | 7 s |
| 03:00:36 | Beast TCP reconnected | 8 s |
| 03:00:39 | MLAT feedback restored | ~11 s |

Acquisition and demodulation continued without internal drops. The cause remains unknown. The second 24 hours had no further Wi-Fi disconnects, Beast reconnects or offline frames.

### Memory in bytes

| Measure | Initial | 24 h | Final |
|---|---:|---:|---:|
| Free internal heap | 171,111 | 169,911 | 169,911 |
| Largest internal block | 129,024 | Unreported | 124,928 |
| Free PSRAM | 33,206,684 | Unreported | 33,206,856 |
| Largest PSRAM block | 33,030,144 | Unreported | 33,030,144 |

Minimum-ever internal heap was 135,192 bytes. A sampled dip to 162,091 free and 94,208 largest internal block recovered by the next ten-second window. No progressive leak or lasting fragmentation was observed. Other workloads or longer runs could reveal leaks.

### Feedback and remaining observations

MLAT finished synchronized. Of 16,798 attempts, 16,767 succeeded (~99.815%) and 31 failed. One coincided with the December 16 outage. Thirty occurred around 00:30–04:39 on December 17, predominantly `reply_missing_or_invalid`, with one `tcp_connect_wait`. Successful replies resumed automatically within about 10–23 s of logged failures. The December 17 events had no corresponding Beast reconnects or RF drops. Missing or invalid responses leave synchronization unconfirmed. Low traffic can affect synchronization but cannot explain communication failures on this evidence.

Defer separate DietPi investigation to correlate sanitized poll stages with service availability, response validity and network timing under separate authorization. Keep timestamp ordering unchanged. The existing C6 compatibility warning, occasional HTTP client socket warnings, missing favicon and Apple touch icon requests, and slow isolated password verification remain observations. The log review recommended no firmware change.

## Version 1.0 candidate

The December 15?17 maintenance run remains useful historical evidence for the original image and login isolation. It cannot validate changed callbacks, storage handling, feedback parsing or any candidate binary. No new hardware result. Follow the [single-receiver gates](HARDWARE_VALIDATION.md) before any later maintenance. Record untested items explicitly, including C6 identity, signed OTA, physical reset and long-duration behavior. Use the [release checklist](V1_READINESS.md) for review.
