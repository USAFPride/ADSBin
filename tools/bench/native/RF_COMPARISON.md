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
