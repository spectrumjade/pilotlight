/*
 * Any ESP32-S3 board with 8 MB flash and 8 MB octal PSRAM. One image for all
 * of them: the chip is the same, so most boards can't be told apart, and
 * every usual status LED is driven instead.
 *   - Plain LED: GPIO21, lit when LOW (Seeed XIAO ESP32-S3).
 *   - NeoPixel: GPIO48 (most boards, Espressif DevKitC-1 v1.0) or GPIO38
 *     (DevKitC-1 v1.1). On the XIAO Sense both belong to the camera.
 *   - BOOT button: GPIO0. Strapping pin, sampled at reset (held = ROM download
 *     mode); a normal input afterwards. Pressed pulls it low.
 *
 * Boards with an Ethernet chip are recognised at start by asking the chip
 * for its version over SPI (pl_board.c), and then use their own definition:
 *   - Waveshare ESP32-S3-ETH: W5500 (MOSI 11, MISO 12, SCLK 13, CS 14,
 *     INT 10, RST 9), a NeoPixel on GPIO21, BOOT on GPIO0. 38 and 48 are
 *     the camera's.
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

static const pl_board_eth_t waveshare_eth_pins = {
    .mosi = 11, .miso = 12, .sclk = 13, .cs = 14, .irq = 10, .rst = 9,
    .spi_khz = 26667,       /* 80 MHz / 3, ESPHome's default for the W5500 */
};

static const pl_board_t waveshare_eth = {
    .name = "Waveshare ESP32-S3-ETH",
    .led_gpio = PL_BOARD_GPIO_NONE,
    .pixel_gpio = { 21, 0 },
    .button_gpio = 0,
    .button_active_low = true,
    .button_pullup = true,
    .uplinks = PL_BOARD_UPLINK_WIFI | PL_BOARD_UPLINK_ETH,
    .eth = &waveshare_eth_pins,
};

const pl_board_t *const pl_board_variants[] = { &waveshare_eth };
const int pl_board_variant_count = sizeof(pl_board_variants) / sizeof(pl_board_variants[0]);
#endif
