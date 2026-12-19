# Architecture

ADSBin is a standalone ground-based 1090 MHz Mode S / ADS-B receiver, not an airborne GDL90/ForeFlight system. Target: Waveshare ESP32-P4-WIFI6-DEV-KIT, P4 rev 3.2 observed, 400 MHz, 16 MB flash and 32 MB PSRAM; onboard ESP32-C6 Wi-Fi via SDIO. Toolchain ESP-IDF 6.0.3, minimum P4 rev 3.01.

```text
Antenna -> RTL-SDR -> USB bulk IQ -> bounded IQ ring -> demodulation (core 0)
    -> Mode S frame queue -> decode / traffic (core 1)
    -> Beast TCP sender -> trusted LAN or restricted WireGuard -> existing feeder
    -> local tracking / authenticated management / public read-only map
Downstream MLAT status -> authenticated-token feedback worker -> status display
```

| Area | Source |
|---|---|
| USB acquisition, recovery | components/usb_rtlsdr |
| Preamble, PPM, candidate recovery | components/demod1090 |
| Mode S decoding / CPR | components/modes_decode |
| Pipeline orchestration | main/adsbin_app.c |
| Beast and VPN | components/remote_beast |
| Wi-Fi setup | components/wifi_link |
| Persistent settings | components/config |
| Credential vault | components/device_security |
| Local dashboard | components/web_ui |
| Host and native regression | tools/bench |
| Build validation | tools/validation |

Current stream: unsigned interleaved 8-bit IQ, 2 MS/s (4 MB/s), 16,384 pairs per block, nominal block duration 8.192 ms. USB and DSP must never wait for the network. Preserve original physical sample origin when recovering timing hypotheses; invalidate timestamps on known acquisition discontinuities according to existing policy. Downstream feeder performs submission and MLAT processing; ADSBin does not independently compute network MLAT positions.

Build profiles: LAN, VPN, maintenance. VPN never falls back to unencrypted LAN forwarding. Public map uses narrowly allowlisted read-only endpoints; private management remains authenticated.

See [deployment](REMOTE_RECEIVER.md), [USB validation](USB_ACQUISITION_VALIDATION.md), [MLAT timing](MLAT_TIMESTAMP_INTEGRITY.md), [feedback](MLAT_FEEDBACK.md), [map](LIVE_AIRCRAFT_MAP.md) and [security](SECURITY_POLICY.md).

## Production diagnostics

The authenticated System page posts a literal JSON string to `/api/system/logging`. Use the existing session, host and same-origin JSON checks. The only accepted bodies are `"Normal"`, `"Detailed"` and `"Debug"`. Read `logging_mode` from authenticated `GET /api/system/diagnostics`. The setting is device-wide, lives in RAM and resets to Normal on every boot. Logout ends management access and leaves the current setting in effect.

| Mode | Periodic output after the first complete window |
|---|---|
| Normal | One compact health line at most once per minute with sample rate, validated total and USB, DSP, frame and local queue drops |
| Detailed | Ten-second RF, traffic, Beast, position, CPR and memory counters |
| Debug | Detailed plus USB timing, Beast performance, demodulation profiling, recovery, shadow, contrast, acquisition and DF statistics |

All modes retain startup timings, state changes, MLAT feedback, warnings and errors. Cadence is nominal and late windows do not trigger a burst. The diagnostic task reads the atomic mode once per window and updates counter baselines even when reports are suppressed. A mode change takes effect on the next report. No SDK-wide debug switch, network logging, persistent log storage or RF callback formatting was added.

The 1090 receiver applies tuning at stream startup. The unused live retune API, EEPROM identity buffers, configuration replacement, gain setters/getters and RAM reset API were removed. Out-of-tree callers of these C APIs would need updating. Existing NVS keys, legacy account layout, migration cleanup, stream start/stop, recovery and physical factory reset remain in place.

## PR 31 reliability audit

The maintenance build uses preemptive FreeRTOS at 1 kHz with time slicing and 25 priorities. Larger numbers take precedence. The table covers application tasks on the receive, forwarding and management paths. Check the generated configuration against the deployed profile when comparing measurements.

