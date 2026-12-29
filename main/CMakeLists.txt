idf_component_register(SRCS "main.c" "firewall.c" "dns.c" "web.c" "shop_config.c"
    INCLUDE_DIRS "." PRIV_REQUIRES esp_wifi esp_netif nvs_flash esp_http_server esp_timer lwip esp_event json
    EMBED_TXTFILES "index.html" "admin.html")
# Inspect Ethernet frames before IP routing.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ethernet_input")
