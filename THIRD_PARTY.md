# Third-Party Code & License Compliance

This file tracks the provenance and license of every piece of outside code, data, or
design incorporated into **ADSBin**. Keep it current: **every time** borrowed code lands
in the repo, add a row and drop the upstream license text in `licenses/`.

> ADSBin itself is offered under the **[PolyForm Noncommercial License 1.0.0](LICENSE.md)**.
> Some dependencies below use licenses that may be **incompatible** with that choice — read
> §"License-compatibility warning" before incorporating or distributing anything.

---

## License-compatibility warning ⚠️ (read first)

The most natural building blocks for an ADS-B receiver — **dump1090**, **dump978**, and the
**SoftRF / dump5892** lineage — are commonly licensed under the **GNU GPLv3**. GPLv3 is a
**strong copyleft** license:

- A work that incorporates or derives from GPLv3 code must, when distributed, **also be
  offered under the GPLv3**, with complete corresponding source.
- GPLv3 **forbids adding further restrictions** — including a **noncommercial-only**
  restriction. **PolyForm Noncommercial is such a restriction.**

**Consequence:** you generally **cannot** ship a distributed binary that links GPLv3 ADS-B
code *and* place the whole under PolyForm Noncommercial. The two terms conflict. Before any
GPLv3-derived code is incorporated into a **distributed** ADSBin, pick one path:

1. **Use a permissively-licensed source instead.** e.g. the original **antirez dump1090**
   is **BSD**; permissively licensed ADS-B implementations exist. Permissive code can
   live happily inside a PolyForm-Noncommercial project (preserve upstream notices).
2. **Release ADSBin's firmware under GPLv3** to match the copyleft dependency (drop or
   rework PolyForm for the distributed firmware; Novabox can still sell hardware + offer a
   separate commercial license for any independently-owned parts).
3. **Clean-room reimplement** the needed algorithms from public specifications (the ADS-B /
   Mode-S message formats and CPR are all publicly documented) so no copyleft code is
   copied.

Decide and **record the decision here** before the first distribution. For private,
non-distributed bench builds this conflict is dormant — but resolve it before anything leaves
your bench.

---

## Component ledger

> Status legend: `planned` = intended, not yet in tree · `in-tree` = code present ·
> `cleared` = license reviewed & compatible/path chosen · `adapted` = permissive upstream
> structure/algorithm adapted (not copied verbatim), notice preserved · `clean-room` =
> reimplemented from a public spec/datasheet, no upstream code consulted · `original` =
> wholly original ADSBin code · `linked` = system/toolchain dependency used via public
> API, not vendored · `blocked` = conflict unresolved.
>
> **Path legend** (from the warning above): **Path 1** = use a permissive source ·
> **Path 2** = relicense to match copyleft · **Path 3** = clean-room from public spec.
>
> **Borrowing summary:** the only outside *code* genuinely adapted into the firmware is
> **antirez dump1090 (BSD-3-Clause)** — its envelope/preamble/PPM DSP, the 24-bit Mode-S
> CRC, the DF17/18 parity→ICAO recovery, and the CPR decoder *structure*. Everything else
> is either clean-roomed from a public spec/datasheet (RTL2832U, R820T2), wholly
> original (config, receiver_ref), or a non-vendored toolchain/runtime dependency
> (ESP-IDF Apache-2.0; pyserial BSD-3-Clause). **No GPLv2 librtlsdr and no GPLv3
> dump1090 fork (FlightAware / Malcolm Robb) code was copied or consulted** — the
> permissive-only path was taken deliberately to keep ADSBin under PolyForm Noncommercial.

