# RC2 firmware distribution inventory

Use the entire licenses directory with THIRD_PARTY.md and LICENSE.md. IDF means ESP-IDF v6.0.3. The RISC-V toolchain is esp-15.2.0_20251204. Installed texts below retain upstream bytes. See also embedded-attributions.txt for source notices.

| File | Installed source | SHA-256 |
|---|---|---|
| ESP-IDF.txt | IDF/LICENSE | cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30 |
| Argtable3.txt | IDF/components/console/argtable3/LICENSE | a97df648b7db77f9f6f5e1ef5fe44eb6b154ecb8ae26ad39c92ea44201cce45c |
| Linenoise.txt | IDF/components/console/linenoise/LICENSE | efe1692aa5b869edaa0ac88f95eb0276c1125304ffc636a299db3ebbab47f62b |
| FreeRTOS.txt | IDF/components/freertos/FreeRTOS-Kernel/LICENSE.md | 508a77d2e7b51d98adeed32648ad124b7b30241a8e70b2e72c99f92d8e5874d1 |
| HTTP-parser.txt | IDF/components/http_parser/LICENSE.txt | 3aced2d086d3f59cafb6589770c30c1e45a5bdf50c1d4375060b81a615db604c |
| lwIP.txt | IDF/components/lwip/lwip/COPYING | ef4aac92e05e87cd1cdc140870ed52206ba03d4a7fe46c1e11d7ffa6c87d252b |
| Mbed-TLS.txt | IDF/components/mbedtls/mbedtls/LICENSE | 9b405ef4c89342f5eae1dd828882f931747f71001cfba7d114801039b52ad09b |
| TF-PSA-Crypto.txt | IDF/components/mbedtls/mbedtls/tf-psa-crypto/LICENSE | da8c58f05f135a9d15e9ffad4ecf854cfcc1f014c8abfd75ba05f62630ccc118 |
| ESP-libc-picolibc.txt | IDF/components/esp_libc/COPYING.picolibc | fa72ebf6e3c9b3d674f89da06648b0c17d3bcb1ce05ed5956cc102fba1e6964d |
| ESP-libc-Newlib.txt | IDF/components/esp_libc/COPYING.NEWLIB | 0681089a556e93791da82718d68011ba452de245f7f59c3846936304756ac0c0 |
| GCC-GPL3.txt | toolchain/share/licenses/gcc/COPYING3 | 8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903 |
| GCC-runtime-exception.txt | toolchain/share/licenses/gcc/COPYING.RUNTIME | 9d6b43ce4d8de0c878bf16b54d8e7a10d9bd42b75178153e3af6a815bdc90f74 |
| toolchain-picolibc.txt | toolchain/share/licenses/picolibc/COPYING.picolibc | 1e427387b690483dad761268beb0f09a824ecba6132c4dfee78d1fb21a6e75b5 |
| toolchain-Newlib.txt | toolchain/share/licenses/picolibc/COPYING.NEWLIB | fcfb5ec69b6ab52676dcc4dab7cf4338c8000ef97812dadd35b8592a640a8419 |
| toolchain-picolibc-GPL2.txt | toolchain/share/licenses/picolibc/COPYING.GPL2 | 231f7edcc7352d7734a96eef0b8030f77982678c516876fcb81e25b32d68564c |

## Application archives in all profiles

GNU ld extraction records before discarded input sections. Paths relative to the IDF build component directory or shortened to toolchain library names. An extracted member may subsequently be discarded.

~~~text
app_update/libapp_update.a
bootloader_support/libbootloader_support.a
common/libcommon.a
config/libconfig.a
console/libconsole.a
cxx/libcxx.a
demod1090/libdemod1090.a
device_security/libdevice_security.a
efuse/libefuse.a
esp_app_format/libesp_app_format.a
esp_common/libesp_common.a
esp_driver_dma/libesp_driver_dma.a
esp_driver_gpio/libesp_driver_gpio.a
esp_driver_sd_intf/libesp_driver_sd_intf.a
esp_driver_sdmmc/libesp_driver_sdmmc.a
esp_driver_spi/libesp_driver_spi.a
esp_driver_tsens/libesp_driver_tsens.a
esp_driver_uart/libesp_driver_uart.a
esp_driver_usb_serial_jtag/libesp_driver_usb_serial_jtag.a
esp_event/libesp_event.a
esp_hal_ana_conv/libesp_hal_ana_conv.a
esp_hal_clock/libesp_hal_clock.a
esp_hal_dma/libesp_hal_dma.a
esp_hal_gpio/libesp_hal_gpio.a
esp_hal_gpspi/libesp_hal_gpspi.a
esp_hal_mspi/libesp_hal_mspi.a
esp_hal_pmu/libesp_hal_pmu.a
esp_hal_sd/libesp_hal_sd.a
esp_hal_security/libesp_hal_security.a
esp_hal_touch_sens/libesp_hal_touch_sens.a
esp_hal_uart/libesp_hal_uart.a
esp_hal_usb/libesp_hal_usb.a
esp_hal_wdt/libesp_hal_wdt.a
esp_http_server/libesp_http_server.a
esp_hw_support/libesp_hw_support.a
esp_libc/libesp_libc.a
esp_mm/libesp_mm.a
esp_netif/libesp_netif.a
esp_partition/libesp_partition.a
esp_psram/libesp_psram.a
esp_ringbuf/libesp_ringbuf.a
esp_rom/libesp_rom.a
esp_security/libesp_security.a
esp_stdio/libesp_stdio.a
esp_system/libesp_system.a
esp_timer/libesp_timer.a
espressif__cjson/libespressif__cjson.a
espressif__esp_hosted/libespressif__esp_hosted.a
espressif__esp_wifi_remote/libespressif__esp_wifi_remote.a
espressif__usb/libespressif__usb.a
freertos/libfreertos.a
hal/libhal.a
heap/libheap.a
http_parser/libhttp_parser.a
log/liblog.a
lwip/liblwip.a
main/libmain.a
mbedtls/libmbedtls.a
mbedtls/mbedtls/library/libmbedtls.a
mbedtls/mbedtls/tf-psa-crypto/core/libtfpsacrypto.a
modes_decode/libmodes_decode.a
nvs_flash/libnvs_flash.a
nvs_sec_provider/libnvs_sec_provider.a
pthread/libpthread.a
receiver_ref/libreceiver_ref.a
remote_beast/libremote_beast.a
riscv/libriscv.a
sdmmc/libsdmmc.a
soc/libsoc.a
spi_flash/libspi_flash.a
status/libstatus.a
toolchain/libc.a
toolchain/libgcc.a
toolchain/libstdc++.a
traffic/libtraffic.a
usb_rtlsdr/libusb_rtlsdr.a
vfs/libvfs.a
web_ui/libweb_ui.a
wifi_link/libwifi_link.a
~~~

## Additional VPN and maintenance archives

~~~text
esphome__libsodium/libesphome__libsodium.a
esphome__wireguard/libesphome__wireguard.a
~~~

## Bootloader archives in all profiles

~~~text
bootloader_support/libbootloader_support.a
efuse/libefuse.a
esp_bootloader_format/libesp_bootloader_format.a
esp_hal_wdt/libesp_hal_wdt.a
esp_hw_support/libesp_hw_support.a
esp_rom/libesp_rom.a
hal/libhal.a
log/liblog.a
main/libmain.a
riscv/libriscv.a
toolchain/libc.a
toolchain/libgcc.a
~~~