| Owner | Core / priority | Queue, ownership and waits |
|---|---|---|
| USB host and completions | 0 / 23 | Driver recursive mutex protects device state, stats and serialized control. Eight-block sizing for a no-split IQ ring. Zero-wait acquisition and immediate commit. Overflow counts failed deliveries. |
| Demodulation | 0 / 22 | Returns the borrowed IQ block after magnitude copy. Stats mutex protects short snapshots and updates. Validated frames go by value into a 256-entry frame queue with zero send wait. |
| Decode | 1 / 5 | Waits for a frame, offers it to Beast before local decode. Receiver-reference snapshots use short critical sections. Mode S decode has a single owner. Local offers to the 128-entry message queue never wait. |
| Traffic | 1 / 6 | 100 ms queue receive timeout, roughly one-second aging. Table mutex serializes ingest, aging and snapshots. Web collection runs under the table lock, response I/O follows unlock. |
| Beast TCP | 1 / 6 | Separate 256-entry sender queue in these profiles. Zero-wait offers and offline discards. Up to 100 ms receive wait, batches up to 16, nonblocking writes with a two-second batch deadline and 50 ms select waits. Connection failures drain stale backlog. |
| Feedback | 1 / 3 | No RF queue consumer. Reads saved settings and vault token, leases VPN route when required, two-second connect/write/read deadline, then ten-second delay per poll. Small spinlock for published state. |
| Network | lwIP unpinned / 18, WireGuard 1 / 4 | TCP/IP callbacks and task notifications serialize tunnel operations. Short route critical sections and leases protect route state. Station retry/test/scan/provision workers run on 1 / 4. No network I/O on the decode offer path. |
| HTTPD | 1 / 5 | One 12 KiB task, five-second send and receive timeouts per operation. HTTPD owns sessions, origin checks and rate limiting. Slow request reads or sends can delay later requests. |
| Login verification | 1 / 1 | First valid-form login creates one persistent 8 KiB worker. One HTTPD async request, fixed 64-byte password slot, no backlog. Notifications hand off work. Completion is posted to HTTPD, then the worker releases the async request. |
| Diagnostics and console | 1 / 2 | Separate tasks. Diagnostics use monotonic ten-second deadlines and at most 250 ms requested sleep slices. LED and temperature task runs at 1 / 1. Physical reset worker is 1 / 3 and reboot worker 1 / 4. OTA trial task is outside these builds. |

### Findings and limits

A full frame queue proves decode did not keep up with arrivals. It does not identify why. At the aggregate rate of about 23 frames/s an empty 256-entry queue can fill in roughly eleven seconds without service. Bursts and starting occupancy matter. Before isolation a normal login monopolized the only HTTP handler during production PBKDF2 and held the vault mutex, blocking feedback token access. It could preempt diagnostics. Equal-priority decode should still receive time slices and higher-priority traffic and sender tasks should preempt HTTP when runnable. They do not take the vault mutex. Direct starvation of all three by PBKDF2 alone is unproven.

Other candidates include ingress bursts, scheduler or tick delays, shared hardware crypto or system locks, logging and socket stalls, traffic table contention, NVS activity and lwIP/SDIO load. A blocked socket normally yields CPU. The HTTP errors could be effects of timeouts. The separate December 14 backpressure cluster is consistent with transient network congestion. The supplied evidence does not justify larger queues or changes to RF priorities.

### Timing and counter interpretation

