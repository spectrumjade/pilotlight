idf_component_register(
    SRCS "src/pl_board.c"
         "src/boards/esp32s3.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_driver_gpio
    PRIV_REQUIRES esp_driver_rmt esp_driver_spi freertos
)
