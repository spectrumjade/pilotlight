#include "pl_led.h"

pl_led_pattern_t pl_led_pick(const pl_led_in_t *in) {
    switch (in->hold) {
    case 1: return PL_LED_HOLD;
    case 2: return PL_LED_HOLD_RESCUE;
    case 3: return PL_LED_HOLD_RESET;
    default: break;
    }
    if (in->updating) return PL_LED_UPDATING;
    if (in->rescue_ap) return PL_LED_RESCUE;
    if (!in->provisioned) return PL_LED_PROVISIONING;
    if (in->needs_login) return PL_LED_NEEDS_LOGIN;
    if (!in->led_enabled) return PL_LED_OFF;
    return in->connected ? PL_LED_CONNECTED : PL_LED_CONNECTING;
}

/* n short blinks (100 ms on, 100 ms off) at the start of each period */
static bool blinks(uint32_t ms, uint32_t period, unsigned n) {
    uint32_t t = ms % period;
    return t < n * 200u && (t % 200u) < 100u;
}

bool pl_led_on(pl_led_pattern_t p, uint32_t ms) {
    switch (p) {
    case PL_LED_PROVISIONING: return blinks(ms, 2000, 2);
    case PL_LED_CONNECTING:   return ms % 1000 < 500;
    case PL_LED_NEEDS_LOGIN:  return blinks(ms, 2000, 3);
    case PL_LED_CONNECTED:    return ms % 5000 < 50;
    case PL_LED_RESCUE:
    case PL_LED_HOLD_RESCUE:  return ms % 250 < 125;
    case PL_LED_UPDATING:     return ms % 100 < 50;
    case PL_LED_HOLD:         return true;
    case PL_LED_HOLD_RESET:   return ms % 100 < 50;
    default:                  return false;
    }
}

uint32_t pl_led_color(pl_led_pattern_t p) {
    switch (p) {
    case PL_LED_PROVISIONING:
    case PL_LED_RESCUE:
    case PL_LED_HOLD_RESCUE:
    case PL_LED_CONNECTED:    return 0x000c00;      /* green */
    case PL_LED_CONNECTING:   return 0x0c0400;      /* amber */
    case PL_LED_NEEDS_LOGIN:  return 0x08000c;      /* purple */
    case PL_LED_HOLD_RESET:   return 0x100000;      /* red */
    case PL_LED_UPDATING:
    case PL_LED_HOLD:         return 0x060606;      /* white */
    default:                  return 0;
    }
}

const char *pl_led_name(pl_led_pattern_t p) {
    static const char *const names[] = { "off", "provisioning", "connecting", "needs login", "connected",
                                         "rescue AP", "updating", "button held", "button: rescue AP",
                                         "button: factory reset" };
    return (unsigned)p < sizeof(names) / sizeof(names[0]) ? names[p] : "?";
}

void pl_button_init(pl_button_t *b) {
    b->armed = false;
    b->down = false;
    b->since = 0;
}

pl_button_event_t pl_button_step(pl_button_t *b, bool pressed, uint32_t now_ms) {
    if (!b->armed) {
        if (!pressed) b->armed = true;
        return PL_BUTTON_NONE;
    }
    if (pressed && !b->down) {
        b->down = true;
        b->since = now_ms;
        return PL_BUTTON_NONE;
    }
    if (!pressed && b->down) {
        b->down = false;
        uint32_t held = now_ms - b->since;
        if (held >= PL_BUTTON_RESET_MS) return PL_BUTTON_FACTORY_RESET;
        if (held >= PL_BUTTON_RESCUE_MS) return PL_BUTTON_RESCUE;
    }
    return PL_BUTTON_NONE;
}

uint8_t pl_button_hold_level(const pl_button_t *b, uint32_t now_ms) {
    if (!b->armed || !b->down) return 0;
    uint32_t held = now_ms - b->since;
    return held >= PL_BUTTON_RESET_MS ? 3 : held >= PL_BUTTON_RESCUE_MS ? 2 : 1;
}
