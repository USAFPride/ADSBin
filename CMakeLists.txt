# ============================================================================
#  ADSBin - top-level project build file
# ----------------------------------------------------------------------------
#  ADSBin ("ADS-B In") is a receive-only 1090 MHz ADS-B box built on the
#  Espressif ESP32-P4. This file is the ESP-IDF project entry point: it pulls in
#  the IDF build machinery and declares the project name. Component discovery is
#  automatic - anything under components/ plus the main/ application component is
#  picked up by IDF, so new components (usb_rtlsdr, demod1090, ...) need no edit
#  here as they land.
# ============================================================================
cmake_minimum_required(VERSION 3.16)

# Pull in the ESP-IDF CMake system. This requires the IDF environment to be
# exported first (the tools/*.bat helpers assume `idf.py` is already on PATH).
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# The project name becomes the firmware base name (adsbin.elf / adsbin.bin).
project(adsbin)

# The ESP-IDF v6 default source routing hook can fall back to a physical
# interface when WireGuard is down. Install explicit IPv4 ingress/return
# guards for VPN builds only, retaining the default hook for other sources.
if(CONFIG_ADSBIN_REMOTE_WIREGUARD)
    # v0.4.8 reserves one allowed-IP slot by default. Keep the tunnel /32,
    # Beast destination /32 and optional management /32 without widening routes.
    idf_component_get_property(wg_lib esphome__wireguard COMPONENT_LIB)
    target_compile_definitions(${wg_lib} PUBLIC CONFIG_WIREGUARD_MAX_SRC_IPS=3)
    idf_component_get_property(lwip_lib lwip COMPONENT_LIB)
    target_compile_definitions(${lwip_lib} PRIVATE
        ESP_IDF_LWIP_HOOK_FILENAME="${CMAKE_CURRENT_SOURCE_DIR}/components/remote_beast/include/adsbin_lwip_hooks.h")
endif()