| Component | Used for | Upstream | License (verified) | Status / path |
|---|---|---|---|---|
| ESP-IDF (USB Host, USB-Serial/JTAG, GPIO, esp_timer, NVS, temperature_sensor, FreeRTOS) | RTOS, USB-HS host enumeration + bulk-IN, EP0 control, byte output over P4 USB-C, persistent settings, die-temp, LED/time base, build | Espressif ESP-IDF (`usb`, `esp_driver_usb_serial_jtag`, `nvs_flash`, `driver`, `esp_timer`, FreeRTOS) | Apache-2.0 | `linked` — public APIs only, no source vendored |
| RTL2832U register/control interface (USB vendor requests, demod paging, I2C-repeater bit, resampler ratio, DEMOD_CTL/GPIO bias-tee) | USB control, raw-IQ baseband bring-up, sample-rate resampler, bias-tee GPIO — `components/usb_rtlsdr/usb_rtlsdr.c` | Realtek RTL2832U DVB-T COFDM + USB 2.0 datasheet (public) | Datasheet reference only — **no code copied** | `cleared` (clean-room) — **Path 3**; deliberately NOT adapted from GPLv2 `librtlsdr` |
| R820T2 tuner init / PLL tune / fixed-gain register sequence (regs 0x05–0x1F, I²C 0x1A, fractional-N PLL math, LNA/mixer/VGA manual gain, high-band tracking filter) | R820T2 power-up, LO tune to 1090 MHz+IF, fixed ~49.6 dB gain (AGC off), optional HW AGC — `components/usb_rtlsdr/usb_rtlsdr.c` | Rafael Micro R820T2 Register Description (rtl-sdr.com PDF) + R820T2 datasheet (public) | Register-description reference only — **no code copied** | `cleared` (clean-room) — **Path 3**; deliberately NOT adapted from GPLv2 `librtlsdr` |
| 1090ES demod front end (magnitude-LUT envelope, 8 µs preamble correlation, PPM half-bit Manchester slicing) | core DSP, re-derived for 2.0 MS/s operation — `components/demod1090/demod1090.c` | antirez dump1090 (https://github.com/antirez/dump1090) | **BSD-3-Clause** | `adapted` — **Path 1**; structure adapted, no verbatim copy, BSD notice preserved in file header |
| Mode-S 24-bit CRC (poly 0xFFF409) + DF17/18 parity→ICAO recovery | table-driven CRC + extended-squitter parity validation — `components/modes_decode/modes_decode.c` | antirez dump1090 (https://github.com/antirez/dump1090) | **BSD-3-Clause** | `adapted` — **Path 1**; reimplemented byte-wise, BSD notice preserved (header + cpr.c). No GPLv3 fork consulted |
| CPR global/local decode + NL longitude-zone lookup | even/odd & single-message position resolution — `components/modes_decode/cpr.c` | antirez dump1090 (BSD) + ICAO Annex 10 Vol IV / RTCA DO-260B §2.2.3.2.3 | **BSD-3-Clause** (decoder structure) + public spec (NL numbers) | `adapted` — **Path 1**; decoder structure adapted, NL table clean-room from spec, BSD notice preserved in `cpr.c` |
| Gillham (Gray-coded Mode-C) 100-ft altitude decode | legacy Q=0 altitude path — `components/modes_decode/modes_decode.c` (`modes_gillham_to_ft`) | ICAO Annex 10 Mode-C spec; same fold as antirez dump1090 (BSD) | **BSD-3-Clause** / public spec | `adapted` — **Path 1**; public Gray-code fold, covered by the preserved BSD notice |
| config (NVS settings store) | persistent operator settings (tuner gain and receiver reference settings) — `components/config/adsbin_config.c` | Original ADSBin code on ESP-IDF `nvs_flash` (Apache-2.0) | Original (PolyForm Noncommercial); ESP-IDF API Apache-2.0 | `original` — written from scratch against the frozen header; no third-party source |
| receiver_ref (configured receiver-position service) | configured receiver reference position — `components/receiver_ref/receiver_ref.c` | none (original ADSBin code) | PolyForm Noncommercial (project license) | `original` — textbook geodesy, no code copied |
| Host bench: Mode-S 24-bit CRC predictor | offline Mode S CRC reference calculations — `tools/bench/modes_ref.py` (`modes_crc`) | ICAO Annex 10 Vol IV / RTCA DO-260B (public) | Public spec — **no code copied** | `cleared` (clean-room) — **Path 3**; bit-serial long-division from the generator polynomial |
| Host bench: CPR reference (NL/global/local) | host-side position verification — `tools/bench/modes_ref.py`, `tools/bench/tests/cpr_ref.py` | ICAO Annex 10 / RTCA DO-260B CPR; antirez dump1090 lineage (BSD) | Public spec; BSD-compatible | `cleared` (clean-room) — **Path 3**; matches reference-aircraft worked example; permissive-only, no GPL fork |
| Host bench: canned ADS-B test corpus | ground-truth lat/lon + callsign for CPR/ident tests — `tools/bench/canned_msgs.py`, `tools/bench/tests/canned_msgs.py` | Public DO-260B worked examples + antirez dump1090 (BSD) docs / mode-s.org | Reference data / facts (not licensable code); BSD-compatible | `cleared` — public example squitters, ground truth recomputed by host decoder |
| pyserial (host bench dependency) | cross-platform serial enumeration + USB-CDC transport — `tools/bench/cdc_link.py`, pinned `pyserial>=3.5` | https://github.com/pyserial/pyserial | **BSD-3-Clause** | `linked` — normal runtime dependency, **not vendored**; license recorded for attribution |

> The original source provenance records above are retained for
> existing ADSBin implementations. Managed dependencies have
> their own licenses and must be reviewed independently.
> This ledger is not a complete distribution clearance.

---

## Managed firmware dependencies

The following versions were resolved during ESP-IDF 6.0.3
LAN, VPN and maintenance validation builds.

These components are fetched by ESP-IDF Component Manager.
Their individual licenses remain applicable when their code
is incorporated into a distributed firmware image.

| Component | Version | Root or declared license |
|---|---|---|
| esphome/libsodium | 1.10021.12 | MIT |
| esphome/wireguard | 0.4.8 | BSD-3-Clause |
| espressif/cjson | 1.7.19~2 | MIT |
| espressif/eppp_link | 1.1.6 | Apache-2.0 |
| espressif/esp_hosted | 2.13.1 | Apache-2.0 |
| espressif/esp_serial_slave_link | 1.1.2 | Apache-2.0 |
| espressif/esp_wifi_remote | 1.6.5 | Apache-2.0 |
| espressif/usb | 1.6.1 | Apache-2.0 |
| espressif/wifi_remote_over_eppp | 0.3.3 | Apache-2.0 |

### Nested dependencies and additional notices

- ESPHome libsodium includes a separate ISC-licensed upstream libsodium
  license. Preserve both the wrapper and upstream terms.
- ESP-Hosted includes protobuf-c with separate BSD-2-Clause
  license notices in its host and slave source trees.
- cJSON includes its upstream license and a separate Unity
  test-framework license.
- Wi-Fi Remote over EPPP declares Apache-2.0 in its manifest
  and source headers, but the installed component did not
  contain a standalone root license file.
- Some examples and source files declare CC0 or Unlicense
  alternatives. Their original declarations remain applicable.

The original license texts collected from the installed
components are stored in `licenses/`.

### RC2 distribution notices

Ship LICENSE.md, this ledger, the entire licenses directory and the release lock with the firmware. The [release inventory](licenses/release/INVENTORY.md) lists the installed license files, their byte digests and the archives in all six application and bootloader maps. RC2 builds use ESP-IDF v6.0.3 and the Espressif RISC-V GCC 15.2.0 toolchain esp-15.2.0_20251204. Preserve license terms independently of the project license.

- The installed SDK root license is Apache-2.0. Include the original FreeRTOS, HTTP parser, Argtable3, linenoise and lwIP notices. Retain the embedded attributions, SD/MMC ISC notices, Linaro UBSan terms, TLSF and network-interface BSD terms and the FreeBSD and Apache terms for ESP libc. SPDX-terms.txt supplies supplemental terms for SPDX-tagged sources. The other source excerpts are in embedded-attributions.txt.
- Mbed TLS and TF-PSA-Crypto offer a choice. Use Apache-2.0 for the dual-licensed files here and retain the full installed texts. The linker inventory showed no PQCP ML-DSA implementation, test framework or C# utility in these images.
- All three applications extract libgcc, picolibc libc and libstdc++ members. The bootloaders extract libgcc and picolibc libc. Keep GCC GPLv3 and the GCC Runtime Library Exception 3.1 together. Confirm eligible compilation and covered runtime units before distribution. Keep both installed sets of picolibc and Newlib notices because SDK and compiler copies differ. The bundled picolibc GPL2 text is retained for completeness. Its presence alone does not identify a linked GPL-only object.
- Installed standalone NOTICE files found under Bluetooth and OpenThread belong to components absent from these maps. None was found in the linked SDK component directories or toolchain license tree. Keep source notices regardless. The compiler executables, SDK, C6 image and ROM are outside this firmware package.
- Scope is archive extraction with source mapping, including members potentially discarded by the linker. Further review of header-only material, runtime exception applicability, binary redistribution and project license compatibility remains a release gate. No legal clearance or current advisory assessment is implied.

### Release dependency lock

Track the solver output as exact bytes. The original SHA-256 is d085294bc295e4a437da2810a2f3678adbe07670578fc70f35804b8a47e9e473. Do not hand-edit component hashes. USB ^1.0.0 admits later 1.x releases when the lock is missing. Before changing the solver inputs, regenerate and review a new lock in a separate authorized workflow. Update the independent checksum gate only after review and repeat all profile checks.

| Package | Version | Component Manager hash |
|---|---|---|
| esphome/libsodium | 1.10021.12 | 39bee6f58d2d7fb8f2d30e04133afe60d0b642792196d36cde3a6dd07738fb08 |
| esphome/wireguard | 0.4.8 | 61a9bf2cd1c61c13acafe2f31ae48f17d692dccd4d4e2b8fc86ff2e1774eb6b4 |
| espressif/cjson | 1.7.19~2 | e788323270d90738662d66fffa910bfe1fba019bba087f01557e70c40485b469 |
| espressif/eppp_link | 1.1.6 | c1369b37f2b0b427b198ae14e07e7547d3da92b95fe4dc7f949e5de560b35f21 |
| espressif/esp_hosted | 2.13.1 | 0dbfbec0c1cbb1bb854b16aa66457bb6b70debf677903134c769ef5874669803 |
| espressif/esp_serial_slave_link | 1.1.2 | ac1776806de0a6e371c84e87898bb983e19ce62aa7f1e2e5c4a3b0234a575d2c |
| espressif/esp_wifi_remote | 1.6.5 | faa185898a843b9d7d0456e4094a3b5f1491a48ddd57ce0e5179e13ac6243f2c |
| espressif/usb | 1.6.1 | 5bcbf1bde509faef0750bbae5595b38e91cbbbd9aa0e3d308be64f9279b78aa0 |
| espressif/wifi_remote_over_eppp | 0.3.3 | 1fd6968af20f0b19e421f6b519b0a8caf81d689afc3783b564c28559e45f66ef |

IDF 6.0.3 uses the SDK source and has no registry component hash. The solver manifest hash is 8aa904ae47dbdd1241b3f696273b416f33eb442b5e0de60c1a2e90c1e8e4043a. The registry version fields, manifest hash and component hashes above are copied directly from the recovered lock.

## PR 31 profile inventory

The local ESP-IDF 6.0.3 inventory contains nine managed packages. The 13 installed license files found at package roots and in nested directories match retained license text after line-ending normalization. The Wi-Fi remote over EPPP package declares its license without a root license file. No new third-party implementation was added in this batch.

| Profile | Managed archive members extracted by the application linker |
|---|---|
| LAN | cJSON, ESP-Hosted, ESP Wi-Fi Remote, USB |
| VPN and maintenance | LAN set plus ESPHome WireGuard and libsodium |

The resolver also brings in EPPP Link, ESP Serial Slave Link and Wi-Fi Remote over EPPP. They did not contribute application archive members in the reviewed maps. Keep their notices and upstream dependency declarations. `tools/validation/check_build.py` checks the GNU linker archive inventory in each profile. Archive extraction can include discarded sections and does not inventory ROM, the bootloader or every toolchain library. The distribution review above remains necessary.

## Version 1.0 offline reference audit


External only, no source or executable distributed. antirez/dump1090 master
efe64db3c6ba1520291331628a33c1e208e851a6 has a BSD two-condition notice
in dump1090.c and a BSD three-condition root LICENSE. Retain both for any
future redistribution review. Its Makefile uses pkg-config, librtlsdr,
pthread, libm and bundled anet. The temporary Windows replay retains the
file notice, uses UCRT64 GCC, pthread, math and Windows process APIs and
omits device and network I/O. No comparator implementation enters firmware.
Adafruit was absent from the reference directory. No revision, implementation
license, dependencies or native rate can be attributed to that missing copy.

The profile archive checks repeated successfully with the existing managed set. No new firmware dependencies. Keep nested notices and distribution review open. No current vulnerability feeds were queried.

## How to add an entry
1. Add the dependency's full license file under `licenses/<name>-LICENSE.txt`.
2. Preserve all required upstream copyright/attribution notices in the source files.
3. Add/update the row above with the real (verified) license and status.
4. If it's copyleft, note in the row which resolution path (1/2/3) was taken and why.

---

*Required Notice: Copyright 2026 D Everett Hinton — Novabox.Works (https://novabox.works/)*
