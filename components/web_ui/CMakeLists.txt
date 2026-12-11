idf_component_register(
    SRCS "web_ui.c" "web_secure.c" "web_auth.c" "web_ota.c"
    INCLUDE_DIRS "include"
    EMBED_TXTFILES "index.html"
    REQUIRES esp_http_server esp_timer usb_rtlsdr demod1090 status wifi_link traffic receiver_ref
    PRIV_REQUIRES nvs_flash remote_beast device_security esp_netif lwip esp_app_format esp_system heap app_update
)
