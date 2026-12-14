/*
 * Seeed Studio XIAO ESP32-S3
 *
 * From Seeed's wiki (xiao_esp32s3_getting_started, xiao_esp32s3_pin_multiplexing):
 *   - USER LED: GPIO21, lit when the pin is LOW (active-low).
 *   - BOOT button: GPIO0. Strapping pin, sampled at reset (held = ROM download
 *     mode); a normal input afterwards. Pressed pulls it low.
 *   - ESP32-S3R8: 8 MB flash, 8 MB in-package octal PSRAM, U.FL antenna.
 */
#include "sdkconfig.h"
#include "pl_board_def.h"

#ifdef CONFIG_PL_BOARD_XIAO_ESP32S3
const pl_board_t pl_board_def = {
    .name = "Seeed XIAO ESP32-S3",
    .led_gpio = 21,
    .led_active_low = true,
    .button_gpio = 0,
    .button_active_low = true,
    .button_pullup = true,
    .uplinks = PL_BOARD_UPLINK_WIFI,
};
#endif
