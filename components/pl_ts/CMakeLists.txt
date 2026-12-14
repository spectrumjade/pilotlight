idf_component_register(
    SRCS "src/pl_ts.c"
    INCLUDE_DIRS "include"
    REQUIRES pl_core pl_settings pl_uplink microlink esp_event esp_timer nvs_flash
)
