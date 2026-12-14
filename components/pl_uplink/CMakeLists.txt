idf_component_register(
    SRCS "src/pl_uplink.c"
         "src/pl_uplink_wifi.c"
    INCLUDE_DIRS "include"
    REQUIRES pl_core pl_settings esp_netif esp_event esp_wifi esp_timer
)
