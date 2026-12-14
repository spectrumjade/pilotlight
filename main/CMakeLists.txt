idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES pl_board pl_core microlink nvs_flash esp_system app_update esp_app_format esp_psram
)
