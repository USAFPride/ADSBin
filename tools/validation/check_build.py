"""Check non-secret bench build invariants; not a network/security test."""
import json
import pathlib
import sys

mode, config_path, build_path = sys.argv[1:]
assert mode in ("lan", "vpn", "maintenance")
config = {}
for line in pathlib.Path(config_path).read_text().splitlines():
    if line.startswith("CONFIG_") and "=" in line:
        key, value = line.split("=", 1)
        config[key] = value

expected = {
    "CONFIG_IDF_TARGET": '"esp32p4"',
    "CONFIG_ESP32P4_REV_MIN_FULL": "301",
    "CONFIG_ESPTOOLPY_FLASHSIZE_16MB": "y",
    "CONFIG_USB_HOST_DWC_DMA_CAP_MEMORY_IN_PSRAM": "y",
    "CONFIG_ADSBIN_WEB_HTTP_CONFIG": "y",
    "CONFIG_ADSBIN_MLAT_EXPERIMENTAL": "y",
}
for key, value in expected.items():
    assert config.get(key) == value, f"{key}: expected {value}, got {config.get(key)}"
for key in ("CONFIG_ADSBIN_REMOTE_ENABLE", "CONFIG_ADSBIN_MLAT_CALIBRATE_THROUGHPUT",
            "CONFIG_SECURE_BOOT", "CONFIG_SECURE_FLASH_ENC_ENABLED",
            "CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK", "CONFIG_ADSBIN_WEB_SIGNED_OTA"):
    assert config.get(key) != "y", f"Unexpected enabled option: {key}"
assert (config.get("CONFIG_ADSBIN_REMOTE_WIREGUARD") == "y") == (mode != "lan")
assert (config.get("CONFIG_ADSBIN_WG_REMOTE_WEB") == "y") == (mode == "maintenance")
build = pathlib.Path(build_path)
size = (build / "adsbin.bin").stat().st_size
assert 0 < size <= 0x300000, f"Application too large: {size}"
commands = json.loads((build / "compile_commands.json").read_text())
assert not any("/components/sinks/" in x["file"].replace(chr(92), "/") for x in commands), "Legacy sink source compiled"
if mode != "lan":
    assert config.get("CONFIG_LWIP_SO_LINGER") == "y"
    assert config.get("CONFIG_LWIP_MAX_SOCKETS") == "24", "VPN bench socket capacity"
    assert config.get("CONFIG_ESP_NETIF_BRIDGE_EN") == "y", "Separate ESP-NETIF client data required"
    wg_sources = [x for x in commands if pathlib.Path(x["file"]).name in ("wireguardif.c", "wireguard.c", "esp_wireguard.c")]
    assert {pathlib.Path(x["file"]).name for x in wg_sources} >= {"wireguardif.c", "wireguard.c", "esp_wireguard.c"}, "Missing WireGuard compilation"
    assert all("CONFIG_WIREGUARD_MAX_SRC_IPS=3" in x.get("command", " ".join(x.get("arguments", []))) for x in wg_sources), "WireGuard allowed-IP capacity must be consistent"
    sources = [x for x in commands if pathlib.Path(x["file"]).name == "ip4.c"]
    assert sources, "Missing lwIP IPv4 compilation"
    assert all("ESP_IDF_LWIP_HOOK_FILENAME" in x.get("command", " ".join(x.get("arguments", []))) for x in sources), "IPv4 hook definition absent"
    mapping = (build / "adsbin.map").read_text(errors="replace")
    for name in ("adsbin_ip4_route_src", "adsbin_ip4_input"):
        assert name in mapping, f"Missing map symbol: {name}"
print(f"{mode}: configuration checks passed; app {size} / 3145728 bytes")
