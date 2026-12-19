# ADSBin 1.0 RC2 consolidated correction report

**Ready for PR review. Release and installation remain on hold.** The accepted receiver stays at 2 MS/s and 400 MHz. The changes address reproducible stream-boundary and storage failures and one feedback parsing error. No additional reception path, always-on profiler or new service. No physical access, server test, current advisory lookup or remote CI run.

## Baseline and scope

The local origin/main ref identified the approved PR #31 merge 8f4dd2c41138be0b854e318ff25fb570bdefaa43. The surrounding main checkout was older at 594903f. A separate local clone started clean at the merge on feature/production-hardening-rc2. No newer baseline was used. The package is an uncommitted difference from that object. No experimental patch was applied. Prior working trees, measurements, patches and binaries remain separate.

## Independent review corrections

RC2 supersedes the installation candidate in RC1. The original ADSBin-v1-Hardening.patch with SHA-256 b3e736270a11c68cafc9b2ee02652fa0310462ff7e473c97f3830c0736662f7e and its three image pairs remain in the original workspace and package directory. Apply the cumulative RC2 patch once to clean PR #31. Do not stack it on RC1. The changes relative to RC1 affect the USB driver, station source and header, and authenticated configuration handler. The decoder and cryptographic implementation are unchanged from RC1.

### High severity ? byte phase after a failed transfer

An independent host check against preserved RC1 reproduced an I byte, zero-byte error and three following bytes producing a Q/I pair. A failed USB transfer gives no reliable byte phase. In the local Espressif USB component, src/hcd_dwc.c function _buffer_parse_error sets actual_num_bytes to zero for the entire URB on packet or port error. The size cannot establish continuity. The RTL-SDR byte stream has no per-byte phase tag.

