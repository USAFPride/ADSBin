# USB acquisition validation — November 29, 2026

## Validated baseline

Hardware: ESP32-P4 rev 3.2, 400 MHz, 32 MiB PSRAM; ESP-IDF 6.0.3. RTL-SDR V3 and NooElec NESDR Nano 2, 1090 MHz, 2 MS/s, fixed gain 49.6 dB. Tested firmware checkpoint: `d45e668` (source), running ELF hash prefix `ebcb2b1b0`. Subsequent cleanup needs a fresh build and RF smoke test.

Build settings (local sdkconfig, not a change to repository defaults):

```ini
CONFIG_ADSBIN_MLAT_EXPERIMENTAL=y
# CONFIG_ADSBIN_MLAT_CALIBRATE_THROUGHPUT is not set
CONFIG_USB_HOST_HW_BUFFER_BIAS_BALANCED=y
CONFIG_USB_HOST_DWC_DMA_CAP_MEMORY_IN_PSRAM=y
```

Select the appropriate chip revision for the actual board. The local v3.2 board needs a v3-compatible image; unrelated revision-default edits are deliberately excluded.

## Driver changes

- Correct low resampler register address to page 1 offset 0xA1.
- Keep five validated digital initialization writes (0x0193=0xF0, 0x0194=0x0F, 0x0111=0, 0x0104=0, 0x0061=0x60).
- Allocate two 32 KiB URBs per device. Submit one initially; slot 0 attempts the second after a full completion, with single-URB fallback. Nominal full URB interval is 8192 us at 2 MS/s.
- Remove temporary hardware counter mode and private callback timing/heap logging. Periodic heap scans and logging on the USB client task correlated with recurring acquisition gaps; do not reintroduce them there. Retain public RF/USB stats, sparse IQ diagnostics and completion gap counters, reported outside the USB task.
- Retain automatic recovery for unexpected faults, cancellation timeout fail-stop (`abort()`), and deinit timeout guard. Power down before replacing an SDR; live hot-swap is not a supported validation requirement. Recovery under unexpected failure remains a limitation, not a newly proven behavior.

## Test evidence

Before the additional digital initialization, sustained acquisition was approximately 1.8 MS/s. After initialization it approached 2 MS/s, with residual periodic gaps. Disabling USB-task housekeeping diagnostics removed the recurring >12 ms gaps in the observed RF windows. Hardware counter testing showed a marked reduction in detectable discontinuities; modulo-256 counter testing cannot prove absence of all losses.

V3: observed approximately 2 MS/s and 8192 us average completion gaps. MLAT reports Nov 29 11:02–14:47 local: initial clock unstable and one out-of-order timestamp; 13 of 14 available subsequent reports synchronized (13:17 report unavailable), with no subsequent clock instability or ordering warnings reported. Peak 84 synchronized receivers. One unsynchronized report had zero ADS-B aircraft used; synchronization recovered without intervention.

Nano 2: observed 2,000,013 SPS and 8191 us average gap in initial RF report, no reported USB/DSP drops or >12 ms gaps in that report. MLAT reports 15:02–16:02: initial clock unstable and one out-of-order timestamp; all four subsequent reports synchronized (48, 23, 42, 49 nearby receivers), 100% processed, no further clock instability or ordering warnings reported.

These are initial validation results, not a guarantee of continuous synchronization or lossless sampling. Traffic and antenna coverage vary. Actual MLAT position solutions were not verified. No further timestamp algorithm or gain/PPM changes are part of cleanup. Production DietPi feed was kept separate from the test feed.

## Acceptance after cleanup

Build with the validated settings, cold boot with Nano 2, check second URB acceptance, approximately 2 MS/s, nominal 8192 us gaps, zero recurring >12 ms gaps, no USB/DSP drops or submit failures, aircraft decoding and Beast forwarding. Monitor subsequent MLAT reports for synchronization and timestamp ordering. Repeat a cold boot with V3 if needed. Do not merge until build and smoke-test results are reviewed.

## Offline boundary regression

Run python tools/bench/native/run_usb_tests.py --historical with the merged object available. The in-memory ring and USB mocks exercise the extracted callback, gap handling and cancellation, including one-byte and empty transfers, odd followed by full, overflow, sequence wrap, repeated interruptions, submit failure, stall, removal and cancellation. Only the historical comparison expects loss. Physical DMA alignment, completion ordering, host cancellation and successful re-enumeration remain hardware gates.

## RC2 interruption matrix

| Input or state | Action before further delivery |
|---|---|
| Successful full, short, one-byte or zero-byte completion | Join or retain pending I. Do not reset solely because a transfer was short. |
| Ring overflow with known input length | Advance complete pairs, preserve any trailing I and expose the sequence gap. |
| Error, timeout, transfer overflow, unexpected cancellation, stall, invalid length or failed active resubmit | Discard pending I, invalidate timing, request bounded light recovery. Retire later queued completions without delivering them. |
| Second-URB probe rejected while primary remains active | No submitted data lost. Continue the primary pipe. |
| Deliberate cancellation or stop | Drain outstanding transfers. Require normal FIFO reset before next stream start. |
| Removal or failed light recovery | Full teardown. Require device adoption and start sequence before delivery. |
| Silent stall | Existing progress watchdog requests light restart. |

The host error parser clears the reported URB length on packet failure. Endpoint clear alone supplies no I/Q synchronization. Light recovery drains the pipe, clears the halt, writes EP-A 0x1002 then 0x0000, pulses demodulator reset on and off, then submits. Each failed reset step blocks submission. Normal start resets EP-A before submission. A reset epoch invalidates the old sample clock for the boot. Never infer lost sample count from callback time. Physical phase after reset still requires verification.
