#include "pl_board.h"
#include "pl_board_def.h"
#include "driver/gpio.h"

const pl_board_t *pl_board_get(void) {
    return &pl_board_def;
}

esp_err_t pl_board_init(void) {
    const pl_board_t *b = &pl_board_def;
    if (b->led_gpio != PL_BOARD_GPIO_NONE) {
        gpio_config_t led = {
            .pin_bit_mask = 1ULL << b->led_gpio,
            .mode = GPIO_MODE_OUTPUT,
        };
        esp_err_t err = gpio_config(&led);
        if (err != ESP_OK) return err;
        pl_board_led_set(false);
    }
    if (b->button_gpio != PL_BOARD_GPIO_NONE) {
        gpio_config_t btn = {
            .pin_bit_mask = 1ULL << b->button_gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = b->button_pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        };
        esp_err_t err = gpio_config(&btn);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

void pl_board_led_set(bool on) {
    const pl_board_t *b = &pl_board_def;
    if (b->led_gpio == PL_BOARD_GPIO_NONE) return;
    gpio_set_level(b->led_gpio, (on != b->led_active_low) ? 1 : 0);
}

bool pl_board_button_pressed(void) {
    const pl_board_t *b = &pl_board_def;
    if (b->button_gpio == PL_BOARD_GPIO_NONE) return false;
    int level = gpio_get_level(b->button_gpio);
    return b->button_active_low ? level == 0 : level == 1;
}
