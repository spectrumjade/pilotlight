/*
 * Any ESP32-S3 board with 8 MB flash and 8 MB octal PSRAM. One image for all
 * of them: the chip is the same, so boards can't be told apart, and every
 * usual status LED is driven instead.
 *   - Plain LED: GPIO21, lit when LOW (Seeed XIAO ESP32-S3).
 *   - NeoPixel: GPIO48 (most boards, Espressif DevKitC-1 v1.0) or GPIO38
 *     (DevKitC-1 v1.1). On the XIAO Sense both belong to the camera.
 *   - BOOT button: GPIO0. Strapping pin, sampled at reset (held = ROM download
 *     mode); a normal input afterwards. Pressed pulls it low.
 */
#include "sdkconfig.h"
#include "pl_board_def.h"

#ifdef CONFIG_PL_BOARD_ESP32S3
const pl_board_t pl_board_def = {
    .name = "ESP32-S3",
    .led_gpio = 21,
    .led_active_low = true,
    .pixel_gpio = { 48, 38 },
    .button_gpio = 0,
    .button_active_low = true,
    .button_pullup = true,
    .uplinks = PL_BOARD_UPLINK_WIFI,
};
#endif
