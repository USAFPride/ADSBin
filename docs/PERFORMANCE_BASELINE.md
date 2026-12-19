# Performance baseline

Use PR #31 merge 8f4dd2c as software control. The older captures below are historical. See [candidate measurements](V1_READINESS.md).

The early simulated copy removal saved 5.8% in one host sweep. The implemented direct-write path subsequently increased median CPU seconds from 4.921875 to 5.320312 over six paired passes (+8.10%). Reject it. Keep the original conversion, carry movement, scanner and 2 MS/s rate. No target savings claimed.

A host fixture split 32,768 continuous bytes at every interior position. PR #31 failed all 16,384 odd splits. The candidate failed zero of 32,767. This measures correctness under forced boundaries. Actual transfer incidence and callback cost need hardware evidence.

| Evidence | d7bace2 | 15f8c0e |
|---|---:|---:|
| Observation | Short serial capture (~144 s uptime) | Short startup capture |
| Sample rate | ~2 MS/s | ~2 MS/s |
| USB / DSP / Beast reported drops | 0 | 0 in reviewed windows |
| Average USB gap | 8.192 ms | 8.191–8.192 ms |
| Maximum observed USB gap | 9.453 ms | 9.134 ms in reviewed windows |
| Validated messages/s | 45.7–63.5 | 4.3–16.0 in reviewed windows |
| Free internal heap near end of reviewed windows | 179,659 B | 179,771 B |
| MLAT feedback | 11/11 successful | 10/10 successful at 138 s |
| Boot KDF self-test | Not separately measured | 12.559 s |
| Diagnostic wake delay | 14.153 s | 7.581 s; longest sleep 16.652 s |

These are operator-provided short hardware observations, not matched RF experiments. Different traffic prevents comparing message rates as sensitivity measurements. Zero reported drops is not proof of no hidden SDR FIFO losses. The 15f8c0e capture is not evidence for later map changes. The later 50-hour baseline is recorded below.

CI: d7bace2 passed host/native tests and LAN/VPN/maintenance builds (run 49040262948). Latest observed PR head 6ccb144 passed CI (run 49042545785); hardware validation is not established here.

At 400 MHz a nominal 8.192 ms block permits 3,276,800 cycles on one core. Observed magnitude ~275k cycles and scan ~1.05M cycles per profiled block are indicative only; remaining cycles must also cover USB, interrupts and other unmeasured work. Measure actual worst-case utilization, not theoretical free cycles.

Record future baseline SHA, toolchain/dependency versions, board/SDR model (not serial), sample rate, gain, corpus hash, test duration, counters and CI link. Do not publish private captures or site metadata.

## PR 31 diagnostic delay review

The operator reported three delays of 14.607, 15.978 and 15.483 seconds with zero RF processing drops. No matching login or request timeline was supplied. These durations alone cannot distinguish a missed deadline from a long individual sleep. `wake_late_us` measures time beyond a ten-second deadline. `max_sleep_us` measures the longest actual sleep despite requested sleeps being capped at 250 ms. USB and DSP snapshots follow the wake timestamp.

`rf_diag_task` runs at priority 2 on Core 1. The ESP-IDF 6.0.3 HTTP server runs there at default priority 5. Password verification executes 200,000 PBKDF2 rounds synchronously in that handler while holding the vault mutex. Other management handlers can queue behind it and feedback token reads can wait on the mutex. The diagnostic loop does not acquire that mutex. CPU contention is plausible when the higher-priority task stays runnable. Ordinary map polling does not derive passwords. The historical full-cost boot derivation took about 12.5 seconds, which is insufficient evidence to attribute any individual event to login. The bounded startup vector does not change production login cost.

Use the [controlled retest](HARDWARE_VALIDATION.md#pr-31-public-map-and-diagnostic-timing-retest) to correlate timings. Zero reported RF drops is encouraging but cannot exclude hidden FIFO losses. Scheduling, task affinity and credential cost remain unchanged.

## 50 h 16 min maintenance soak, December 13–15, 2026

Operator-supplied aggregate observations for the **pre-isolation** application `ba05628-dirty` from `kat-local/map31-maintenance`, based on `ba05628a7bc02795271f726ee36998fec557d6fd`. Application SHA-256 `548DB2FF45E7F4787097AE458794CE43DD052D29A2AF96787C9D70A36272E588`, ELF SHA-256 `5F279B6D47C931585C06A3768EA7B41E0BE254A798267C98C577CF35A72AB83F`. Times below are as supplied. No raw credentials, captures or receiver locations are needed.

| Metric | Observation |
|---|---:|
| Debug reporting windows | 17,918 |
| USB and DSP blocks processed | 21,876,610 |
| Validated RF frames | 4,115,499 |
| Frame queue drops | 599 (approximately 0.0146% of validated) |
| Beast frames sent | 4,114,908 |
| USB drops, DSP drops, local traffic drops | 0 each |
| Beast failed frames, reconnects | 0 each |
| MLAT feedback successful / attempted | 17,587 / 17,590 (99.983%) |
| Internal heap and PSRAM | Stable |

| Report time | Wake lateness | Frame queue drops | Concurrent or subsequent observations |
|---|---:|---:|---|
| Dec 13 11:34:44 | 11,505,040 us | None attributed | HTTP send errors and URI failures. Beast age peak subsequently 14,614,924 us |
| Dec 13 13:40:52 | 7,835,440 us | 532 | HTTP socket errors and URI failures. Beast age peak 14,844,231 us and sender gap peak 14,883,955 us. Five DSP pressure blocks in the next report |
| Dec 14 08:07:19 | Unspecified | None attributed | 37 backpressure events and sampled Beast depth peaking at 47 shortly after a feedback connection failure. Recovered without failed frames or reconnect |
| Dec 15 06:56:25 | 11,747,164 us | 67 | Numerous HTTP receive errors |

The two drop counts sum to 599. The validated-minus-sent difference is 591. Subtracting the 599 drops gives 4,114,900, eight fewer than the reported sends. These window sums cannot establish exact conservation. The first diagnostic pass baselines DSP counts before the first Beast delta, snapshots are asynchronous, and frames can cross boundaries. Check aligned cumulative endpoints, queued/in-flight counts and offline discards before assigning the residual. A valid feedback reply can be unknown or disconnected. The feedback ratio alone cannot establish MLAT synchronization.

The isolated SDIO receive queue error has no supplied event timestamp or proven causal connection. See [hardware validation](HARDWARE_VALIDATION.md#login-isolation-acceptance) and the [pipeline audit](ARCHITECTURE.md#pr-31-reliability-audit). This observation supersedes the earlier pending-soak status for this image only.

## Post-isolation baseline

Use the [December reliability results](PRODUCTION_ACCEPTANCE.md#pr-31-extended-reliability-acceptance) for the corrected maintenance baseline and comparison with the loss bursts above. Keep the earlier image as the pre-isolation reference.
