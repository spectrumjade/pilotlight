/*
 * pl_board: the few board-specific facts Pilot Light needs (status LED, BOOT
 * button, which uplinks the hardware has). One definition per board in
 * src/boards/, chosen with CONFIG_PL_BOARD_*. A definition can list variants
 * that pl_board_init() recognises by their Ethernet chip (docs/DESIGN.md 1).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Uplink hardware a board provides (bit mask). */
#define PL_BOARD_UPLINK_WIFI  (1u << 0)
#define PL_BOARD_UPLINK_ETH   (1u << 1)   /* W5500 on SPI (pl_board_t.eth) */

#define PL_BOARD_GPIO_NONE    (-1)
#define PL_BOARD_PIXELS       2

/* A WIZnet W5500 Ethernet chip on SPI. */
typedef struct {
    int mosi, miso, sclk, cs;
    int irq;                  /* INTn, active low */
    int rst;                  /* RSTn, active low */
    int spi_mhz;
} pl_board_eth_t;

typedef struct {
    const char *name;
    int  led_gpio;            /* plain LED; PL_BOARD_GPIO_NONE if there is none */
    bool led_active_low;
    int  pixel_gpio[PL_BOARD_PIXELS];   /* NeoPixels (WS2812); 0 = none */
    int  button_gpio;         /* PL_BOARD_GPIO_NONE if no usable button */
    bool button_active_low;
    bool button_pullup;       /* enable the internal pull-up */
    uint32_t uplinks;         /* PL_BOARD_UPLINK_* */
    const pl_board_eth_t *eth;  /* NULL: no Ethernet */
} pl_board_t;

/* The board: the one selected at build time, or after pl_board_init() the
 * variant of it that was recognised. */
const pl_board_t *pl_board_get(void);

/* Recognise the board variant (probing for an Ethernet chip), then
 * configure the LEDs (off) and the button input. Pins that something else
 * drives are left alone. Call once at boot. */
esp_err_t pl_board_init(void);

/* Status LED: 0xRRGGBB on NeoPixels, on unless 0 on a plain LED. */
void pl_board_led_set(uint32_t rgb);

/* True while the button is held down (handles polarity). False without one. */
bool pl_board_button_pressed(void);

#ifdef __cplusplus
}
#endif
