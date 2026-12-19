# Decoder benchmark protocol and results

The four private recordings establish a regression control. Aircraft truth and target cycle cost remain unknown.

## Protocol
1. Freeze approved baseline SHA and exact candidate SHA. Record upstream comparator revisions, licenses, executable versions, settings and output normalization.
2. Record representative unsigned interleaved 8-bit IQ on a dedicated spare SDR, 1090 MHz. Keep captures private. Include weak/strong signals, quiet/noisy periods and heavy traffic. Hash captures locally; record nonidentifying corpus labels. Do not disrupt production feeders.
3. Run every compatible decoder on the identical byte stream at its actual supported sample rate. Original dump1090 is a 2 MS/s reference; readsb's typical RTL path is 2.4 MS/s. For incompatible rates use separately labeled native-rate tests or a documented resampling method with limitations; do not feed mislabeled data or treat separate live captures as paired.
4. Compare unique messages with time/DF/payload normalization, valid counts by DF, recoveries, known-truth misses and false acceptances. Independent decoder agreement is useful but not ground truth. Include synthetic noise, known injected frames, bit errors, phase/edge boundaries and mixed-signal cases. Track CRC/ICAO policy differences.
5. Run ablations and the combined candidate, record CPU time on host and cycles/pressure on P4 separately. Measure worst-case sustained throughput, memory, queue/drop behavior and timestamp continuity.
6. Keep gains, capture duration and processing options controlled. Use multiple captures and report variability. Report negative results and retain baseline fallback.

Existing tooling: [RF comparison](../tools/bench/native/RF_COMPARISON.md), [recovery acceleration](../tools/bench/native/RECOVERY_ACCELERATION.md), tools/bench/native/replay_iq.py and native regression scripts.

```sh
python tools/bench/native/replay_iq.py --self-test
python tools/bench/native/replay_iq.py <local-iq-path>
```

## Results ledger

| Comparison | Status |
|---|---|
| Approved ADSBin vs original antirez/dump1090 | Historical paired 2 MS/s replay below |
| Approved ADSBin vs Adafruit | Not measured |
| Approved ADSBin vs readsb | Not measured |
| Seven-priority candidate ablation | Closed after 2 MS/s ablations, with rate change deferred |
| 2.4 MS/s P4 sustained operation | Not validated |

For each run record date, revisions, corpus/rate, options, reference truth, valid count, misses, false accepts, CPU/cycles, drop counts and notes. Publish aggregate nonidentifying results only.

The [December reliability results](PRODUCTION_ACCEPTANCE.md#pr-31-extended-reliability-acceptance) measure live receiver continuity. Different aircraft populations and RF conditions preclude using the two soaks as a paired sensitivity or decoder accuracy benchmark.

## Version 1.0 regression and research closure

All four original SHA-256 values matched before replay. Each recording contains 240 million CU8 pairs. Fresh native processes start with empty caches. The merged and candidate conversion, scanner and validation paths matched in insertion order including origins, bytes, recovery flag, scores and levels. Every checked tick matched six times the pair index modulo 2^48. No additional, missing, shifted, conflicting or suspected duplicate events were observed. The scanner harness bypasses live USB and network scheduling.

| Recording | Merged | Candidate | DF17 | DF18 | Recovered after initial validation failed |
|---|---:|---:|---:|---:|---:|
| R1 | 481 | 481 | 233 | 0 | 119 |
| R2 | 3694 | 3694 | 1022 | 0 | 969 |
| R3 | 2857 | 2857 | 882 | 0 | 752 |
| R4 | 2900 | 2900 | 1020 | 0 | 819 |
| Total | 9932 | 9932 | 3157 | 0 | 2659 |

Twenty distinct explicit addresses across recordings. No real DF18 coverage. The recovery flag covers multiple methods. No independent correctness inference follows from agreement.

Historical [Batch 2A](BATCH_2A_RESULTS.csv) and [unified runs](UNIFIED_RESULTS.csv) retain resource data for their original environments. B1 reordered checks, B2 ranked confidence, B3 three-tap, B5 phase and B6 combined each matched control. Adaptive retained 7,973, lost 1,959 and added one. B4 Viterbi and all paths each added the same unconfirmed R4 event (about 0.010%). None qualifies.

The earlier independent 2 MS/s antirez replay accepted 7,011 including 2,241 DF17, with 17 explicit addresses and 1,252 corrected flags under its own policy. Payload multisets matched on 6,140 events, 5,918 at identical origins. There were 981 same-origin conflicts. Different validation, correction and block policies limit interpretation. No new comparator port. Adafruit implementation unavailable. See the [ledger](../THIRD_PARTY.md).
