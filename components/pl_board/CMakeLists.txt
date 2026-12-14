idf_component_register(
    SRCS "src/pl_board.c"
         "src/boards/xiao_esp32s3.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_driver_gpio
)
