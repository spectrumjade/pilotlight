# pl_ota: firmware upload into the other slot, the strict confirm of a new
# image, and rollback detection (docs/DESIGN.md section 6).
idf_component_register(
    SRCS "src/pl_ota.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES pl_core pl_settings pl_ts pl_diag app_update esp_app_format nvs_flash esp_timer lwip log
)
