# Upstream license texts

This directory preserves third-party license and notice texts
associated with ADSBin.

The project license is maintained separately in `../LICENSE.md`.

## Existing source and host attribution

- `dump1090-antirez-LICENSE.txt`: BSD-3-Clause attribution
  for the adapted demodulation and Mode S / CPR algorithms.
- `pyserial-LICENSE.txt`: BSD-3-Clause attribution for
  the host serial diagnostics dependency.

## Managed firmware dependencies

The following license files were collected byte-for-byte
from the locally installed ESP-IDF managed components.

| License file | Installed source |
|---|---|
| [esphome__libsodium-LICENSE.txt](esphome__libsodium-LICENSE.txt) | `managed_components/esphome__libsodium/LICENSE` |
| [esphome__wireguard-LICENSE.txt](esphome__wireguard-LICENSE.txt) | `managed_components/esphome__wireguard/LICENSE` |
| [espressif__cjson-LICENSE.txt](espressif__cjson-LICENSE.txt) | `managed_components/espressif__cjson/LICENSE` |
| [espressif__eppp_link-LICENSE.txt](espressif__eppp_link-LICENSE.txt) | `managed_components/espressif__eppp_link/LICENSE` |
| [espressif__esp_hosted-LICENSE.txt](espressif__esp_hosted-LICENSE.txt) | `managed_components/espressif__esp_hosted/LICENSE` |
| [espressif__esp_serial_slave_link-LICENSE.txt](espressif__esp_serial_slave_link-LICENSE.txt) | `managed_components/espressif__esp_serial_slave_link/LICENSE` |
| [espressif__esp_wifi_remote-LICENSE.txt](espressif__esp_wifi_remote-LICENSE.txt) | `managed_components/espressif__esp_wifi_remote/LICENSE` |
| [espressif__usb-LICENSE.txt](espressif__usb-LICENSE.txt) | `managed_components/espressif__usb/LICENSE` |
| [libsodium-upstream-LICENSE.txt](libsodium-upstream-LICENSE.txt) | `managed_components/esphome__libsodium/libsodium/LICENSE` |
| [cjson-upstream-LICENSE.txt](cjson-upstream-LICENSE.txt) | `managed_components/espressif__cjson/cJSON/LICENSE` |
| [cjson-unity-tests-LICENSE.txt](cjson-unity-tests-LICENSE.txt) | `managed_components/espressif__cjson/cJSON/tests/unity/docs/license.txt` |
| [esp-hosted-protobuf-c-LICENSE.txt](esp-hosted-protobuf-c-LICENSE.txt) | `managed_components/espressif__esp_hosted/common/protobuf-c/LICENSE` |
| [esp-hosted-slave-protobuf-c-LICENSE.txt](esp-hosted-slave-protobuf-c-LICENSE.txt) | `managed_components/espressif__esp_hosted/slave/main/common/protobuf-c/LICENSE` |
| [Apache-2.0-LICENSE.txt](Apache-2.0-LICENSE.txt) | `managed_components/espressif__usb/LICENSE` |


The generic Apache-2.0 text is also provided for components
that declare Apache-2.0 without shipping a standalone copy.

Nested license files are retained even when a nested test
component or slave-side source may not be linked into the
ADSBin firmware.

This directory is a collected license inventory, not a
complete firmware distribution compliance determination.

See [THIRD_PARTY.md](../THIRD_PARTY.md) for the dependency
ledger, provenance records and outstanding release review.

Do not remove applicable upstream notices or replace their
licenses with the ADSBin project license.
