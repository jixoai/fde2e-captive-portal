idf_component_register(SRCS "main.c" "firewall.c" "dns.c" "web.c" "shop_config.c"
    INCLUDE_DIRS "." PRIV_REQUIRES esp_wifi esp_netif nvs_flash esp_http_server esp_timer lwip esp_event json
    EMBED_TXTFILES "index.html" "admin.html")
# Inspect Ethernet frames before IP routing.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ethernet_input")

# Only the separate local trial build uses the disposable test identity.
if(SHOP_CAPPORT_TEST)
    if(NOT EXISTS "${CMAKE_BINARY_DIR}/portal-test.h" OR
       NOT EXISTS "${CMAKE_BINARY_DIR}/Portal-Test-CA.cer")
        message(FATAL_ERROR "Run tools/portal_test_ca.py and use -B build/venue-test")
    endif()
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_BINARY_DIR}/Portal-Test-CA.cer"
                           BINARY RENAME_TO portal_test_ca)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SHOP_CAPPORT_TEST=1)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_BINARY_DIR}")
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::esp_https_server)
endif()
