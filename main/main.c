/*
 * Pilot Light: app_main only wires modules together.
 *
 * Phase 2 skeleton: boot banner, NVS, board (LED/button). Networking,
 * settings, web UI, OTA and recovery arrive in later phases (docs/DESIGN.md).
 */
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "microlink.h"
#include "pl_board.h"

static const char *TAG = "pilotlight";

static const char *reset_reason_str(esp_reset_reason_t r) {
    switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "external pin";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "other watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    case ESP_RST_EFUSE:     return "eFuse";
    case ESP_RST_PWR_GLITCH:return "power glitch";
    case ESP_RST_CPU_LOCKUP:return "CPU lockup";
    default:                return "unknown";
    }
}

static void print_banner(void) {
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (running) esp_ota_get_state_partition(running, &ota_state);

    ESP_LOGI(TAG, "Pilot Light %s (ESP-IDF %s, built %s %s)",
             app->version, app->idf_ver, app->date, app->time);
    ESP_LOGI(TAG, "Board: %s, device name: %s", pl_board_get()->name,
             microlink_default_device_name());
    ESP_LOGI(TAG, "Running slot: %s @0x%" PRIx32 " (ota state %d)",
             running ? running->label : "?", running ? running->address : 0, (int)ota_state);
    ESP_LOGI(TAG, "Reset reason: %s", reset_reason_str(esp_reset_reason()));
    ESP_LOGI(TAG, "PSRAM: %u bytes, free internal heap: %u bytes",
             (unsigned)esp_psram_get_size(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

static esp_err_t init_nvs(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES) {
        /* The partition is full and unusable as is: erasing is the only way
         * forward (settings and keys are lost; recovery provisions again). */
        ESP_LOGE(TAG, "NVS has no free pages; erasing it");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    } else if (err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Written by a newer ESP-IDF (e.g. after an OTA rollback). Erasing
         * would destroy the settings and Tailscale keys the newer firmware
         * still needs, so run without NVS instead. Handled in phase 3/7. */
        ESP_LOGE(TAG, "NVS was written by a newer ESP-IDF; not erasing it");
    }
    return err;
}

void app_main(void) {
    print_banner();

    esp_err_t err = init_nvs();
    if (err != ESP_OK) ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));

    ESP_ERROR_CHECK(pl_board_init());

    /* Skeleton heartbeat: blink the status LED, report the button. */
    bool led = false;
    bool was_pressed = false;
    for (;;) {
        led = !led;
        pl_board_led_set(led);
        bool pressed = pl_board_button_pressed();
        if (pressed != was_pressed) {
            ESP_LOGI(TAG, "BOOT button %s", pressed ? "pressed" : "released");
            was_pressed = pressed;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}