RC2 retires failed transfers and quarantines queued completions until the existing restart path drains pending transfers and resets the FIFO and demodulator. A subsequent disconnect takes priority. Successful short and empty completions still preserve the pending byte without a restart. Known ring pressure consumes received pairs and preserves byte phase. The [interruption matrix](USB_ACQUISITION_VALIDATION.md#rc2-interruption-matrix) distinguishes each case. The first byte after a successful RTL reset is assumed to be I under the existing startup contract. Local source establishes reset sequencing only. Confirm physical behavior on the actual tuner before accepting recovery.

### High severity ? credentials from different saves

RC1 reproduced both a changed secret paired with the previous SSID after a reported failure with no previous password, and a new SSID paired with an old empty password during a simulated reboot. RC2 keeps the existing NVS keys and AES-GCM settings. It first commits an empty SSID, commits the encrypted password, then publishes the SSID. It adds one SSID commit per successful save and no steady-state RF work. No migration or boot-time rewrite. A failed save can leave a complete candidate if the last write took effect. A failed rollback can disable station startup. A protected AP remains the local recovery route in AP+STA mode. Previously mismatched records cannot be identified from the legacy format alone.

A rollback restores a previously complete pair only after ensuring the SSID is hidden. A missing prior secret never causes an old SSID to be published with a new secret. ESP_ERR_NVS_REMOVE_FAILED can finish during NVS reinitialization according to the local nvs.h. Stop further credential writes until reboot on that result. The normal provisioning endpoint retains explicit open-network support. The generic authenticated configuration handler now rejects individual Wi-Fi fields and uses the shared writer for complete pairs. Other configuration fields retain their independent commit behavior. See [security policy](SECURITY_POLICY.md#station-save-recovery).

### RC2 fault evidence

- Extracted completion, submit, cancel and FIFO reset logic passed all 32,767 successful splits, five failure statuses at four reported lengths, queued Q-first data, repeated interruptions, failed resubmission, intentional cancellation, disconnect precedence and each of four failed reset writes. Host stubs model the bus and hardware.
- 20,796 simulated reboot observations across before/after write and commit faults, rollback faults, absent values, open and protected pairs, delayed NVS completion and web configuration tests. Each observation used the real station reader against a RAM model. Only the previous pair, the new pair or no usable SSID was allowed. These are modeled storage states, not physical power-cycle trials.
- Reproduction from an activated offline environment uses the workflow regression sequence, plus the following commands. Supply the original private manifest outside Git and the preserved recovery archive. The historical USB option compares with PR #31. RC1 counterexamples were also reproduced separately against the preserved RC1 sources.

~~~powershell
python tools/bench/native/run_usb_tests.py --historical
python tools/bench/native/run_storage_tests.py
python tools/bench/native/run_stream_tests.py --noise
python tools/bench/native/unified.py --manifest $PrivateManifest
python tools/validation/test_matrix_rollback.py ../reliability31-maintenance
~~~

## Cumulative findings and corrections

Severity estimates describe potential effects if triggered. No evidence establishes how often these conditions occur in production.

| Severity | Finding | Correction and evidence |
|---|---|---|
| High | A continuous byte stream split at an odd transfer length lost the I byte and changed pair alignment. | Save one byte by value and join before delivery. Historical callback failed 16,384 of 32,767 split positions. Candidate failed zero. Sparse diagnostics start on I. |
| High | A second unknown interruption could join unrelated magnitude tails once clock validity was already false. | Latch a gap through failed deliveries. The extracted callback and stream bookkeeping reproduced stale continuity before the fix and rejected it after. Clear the demodulation tail on the first delivered block. |
| High | Failed or missing secret reads could select open authentication. A missing account could allow a new claimant to inherit orphaned secrets. A missing vault key could be replaced despite an existing account. | Require an authenticated value even when empty. Check account, known secrets and key before initialization. Reject partial records and failed legacy cleanup. RAM fault fixtures cover key loss, bad sizes, orphaned secrets and secret read errors. |
| Medium | Provisioning treated failed backup reads as absent values and could disconnect without a usable station snapshot. A failed SSID commit could leave the new value in place. | Require a live snapshot and successful reads or explicit absence. Restore on persistence failures and avoid claiming restoration without proof. Fault fixtures verify zero writes on snapshot errors and rollback on failed commit or vault save. Radio restoration still needs a device. |
| Low | The feedback parser accepted a valid line followed by embedded NUL and additional bytes in the received buffer. | Reject NUL and incomplete lines. Test valid states, invalid suffixes, stale state and reconnect generation. This only checks bytes received through the line read. |
| Low | Invalid programmatic ring dimensions could wrap a callback stride or allocation size. | Reject overflowing dimensions before allocation. Exercise zero, overflowing and normal sizes. Production defaults unchanged. |

Additional defensive changes preserve sequence across USB restart, prioritize a pending disconnect over a light restart and reject impossible completion lengths before reading bytes. Security initialization reuses its mutex after a failed attempt. One allowlist serves both orphan checks and secret access. The gap flag fits the existing IQ header padding. All nine firmware files are confined to the USB driver and private state, common IQ metadata, demodulation task boundary, device security, station provisioning, its public header, authenticated configuration and remote feedback. Decoder conversion, validation, CRC, thresholds, scanner, calibration, recovery budget and timestamp formula remain unchanged.

## Review findings and limits

- **Acquisition.** Keep host-allocated DMA transfers and the one-copy, zero-wait no-split ring. No new buffer or per-transfer allocation. Retain the short statistics lock, sampled timing, bounded cancel pump, FIFO reset and full re-enumeration on escalation. The existing cancellation timeout aborts after 50 retirement polls rather than freeing host-owned transfers. Repeated failures could reset the receiver or require a new device event. Physical completion order, device-side FIFO loss, callback latency, unplug, silent stalls and sustained pressure remain open.
- **Clock and networking.** Preserve six ticks per received pair, 48-bit wrapping and disabled or invalid zero stamps. Known drops advance origins. Unknown gaps cannot be assigned an elapsed sample count. FIFO forwarding, bounded batches, partial-send offsets, retry deadlines, socket cleanup, offline discard and stale queue draining remain. No replay of failed batches. TCP receipt by a downstream application cannot be guaranteed. No deterministic recurring reversal was found. Keep existing Wi-Fi retry scheduling, protected AP, tunnel route leases and VPN restrictions. Feedback expires after 30 seconds and reconnect invalidates prior state. The older 31 failed polls out of 16,798 require separate service evidence. Aircraft scarcity can limit synchronization but does not diagnose a failed poll.
- **Resources.** See [task ownership](ARCHITECTURE.md#pr-31-reliability-audit). Keep core affinity, priorities, fixed queues, internal magnitude buffer and lookup table, stack reservations, PSRAM policy, notification-driven login and sampled diagnostics. No evidence supports more wakeups, larger queues, altered compiler optimization or a different memory layout. The interrupt watchdog covers both cores at 800 ms. Task watchdog initialization at five seconds has panic and both idle checks disabled. No explicit receiver task subscriptions were found. A stalled task can evade that coverage. Do not add a reset policy without measuring legitimate waits. Record minimum free and largest blocks by memory type, task watermarks, CPU load where available, startup time, temperature and reset reasons in a later soak.
- **C6.** The local ESP-Hosted package and host header specify 2.13.1. In host/drivers/transport/transport_drv.c, compare_fw_version masks patch bits and warns about RPC timeouts when the host appears newer. The initialization handler defaults to zero when ESP_PRIV_FIRMWARE_VERSION is absent and continues after comparison. The observed 2.13.0 versus 0.0.0 cannot identify the installed slave. The local troubleshooting guide recommends matching releases when switching. Past Wi-Fi operation supports provisional retention. Neither vendor support nor a causal link to the isolated SDIO observation is established. Require exact board and slave identity, matched vendor assets, verified backup and independent recovery approval before any change.
- **Security.** Retain PSA AES-256-GCM with random 12-byte nonce, secret name binding and ordinary NVS key, salted 200,000-round PBKDF2-HMAC-SHA256, isolated single login worker, session and origin checks, bounded flat requests and restricted console. HTTP remains plaintext. Public map positions, configured origin and minimal health remain intentionally visible. Keep private settings, setup codes and diagnostics restricted. No new credential logging. Existing physical extraction risk remains accepted. Review was local and source based. No penetration or live authorization testing.
- **Startup and recovery.** NVS initialization errors preserve storage. No schema change. Unclaimed legacy cleanup still logically removes old web settings. Missing account and all secrets together can be indistinguishable from first setup. Storage restoration is best effort across namespaces. Physical five-press factory reset is destructive and excluded. Signed web OTA requires signature and rollback gates disabled in these builds. The guarded path writes the next slot, aborts failed transfers and validates before selecting boot. Neither automatic rollback nor successful interruption recovery is established for these profiles. See [single-board gates](HARDWARE_VALIDATION.md).
- **Dependencies.** Nine managed packages, unchanged linker archive sets across corresponding profiles and 13 local license files matching archived text after normalization. Retain all notices, including nested licenses. No removal justified solely by an unused archive. External comparator remains host-only. [Distribution review](../THIRD_PARTY.md) and current vulnerability research remain open.

## Offline validation

- Python compilation, 64 discovery tests and four additional normalization tests passed.
- Native CRC, demodulation, scanner, position, Beast, USB, storage, continuous stream and clean/noise replay passed. DF11 and DF17 covered 127 and 239 interior splits respectively at three pressure levels. Four synthetic noise families of 250 million pairs each emitted zero frames.
- Both JavaScript suites passed for map status and rolling RF windows. Offline archive verification and synthetic OTA and slot rejection fixtures passed. No device readbacks were used.
- [Private replay](BENCHMARK_RESULTS.md) verified four original historical hashes. All 9,932 ordered events matched exactly. All eight aggregate rows matched the historical ledger excluding resource fields. No additional acceptances, conflicts or duplicates observed. Synthetic and recorded inputs cannot prove field accuracy.
- Advanced demodulation closed. One unconfirmed extra event and the [direct-write cost increase](PERFORMANCE_BASELINE.md) fail the admission criteria. No P4 speed improvement claimed.

## Verified local artifacts

Paths below are relative to kat-local/hardening2. Version strings are 1.0-rc2-lan, 1.0-rc2-vpn and 1.0-rc2-maintenance. The build helper sets those identifiers explicitly and preserves existing directories. It pins the approved LF dashboard bytes to avoid Windows line-ending changes in the embedded asset. No dashboard content change.

| File | Bytes | SHA-256 |
|---|---:|---|
| build-validation-v1-lan/adsbin.bin | 1183104 | 950b31efcdb9a001bc0662b9c26dfb720a6b1b3a3aa492a5aae86ced454bad16 |
| build-validation-v1-lan/adsbin.elf | 14437044 | 362a077426e5e67bb4f0bc6d1271d19766a87bb0600a16f89f02620c92aa9ddf |
| build-validation-v1-vpn/adsbin.bin | 1259792 | a935dbc85cd18d2d4641b6155e621ebda9a1c68ef812dfcc68e9b7f38e3ac034 |
| build-validation-v1-vpn/adsbin.elf | 15097640 | f1b9a6dca7cb35ea2a886937ed5e2b4bc72028f6618847299a09574d589959be |
| build-validation-v1-maintenance/adsbin.bin | 1260208 | 2fe3ca43a64437dcd39f10fae6c88846da139ef42c0c8932b1c4b01dfc6209a3 |
| build-validation-v1-maintenance/adsbin.elf | 15099144 | b475017ee3976b18dbad3bfd102ed07530264946921606177a8c49c5075622ae |

ESP-IDF v6.0.3, P4 minimum revision 3.01, 400 MHz and disabled compiler cache verified. All three profile checks passed including security defaults, partition fit, archive membership and applicable routing hooks. Each application passed its appended SHA-256 and embedded ELF digest checks. All partition tables match the archived layout. Generated bootloaders are excluded from installation.

Each generated configuration matched its preserved PR #31 control byte for byte. Compared with RC1 the applications grew by 816, 800 and 800 bytes respectively. Against PR #31 the increases were 208, 144 and 144 bytes. Static DRAM data plus BSS stayed at 52,576 bytes for LAN and 56,064 bytes for VPN and maintenance. IRAM text stayed at 74,462 and 74,470 bytes respectively. Size changes do not measure runtime CPU cost or heap use.

## PR proposal

**Harden ADSBin 1.0 receiver continuity and make station saves fail closed**

Preserve IQ alignment across short USB reads and require FIFO restart after uncertain loss. Hide the station SSID until its encrypted password is committed. Reject incomplete vault state, protect provisioning rollback and tighten feedback response handling. Add deterministic host regressions, isolated build and rollback checks, and aggregate replay evidence. Keep the approved decoder and document why the research paths stay outside production.

## Release checklist

- [x] Approved control, isolated workspace, preserved prior evidence and unmodified research archives
- [x] Offline regressions, historical integrity and exact corpus retention
- [x] Three original-decoder builds, configuration and artifact checks
- [x] Archived rollback pair, bootloader and table verified offline
- [ ] Independent source review, CI and release dependency and notice review
- [ ] Explicit maintenance authorization, confirmed running identity, active slot, compatible bootloader and verified device rollback copies
- [ ] Separate write and recovery authorization, approved stop conditions and downtime budget
- [ ] Single-receiver fault recovery, login, network and timestamp checks, resource and thermal soak
- [ ] Review untested cases, C6 uncertainty and watchdog limitations before release sign-off

The [previous endurance evidence](PRODUCTION_ACCEPTANCE.md) covers only the historical maintenance image. The candidate has no hardware acceptance.
