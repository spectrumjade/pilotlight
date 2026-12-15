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
    PL_LED_CONNECTING,       /* 1 Hz blink */
    PL_LED_CONNECTED,        /* 50 ms heartbeat every 5 s */
    PL_LED_NO_UPLINK,        /* 1 blink every 2 s: no WiFi for PL_LED_PROBLEM_S */
    PL_LED_NO_TAILSCALE,     /* 2: WiFi is up, but no Tailscale for PL_LED_PROBLEM_S */
    PL_LED_NEEDS_LOGIN,      /* 3 */
    PL_LED_AUTH_FAILED,      /* 3 (another color): the control server refused the login */
    PL_LED_SAFE_MODE,        /* 4 */
    PL_LED_SETUP,            /* 4 Hz blink: setup / rescue WiFi on */
    PL_LED_UPDATING,         /* 10 Hz flicker */
    PL_LED_HOLD,             /* button held, < 5 s: solid */
    PL_LED_HOLD_RESCUE,      /* held >= 5 s: release for the rescue AP */
    PL_LED_HOLD_RESET,       /* held >= 15 s: release to factory reset */
} pl_led_pattern_t;

/* A connection problem counts as one after this long; until then: connecting */
#define PL_LED_PROBLEM_S      60

typedef struct {
    bool led_enabled;        /* device.led: off hides what needs nobody at the device */
    bool provisioned;
    bool connected;
    bool needs_login;
    bool auth_failed;
    bool safe_mode;
    uint32_t no_uplink_s;    /* how long the uplink has been down, 0 if up */
    uint32_t no_tailscale_s; /* how long the uplink has been up without Tailscale */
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
