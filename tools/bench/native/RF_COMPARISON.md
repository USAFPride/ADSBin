# Controlled local RF comparison
Use a dedicated spare SDR with the same antenna/feedline. Do not interrupt a
production feeder. Keep 1090 MHz and 2 MS/s fixed. Record unsigned interleaved
8-bit IQ outside the repository (60 seconds = 240 MB).

```sh
rtl_sdr -d <spare-device-index> -f 1090000000 -s 2000000 -g 38.6 -n 120000000 <local-path>
```

Repeat at supported gains near 28, 38.6, 43.9 and 49.6 dB. Interleave settings
over several rounds. Compare validated messages, DF17/18, clipping and CPU
cost. Traffic variability confounds separate RF captures.

```sh
python tools/bench/native/replay_iq.py --self-test
python tools/bench/native/replay_iq.py <local-path>
```

Compare decoder variants on each identical recording. Host CPU time is not
ESP32 cycle time. Synthetic noise tests do not establish real-world false
acceptance rates. Reference-primary, two-bit CRC and longer ICAO trust remain
experimental. Keep captures, device serials and decoded payloads local.

## Continuous regression

Use Python 3.11+, GCC and the PR #31 Git object. Keep the private UTF-8 JSON manifest outside Git. Supply four ordered [absolute path, historical SHA-256] arrays within one array. Each distinct input must be 480,000,000 bytes. Never regenerate expected checksums from test inputs. Run from the repository root.

~~~powershell
python tools/bench/native/run_stream_tests.py --noise
python tools/bench/native/unified.py --manifest $PrivateManifest
~~~

Only the parent may run the temporary native probes. Their pipes contain private events. Keep recordings, manifest, executable inputs, event streams and sidecars outside the checkout. Report aggregates only. B0 is extracted from the merge and control from current source. The duplicate heuristic looks for repeated bytes within a frame span.

Repeat --reference for each decoder/recording pair. Supply only reviewed offline output. No reference binary is launched by this importer. A reference is a private JSON file using these fields.

| Field | Required value |
|---|---|
| decoder, revision | dump1090, adafruit or readsb and the full 40-character source commit |
| license, build, options | Verified license and notice scope, toolchain/build flags, exact replay and correction options |
| iq_sha256, rate, format, converted | Matching private digest, 2000000, cu8, false |
| binary, binary_sha256 | Absolute executable path and digest |
| events, events_sha256 | Absolute path and digest of a UTF-8 JSON Lines file of validated messages only |
| origin, validated_only | pair or none, true |
| cpu_s, wall_s, peak_bytes | Optional native process CPU and elapsed seconds and peak working set bytes |

Each events row contains hex (7 or 14 bytes as hex with parity), sample (zero-based preamble pair index, omitted for none) and optional boolean corrected. Leave unknown correction data absent. No headers or other rows. If only validated AVR frames are available, strip the literal leading star and final semicolon and use origin none. Do not convert arrival time or a free-running clock to sample number. For a verified 12 MHz sample-derived counter use the documented start offset, unwrap first and require an exact multiple of six ticks. Reject outputs with unverified validation status or filtering. JSON hashes bind files to declared metadata. They cannot prove licensing, rate or actual binary execution.

The report includes a payload multiset comparison for every decoder. With no origins, exact matches, extras, misses, conflicts, duplicate and offset measures remain null. With origins, count exact sample and byte matches first, then count one-to-one residual equal payloads within one pair separately. Never turn disagreements into truth labels. Preserve legitimate repeated transmissions. External corrected flags may follow different definitions and are not interchangeable with a specific ADSBin CRC repair. The unique count is the union of nonzero, nonbroadcast DF11/17 explicit addresses, excluding DF18 and address-parity-only reports. It estimates observed identities, not independently verified aircraft.
