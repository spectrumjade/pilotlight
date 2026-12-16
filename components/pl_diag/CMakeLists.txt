# pl_diag: log ring (captures ESP_LOG output), ping, TCP connect test,
# coredump access. ESP-IDF shell around pl_core's pure log ring.
idf_component_register(
    SRCS "src/pl_diag_log.c"
         "src/pl_diag_net.c"
         "src/pl_diag_coredump.c"
         "src/pl_diag_sys.c"
    INCLUDE_DIRS "include"
    REQUIRES pl_core esp_netif lwip esp_system
    PRIV_REQUIRES espcoredump esp_partition esp_timer log
)
