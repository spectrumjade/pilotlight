/*
 * pl_board: the few board-specific facts Pilot Light needs (status LED, BOOT
 * button, which uplinks the hardware has). One definition per board in
 * src/boards/, chosen with CONFIG_PL_BOARD_*.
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
#define PL_BOARD_UPLINK_ETH   (1u << 1)   /* TODO: Ethernet boards (esp_eth, EMAC or W5500) */

#define PL_BOARD_GPIO_NONE    (-1)
#define PL_BOARD_PIXELS       2

typedef struct {
    const char *name;
    int  led_gpio;            /* plain LED; PL_BOARD_GPIO_NONE if there is none */
    bool led_active_low;
    int  pixel_gpio[PL_BOARD_PIXELS];   /* NeoPixels (WS2812); 0 = none */
    int  button_gpio;         /* PL_BOARD_GPIO_NONE if no usable button */
    bool button_active_low;
    bool button_pullup;       /* enable the internal pull-up */
    uint32_t uplinks;         /* PL_BOARD_UPLINK_* */
} pl_board_t;

/* The board selected at build time. */
const pl_board_t *pl_board_get(void);

/* Configure the LEDs (off) and the button input. LED pins that something
 * else drives are left alone. Call once at boot. */
esp_err_t pl_board_init(void);

/* Status LED: 0xRRGGBB on NeoPixels, on unless 0 on a plain LED. */
void pl_board_led_set(uint32_t rgb);

/* True while the button is held down (handles polarity). False without one. */
bool pl_board_button_pressed(void);

#ifdef __cplusplus
}
#endif
