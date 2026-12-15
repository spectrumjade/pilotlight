/*
 * Status LED patterns and BOOT button holds (docs/DESIGN.md 9.5), pure.
 * The device shell polls every 100 ms: pl_button_step() with the button
 * level, pl_led_pick() with the device state, pl_led_on() for the LED.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PL_LED_OFF = 0,
    PL_LED_PROVISIONING,     /* double blink every 2 s */
    PL_LED_CONNECTING,       /* 1 Hz blink (also: no uplink) */
    PL_LED_NEEDS_LOGIN,      /* triple blink every 2 s */
    PL_LED_CONNECTED,        /* 50 ms heartbeat every 5 s */
    PL_LED_RESCUE,           /* 4 Hz blink */
    PL_LED_UPDATING,         /* 10 Hz flicker */
    PL_LED_HOLD,             /* button held, < 5 s: solid */
    PL_LED_HOLD_RESCUE,      /* held >= 5 s: release for the rescue AP */
    PL_LED_HOLD_RESET,       /* held >= 15 s: release to factory reset */
} pl_led_pattern_t;

typedef struct {
    bool led_enabled;        /* device.led: off hides the routine patterns */
    bool provisioned;
    bool connected;
    bool needs_login;
    bool rescue_ap;
    bool updating;           /* firmware upload, or new firmware on probation */
    uint8_t hold;            /* pl_button_hold_level() */
} pl_led_in_t;

pl_led_pattern_t pl_led_pick(const pl_led_in_t *in);
bool pl_led_on(pl_led_pattern_t p, uint32_t ms);
/* Color of the pattern while lit, 0xRRGGBB, for NeoPixels: dim, they dazzle. */
uint32_t pl_led_color(pl_led_pattern_t p);
const char *pl_led_name(pl_led_pattern_t p);

/* ---- button ---- */

#define PL_BUTTON_RESCUE_MS   5000
#define PL_BUTTON_RESET_MS    15000

typedef enum {
    PL_BUTTON_NONE = 0,
    PL_BUTTON_RESCUE,        /* released after 5..15 s */
    PL_BUTTON_FACTORY_RESET, /* released after >= 15 s */
} pl_button_event_t;

typedef struct {
    bool armed;              /* seen released at least once (a press held from boot is ignored) */
    bool down;
    uint32_t since;
} pl_button_t;

void pl_button_init(pl_button_t *b);
pl_button_event_t pl_button_step(pl_button_t *b, bool pressed, uint32_t now_ms);

/* 0 not held, 1 held, 2 past the rescue mark, 3 past the reset mark. */
uint8_t pl_button_hold_level(const pl_button_t *b, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
