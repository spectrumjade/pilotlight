#include "pl_board.h"
#include "pl_board_def.h"
#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "pl_board";

static const pl_board_t *s_board = &pl_board_def;
static bool s_led;
static rmt_channel_handle_t s_pixel[PL_BOARD_PIXELS];
static rmt_encoder_handle_t s_enc[PL_BOARD_PIXELS];
static uint8_t s_grb[3];                   /* sent: must stay valid while transmitting */
static uint32_t s_shown;

const pl_board_t *pl_board_get(void) {
    return s_board;
}

/* Drives the pin both ways, at its weakest and for a few microseconds. It
 * follows if there is an LED, a NeoPixel (boards differ: some add a pull
 * resistor) or nothing. If it doesn't, another chip's output holds it, such as
 * a camera's: leave such a pin alone. */
static bool pin_follows(int gpio) {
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
    return follows;
}

static bool pin_is_free(int gpio) {
    bool free = pin_follows(gpio);
    if (!free) ESP_LOGI(TAG, "GPIO%d is in use: no LED there", gpio);
    return free;
}

/* ---- Ethernet chip probe ----
 * A W5500 answers 0x04 from its version register (VERSIONR, 0x0039 in the
 * common block). Its pins are first checked like the LED pins: the chip's
 * inputs follow, a pin another chip drives doesn't, and then nothing is sent.
 * MISO gets a pull-down, so with no chip there the read is 0x00. Takes about
 * 100 ms on a board without one. */
#define W5500_VERSIONR    0x0039
#define W5500_VERSION     0x04
#define W5500_SPI_HOST    SPI2_HOST

static bool w5500_probe(const pl_board_eth_t *e) {
    const int outs[] = { e->cs, e->sclk, e->mosi, e->rst };
    for (size_t i = 0; i < sizeof(outs) / sizeof(outs[0]); i++) {
        if (!pin_follows(outs[i])) {
            ESP_LOGD(TAG, "GPIO%d is driven by something: no W5500 probe", outs[i]);
            return false;
        }
    }
    gpio_config_t rst = { .pin_bit_mask = 1ULL << e->rst, .mode = GPIO_MODE_OUTPUT };
    gpio_set_level(e->rst, 0);
    gpio_config(&rst);
    esp_rom_delay_us(1000);                 /* >= 500 us */
    gpio_set_level(e->rst, 1);

    spi_bus_config_t bus = {
        .mosi_io_num = e->mosi, .miso_io_num = e->miso, .sclk_io_num = e->sclk,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
    };
    if (spi_bus_initialize(W5500_SPI_HOST, &bus, SPI_DMA_DISABLED) != ESP_OK) return false;
    gpio_pullup_dis(e->miso);
    gpio_pulldown_en(e->miso);
    spi_device_interface_config_t dev = {
        .command_bits = 16,                 /* W5500 frame: 16-bit address ... */
        .address_bits = 8,                  /* ... then the control byte */
        .mode = 0,
        .clock_speed_hz = 1000 * 1000,
        .spics_io_num = e->cs,
        .queue_size = 1,
    };
    spi_device_handle_t h = NULL;
    uint8_t got = 0;
    bool found = false;
    if (spi_bus_add_device(W5500_SPI_HOST, &dev, &h) == ESP_OK) {
        /* it can answer 0 for a few ms after reset */
        for (int i = 0; i < 10 && !found; i++) {
            spi_transaction_t t = {
                .cmd = W5500_VERSIONR,
                .addr = 0x00,               /* common block, read, variable length */
                .length = 8,
                .rxlength = 8,
                .flags = SPI_TRANS_USE_RXDATA | SPI_TRANS_USE_TXDATA,
            };
            if (spi_device_polling_transmit(h, &t) == ESP_OK) got = t.rx_data[0];
            found = got == W5500_VERSION;
            if (!found) vTaskDelay(pdMS_TO_TICKS(10));
        }
        spi_bus_remove_device(h);
    }
    spi_bus_free(W5500_SPI_HOST);
    const int pins[] = { e->cs, e->sclk, e->mosi, e->miso };
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) gpio_reset_pin(pins[i]);
    if (!found) {
        gpio_reset_pin(e->rst);
        ESP_LOGD(TAG, "No W5500 (read 0x%02x)", got);
    }
    return found;
}

static void detect_variant(void) {
    for (int i = 0; i < pl_board_variant_count; i++) {
        const pl_board_t *v = pl_board_variants[i];
        if (v->eth && w5500_probe(v->eth)) {
            s_board = v;
            ESP_LOGI(TAG, "W5500 Ethernet found");
            return;
        }
    }
}

static void pixel_init(int i) {
    int gpio = s_board->pixel_gpio[i];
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
    detect_variant();
    const pl_board_t *b = s_board;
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
    const pl_board_t *b = s_board;
    if (rgb == s_shown) return;
    s_shown = rgb;
    if (s_led) gpio_set_level(b->led_gpio, ((rgb != 0) != b->led_active_low) ? 1 : 0);
    pixels_show(rgb);
}

bool pl_board_button_pressed(void) {
    const pl_board_t *b = s_board;
    if (b->button_gpio == PL_BOARD_GPIO_NONE) return false;
    int level = gpio_get_level(b->button_gpio);
    return b->button_active_low ? level == 0 : level == 1;
}
