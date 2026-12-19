idf_component_register(
    SRCS "main.c" "pl_console.c" "pl_cpustat.c"
    INCLUDE_DIRS "."
    REQUIRES pl_board pl_core pl_settings pl_uplink pl_ts pl_diag pl_exitdns pl_web pl_ota pl_recovery pl_time microlink
             nvs_flash esp_system esp_netif esp_event esp_timer app_update
             esp_app_format esp_psram esp_driver_usb_serial_jtag esp_driver_uart esp_driver_gpio
)