- RF counters accumulate from startup or explicit stats reset. USB total blocks count successful ring deliveries. DSP drops estimate sequence gaps, so do not add them to USB drops as independent loss. USB callback gaps below 100 ms feed gap mean/maximum, larger gaps are counted separately. Sampled pre-stats time excludes lock and resubmit. Pressure means less than 65,536 free ring bytes after return, high pressure less than 32,768. Profiles fold every 128 blocks and can appear in a later window.
- Validated counts precede the frame offer. Emitted counts successful sends. QDROP counts full-frame-queue rejections. Local drops refer only to failed message offers. Local ingest and aging maxima and sampled depth are exchanged once per diagnostic interval. Traffic and CPR counters are differenced. Counter snapshots across components are not transactional.
- Beast sent counts complete encoded frames accepted by TCP writes, not downstream receipt. Dropped means a full sender queue. Offline includes disconnected offers and draining. Failed frames include encoding failures and unfinished batch members after write failure. Reconnects count successful connections after the first. Backpressure counts EAGAIN/EWOULDBLOCK occurrences. Queued and inflight are gauges. Socket error is the last recorded code, cleared on connect. The Debug report differences sent, dropped, offline, writes, batches, backpressure, partial writes, failed frames and reconnects. Existing depth, send-call duration, age and sender gap peaks are lifetime maxima, retained across reconnects and mode changes.
- Beast age is capture-derived frame time through sender dequeue, including upstream delays. The origin uses USB callback time plus sample offsets, so it is approximate. Negative ages clamp to zero. It is independent of 12 MHz Beast timestamp generation. Sender gap spans connected loop starts, including the receive wait and prior batch work. Disconnects restart the loop clock. Peaks alone cannot date a stall.
- Feedback publishes 0 unknown, 1 synchronized, 2 synchronizing and 3 disconnected. Disabled is derived from effective policy. Missing connectivity, obsolete connection, invalid or older-than-30-second feedback gives unknown. Attempts begin after prerequisites and credential validation. All valid protocol states including unknown count as successes. Failures follow unsuccessful attempted polls. Last-success age is since any valid response, initially -1. Counts persist until reboot. A stage change or every sixth poll reports them.
- `wake_late_us` is lateness against a deadline, not time spent hashing. `sleep_us` covers the sleep loop, `max_sleep_us` its longest individual delay. Compare tick time and wall time. Snapshot durations follow wakeup, and report duration follows snapshots. A delayed report can span more than ten seconds.
- New `pipeline_timing` shows monotonic end time, sampled frame depth at dequeue (remaining plus one, capped), frame overflow delta and per-interval peak decode age, Beast age and sender gap. Peaks are independently exchanged at each successful diagnostic sample, including Normal mode. Detailed and Debug print them every sample. Normal prints on drops or a late wakeup. Sampling can miss a full queue. The same drops also appear in RF statistics, so count them once. `auth_timing` uses the same boot-relative microseconds for acceptance, verification/storage calls and request completion. Account elapsed time includes storage, scheduling and instrumentation. Dispatch/release flags are transport results, not login outcomes.

The [December reliability results](PRODUCTION_ACCEPTANCE.md#pr-31-extended-reliability-acceptance) cover concurrent login, reception and recovery. The worker serializes only verification requests. HTTPD still owns session issuance and the retry deadline. A successful result older than 60 seconds cannot issue a session. This age check does not cancel a stalled HTTPD callback.

## Receiver integrity at version 1.0

The USB host owns each transfer buffer until completion. Before resubmission, copy complete pairs to the borrowed ring slot. Save at most one unpaired I byte by value across successful transfers, including a zero-length completion. The next byte supplies Q. Sparse diagnostics skip that Q. Advance the pair index and block sequence even on ring overflow. A known drop leaves a measurable hole. Never estimate missing samples from callback time.

For an unknown interruption, discard pending I and keep clock validity false for this boot. A separate gap flag stays pending through pressure until delivery. Demodulation clears its private tail before using that block even if validity was already false. This is the only demodulation task change. Sequence continues modulo 2^32 across restart. Full teardown wins over a simultaneous light restart. No task, buffer, threshold, recovery search, calibration or clock conversion change.

The existing diagnostic levels and sampled counters remain available. Prior profiling and research images stay separate. The standard builds contain no new profiling loop. See [readiness](V1_READINESS.md) for resource limits.

## RC2 recovery boundaries

A failed completion can hide transferred bytes. Keep subsequent completions out of the ring until FIFO restart or a fresh device start. Successful short reads and software ring drops retain byte phase. See the [interruption matrix](USB_ACQUISITION_VALIDATION.md#rc2-interruption-matrix).

The station reader runs at startup before HTTP and in the exclusive test worker. The single HTTP handler dispatches provisioning and configuration saves. The generic pair writer rejects active test and provisioning workers. Both paths publish the SSID last. Keep this serialization if the HTTP architecture changes. See [station save recovery](SECURITY_POLICY.md#station-save-recovery).
