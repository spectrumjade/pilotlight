idf_component_register(
    SRCS "src/pl_uplink.c"
         "src/pl_uplink_eth.c"
         "src/pl_uplink_wifi.c"
         "src/pl_fwd_guard.c"
         "src/pl_mdns.c"
         "src/pl_mdns_scan.c"
    INCLUDE_DIRS "include"
    REQUIRES pl_core pl_settings esp_netif esp_event esp_wifi esp_timer lwip
    PRIV_REQUIRES espressif__mdns espressif__w5500 pl_board pl_diag esp_eth esp_driver_spi esp_driver_gpio
)

# Compile our lwIP hooks (pl_lwip_hooks.h) into the lwip component. Only
# lwIP's own sources see them, which is where the hooks are called.
idf_component_get_property(lwip_lib lwip COMPONENT_LIB)
target_compile_definitions(${lwip_lib} PRIVATE "ESP_IDF_LWIP_HOOK_FILENAME=\"pl_lwip_hooks.h\"")
target_include_directories(${lwip_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/include")
# lwIP calls the hook, so make sure the linker keeps it whatever the
# archive order.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u pl_fwd_guard_ip4_input")
