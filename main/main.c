/*
 * Pilot Light: app_main only wires modules together.
 *
 * Boot order: banner, NVS, settings, board, network stack, uplink
 * (WiFi), Tailscale manager, serial console. The web UI, OTA and recovery
 * arrive in later phases (docs/DESIGN.md).
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "microlink.h"
#include "pl_board.h"
#include "pl_console.h"
#include "pl_settings.h"
#include "pl_ts.h"
#include "pl_uplink.h"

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
    ESP_LOGI(TAG, "Board: %s", pl_board_get()->name);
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
         * still needs, so run on defaults without NVS instead (settings can't
         * be saved until the newer firmware is back or a factory reset). */
        ESP_LOGE(TAG, "NVS was written by a newer ESP-IDF; not erasing it");
    }
    return err;
}

static volatile bool s_led_enabled = true;

/* Settings changes that pl_ts doesn't own (it restarts MicroLink itself on
 * PL_CHANGE_TS). Runs on the default event loop: hand off, don't block. */
static void on_settings_changed(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    const pl_settings_changed_t *ev = data;
    if (id != PL_SETTINGS_EVT_CHANGED || !ev) return;
    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) {
        ESP_LOGE(TAG, "Out of memory applying settings; they apply at reboot");
        return;
    }
    pl_settings_get(s);
    if (ev->changes & PL_CHANGE_LIVE) {
        s_led_enabled = s->device.led;
        esp_log_level_set("*", (esp_log_level_t)s->device.log_level);
    }
    if (ev->changes & PL_CHANGE_HOSTNAME) pl_uplink_wifi_set_hostname(s->device.hostname);
    if (ev->changes & PL_CHANGE_UPLINK) pl_uplink_wifi_reconfigure(s);
    if (ev->changes & PL_CHANGE_WEB) ESP_LOGI(TAG, "Web settings saved (the web server arrives in a later version)");
    memset(s, 0, sizeof(*s));   /* holds secrets */
    free(s);
}

/* LED: solid while Tailscale is connected, slow blink while connecting,
 * fast blink with no uplink, off if the user turned it off. The BOOT
 * button is only reported for now (phase 7 gives it actions). */
static void status_loop(void) {
    bool was_pressed = false;
    for (uint32_t tick = 0;; tick++) {
        pl_ts_status_t ts;
        pl_ts_get_status(&ts);
        bool on;
        if (!s_led_enabled) {
            on = false;
        } else if (ts.running && ts.state == ML_STATE_CONNECTED) {
            on = true;
        } else if (pl_uplink_active()) {
            on = (tick / 5) % 2 == 0;     /* 0.5 s on / 0.5 s off */
        } else {
            on = tick % 2 == 0;           /* 0.1 s on / 0.1 s off */
        }
        pl_board_led_set(on);
        bool pressed = pl_board_button_pressed();
        if (pressed != was_pressed) {
            ESP_LOGI(TAG, "BOOT button %s", pressed ? "pressed" : "released");
            was_pressed = pressed;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void) {
    print_banner();

    esp_err_t err = init_nvs();
    if (err != ESP_OK) ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
    pl_settings_init(err == ESP_OK);

    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) abort();
    pl_settings_get(s);
    esp_log_level_set("*", (esp_log_level_t)s->device.log_level);
    ESP_LOGI(TAG, "Hostname: %s", s->device.hostname);

    ESP_ERROR_CHECK(pl_board_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(PL_SETTINGS_EVENT, PL_SETTINGS_EVT_CHANGED,
                                               on_settings_changed, NULL));

    err = pl_console_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Console failed to start: %s", esp_err_to_name(err));

    ESP_ERROR_CHECK(pl_ts_start());
    if (s->wifi.count == 0) {
        ESP_LOGW(TAG, "No WiFi network configured. Provision over the serial console, e.g.:");
        ESP_LOGW(TAG, "  set {\"wifi\":{\"networks\":[{\"ssid\":\"MyWiFi\",\"password\":\"...\"}]}}");
        ESP_LOGW(TAG, "(changes apply at once)");
    }
    err = pl_uplink_mgr_start(s);
    if (err != ESP_OK) ESP_LOGE(TAG, "Uplink failed to start: %s", esp_err_to_name(err));

    s_led_enabled = s->device.led;
    memset(s, 0, sizeof(*s));   /* holds secrets */
    free(s);
    status_loop();
}
