# pl_recovery: failed-boot counter, recovery ladder, auto-revert, LKG,
# rescue AP with captive DNS, deliberate restarts (docs/DESIGN.md 8, 9).
idf_component_register(
    SRCS "src/pl_recovery.c" "src/pl_captive_dns.c"
    INCLUDE_DIRS "include"
    REQUIRES pl_core json
    PRIV_REQUIRES pl_settings pl_ts pl_uplink pl_ota pl_diag nvs_flash esp_timer esp_wifi esp_netif lwip log
)
