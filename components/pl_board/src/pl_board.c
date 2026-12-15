#include "pl_board.h"
#include "pl_board_def.h"
#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

static const char *TAG = "pl_board";

static bool s_led;
static rmt_channel_handle_t s_pixel[PL_BOARD_PIXELS];
static rmt_encoder_handle_t s_enc[PL_BOARD_PIXELS];
static uint8_t s_grb[3];                   /* sent: must stay valid while transmitting */
static uint32_t s_shown;

const pl_board_t *pl_board_get(void) {
    return &pl_board_def;
}

/* Drives the pin both ways, at its weakest and for a few microseconds. It
 * follows if there is an LED, a NeoPixel (boards differ: some add a pull
 * resistor) or nothing. If it doesn't, another chip's output holds it, such as
 * a camera's: leave such a pin alone. */
static bool pin_is_free(int gpio) {
    bool follows = true;
    gpio_reset_pin(gpio);
    gpio_set_drive_capability(gpio, GPIO_DRIVE_CAP_0);
    for (int level = 0; level < 2; level++) {
        gpio_set_level(gpio, level);
        gpio_set_direction(gpio, GPIO_MODE_INPUT_OUTPUT);
        esp_rom_delay_us(5);
        if (gpio_get_level(gpio) != level) follows = false;
        gpio_set_direction(gpio, GPIO_MODE_INPUT);
    }
    gpio_reset_pin(gpio);
    if (!follows) ESP_LOGI(TAG, "GPIO%d is in use: no LED there", gpio);
    return follows;
}

static void pixel_init(int i) {
    int gpio = pl_board_def.pixel_gpio[i];
    if (gpio <= 0 || !pin_is_free(gpio)) return;
    rmt_tx_channel_config_t ch = {
        .gpio_num = gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,      /* 0.1 us */
        .mem_block_symbols = 48,                /* holds the 24 bits: no refills, no timing trouble */
        .trans_queue_depth = 1,
    };
    rmt_bytes_encoder_config_t enc = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },
        .flags.msb_first = 1,
    };
    if (rmt_new_tx_channel(&ch, &s_pixel[i]) != ESP_OK) {
        s_pixel[i] = NULL;
        return;
    }
    if (rmt_new_bytes_encoder(&enc, &s_enc[i]) != ESP_OK || rmt_enable(s_pixel[i]) != ESP_OK) {
        rmt_del_channel(s_pixel[i]);
        s_pixel[i] = NULL;
        return;
    }
    gpio_set_drive_capability(gpio, GPIO_DRIVE_CAP_0);      /* plenty for a data input */
}

static void pixels_show(uint32_t rgb) {
    s_grb[0] = (uint8_t)(rgb >> 8);
    s_grb[1] = (uint8_t)(rgb >> 16);
    s_grb[2] = (uint8_t)rgb;
    rmt_transmit_config_t tx = { .loop_count = 0 };
    for (int i = 0; i < PL_BOARD_PIXELS; i++) {
        if (s_pixel[i]) rmt_transmit(s_pixel[i], s_enc[i], s_grb, sizeof(s_grb), &tx);
    }
    for (int i = 0; i < PL_BOARD_PIXELS; i++) {
        if (s_pixel[i]) rmt_tx_wait_all_done(s_pixel[i], 10);
    }
}

esp_err_t pl_board_init(void) {
    const pl_board_t *b = &pl_board_def;
    if (b->led_gpio != PL_BOARD_GPIO_NONE) {
        s_led = pin_is_free(b->led_gpio);
        if (s_led) {
            gpio_set_level(b->led_gpio, b->led_active_low ? 1 : 0);
            gpio_config_t led = {
                .pin_bit_mask = 1ULL << b->led_gpio,
                .mode = GPIO_MODE_OUTPUT,
            };
            esp_err_t err = gpio_config(&led);
            if (err != ESP_OK) return err;
        }
    }
    for (int i = 0; i < PL_BOARD_PIXELS; i++) pixel_init(i);
    pixels_show(0);                             /* it keeps its color over a restart */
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

void pl_board_led_set(uint32_t rgb) {
    const pl_board_t *b = &pl_board_def;
    if (rgb == s_shown) return;
    s_shown = rgb;
    if (s_led) gpio_set_level(b->led_gpio, ((rgb != 0) != b->led_active_low) ? 1 : 0);
    pixels_show(rgb);
}

bool pl_board_button_pressed(void) {
    const pl_board_t *b = &pl_board_def;
    if (b->button_gpio == PL_BOARD_GPIO_NONE) return false;
    int level = gpio_get_level(b->button_gpio);
    return b->button_active_low ? level == 0 : level == 1;
}
