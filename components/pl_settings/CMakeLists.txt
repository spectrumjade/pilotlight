idf_component_register(
    SRCS "src/pl_settings.c"
    INCLUDE_DIRS "include"
    REQUIRES pl_core nvs_flash esp_hw_support esp_event
)
