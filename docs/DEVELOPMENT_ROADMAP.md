# Development roadmap

## Version 1.0

PR #31 merged at 8f4dd2c41138be0b854e318ff25fb570bdefaa43. Use this control for [offline regression](BENCHMARK_RESULTS.md). The [release checklist](V1_READINESS.md) requires independent review, CI and separate acceptance on the single receiver. USB boundaries and credential recovery take priority over sensitivity changes.

## Closed advanced demodulation research

| Priority | Work | Evidence required |
|---|---|---|
| 1 | Identical IQ replay against baseline, original antirez/dump1090, Adafruit and readsb where input compatibility permits | Reproducible corpus, exact versions and settings, message-level comparisons |
| 2 | Optimize preamble detection and rejection | Candidate count, sensitivity, false acceptance, cycles |
| 3 | Confidence-weighted bit recovery | Recovery gain by signal level and DF, strict validation |
| 4 | Three-tap pulse modeling | Timing/noise sweep and measured cost |
| 5 | Budgeted Viterbi recovery | Selective invocation, bounded work and candidate validation |
| 6 | Investigate 2.4 MS/s | USB/DSP throughput, sustained timing and MLAT integrity |
| 7 | Multi-phase bit slicing | Phase sweep, recovery gain, physical timestamp preservation |

The table records the original research questions. Keep the replay tools, aggregate evidence and separate research archives. Close the implementation track. Reject adaptive detection and direct write. Defer confidence, three-tap, Viterbi, multi-phase, readsb and 2.4 MS/s. The best unconfirmed gain was one event in 9,932.

Reopening requires new evidence. Require 100% control retention and no additional incorrect or duplicate events. A decoder efficiency proposal needs at least 5% repeatable processing savings on target. Additional complexity needs independently supported reception gains of at least 5% for at most 5% added cost. Preserve timing and queue behavior.

Keep timestamp ordering under observation. External feedback investigation and any C6 change require separate authorization. Defer HTTPS, hardware-backed storage, ForeFlight/GDL90, UAT and GPS/ownship. No new OTA design is planned.
