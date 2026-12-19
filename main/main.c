/*
 * Pilot Light: app_main only wires modules together.
 *
 * Boot order: log ring, banner, NVS, OTA state, recovery (counts the boot
 * and loads the settings it picks), admin password, board, network stack,
 * serial console, Tailscale manager, clock (SNTP), uplink (WiFi), mDNS, DNS for
 * exit-node clients, web server, firmware confirm, recovery ladder. Then the
 * main task runs the LED and button.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_task_wdt.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "microlink.h"
#include "pl_board.h"
#include "pl_console.h"
#include "pl_cpustat.h"
#include "pl_diag.h"
#include "pl_exitdns.h"
#include "pl_led.h"
#include "pl_ota.h"
#include "pl_recovery.h"
#include "pl_settings.h"
#include "pl_time.h"
#include "pl_ts.h"
#include "pl_uplink.h"
#include "pl_web.h"

static const char *TAG = "pilotlight";

static void print_banner(void) {
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (running) esp_ota_get_state_partition(running, &ota_state);

    ESP_LOGI(TAG, "Pilot Light %s (ESP-IDF %s, built %s %s)",
             app->version, app->idf_ver, app->date, app->time);
    ESP_LOGI(TAG, "Running slot: %s @0x%" PRIx32 " (ota state %d)",
             running ? running->label : "?", running ? running->address : 0, (int)ota_state);
    ESP_LOGI(TAG, "Reset reason: %s", pl_diag_reset_reason_name(esp_reset_reason()));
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
        pl_time_set_server(s->time.ntp_server);
    }
    if (ev->changes & PL_CHANGE_HOSTNAME) {
        pl_uplink_wifi_set_hostname(s->device.hostname);
        pl_uplink_eth_set_hostname(s->device.hostname);
    }
    if (ev->changes & (PL_CHANGE_HOSTNAME | PL_CHANGE_WEB)) pl_mdns_update(s->device.hostname, s->web.lan);
    if (ev->changes & PL_CHANGE_UPLINK) pl_uplink_wifi_reconfigure(s);
    if (ev->changes & PL_CHANGE_ETH) pl_uplink_eth_reconfigure(s);
    if (ev->changes & PL_CHANGE_WEB) ESP_LOGI(TAG, "Web access settings changed (they apply to the next request)");
    memset(s, 0, sizeof(*s));   /* holds secrets */
    free(s);
}

/* LED and BOOT button (docs/DESIGN.md 9.5; patterns in pl_led.c). Hold
 * BOOT 5 s for the rescue AP, 15 s for a factory reset: the LED changes
 * pattern at each mark so you know when to let go. */
static void status_loop(void) {
    pl_button_t btn;
    pl_button_init(&btn);
    pl_ts_status_t *ts = malloc(sizeof(*ts));
    pl_recovery_info_t *ri = malloc(sizeof(*ri));
    if (!ts || !ri) abort();
    pl_led_pattern_t shown = PL_LED_OFF;
    /* Deadlock backstop: a pass every 50 ms (30 s watchdog). */
    esp_task_wdt_add(NULL);
    for (uint32_t tick = 0;; tick++) {
        esp_task_wdt_reset();
        uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
        pl_button_event_t ev = pl_button_step(&btn, pl_board_button_pressed(), ms);
        if (ev == PL_BUTTON_RESCUE) {
            ESP_LOGW(TAG, "BOOT button held 5 s: rescue access point");
            pl_recovery_rescue_ap(true);
        } else if (ev == PL_BUTTON_FACTORY_RESET) {
            pl_board_led_set(pl_led_color(PL_LED_HOLD_RESET));
            pl_recovery_factory_reset("BOOT button held 15 s");
        }
        if (tick % 5 == 0) {                 /* state twice a second is plenty */
            pl_ts_get_status(ts);
            pl_recovery_get_info(ri);
        }
        pl_led_in_t in = {
            .led_enabled = s_led_enabled,
            .provisioned = pl_settings_is_provisioned(),
            .connected = ts->running && ts->state == ML_STATE_CONNECTED,
            .needs_login = ts->running && ts->state == ML_STATE_NEEDS_LOGIN,
            .auth_failed = ts->running && ts->state == ML_STATE_AUTH_FAILED,
            .safe_mode = ri->safe_mode,
            .no_uplink_s = ts->no_uplink_s,
            .no_tailscale_s = ts->no_tailscale_s,
            .rescue_ap = ri->ap_on,
            .updating = pl_ota_busy() || pl_ota_pending(),
            .hold = pl_button_hold_level(&btn, ms),
        };
        pl_led_pattern_t p = pl_led_pick(&in);
        if (p != shown) {
            ESP_LOGD(TAG, "LED: %s", pl_led_name(p));
            shown = p;
        }
        pl_board_led_set(pl_led_on(p, ms) ? pl_led_color(p) : 0);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

#define LOG_RING_BYTES (64 * 1024)   /* PSRAM; about 800 lines */

/* Reserved WiFi TX buffers and the queue behind them: what the load tests ran
 * with. SPIRAM_IGNORE_NOTFOUND, for one, silently turns both off. */
#if !CONFIG_ESP_WIFI_STATIC_TX_BUFFER || !CONFIG_ESP_WIFI_CACHE_TX_BUFFER_NUM
#error "WiFi TX buffers must be static, with a cache queue (see sdkconfig.defaults)"
#endif

void app_main(void) {
    esp_err_t err = pl_diag_log_start(LOG_RING_BYTES);
    print_banner();
    pl_cpustat_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Log ring unavailable: %s", esp_err_to_name(err));

    err = init_nvs();
    if (err != ESP_OK) ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
    bool nvs_ok = err == ESP_OK;
    pl_ota_init();                    /* first: recovery needs to know about a rollback */
    /* Before the boot decision: an Ethernet board is provisioned without WiFi. */
    ESP_ERROR_CHECK(pl_board_init());
    ESP_LOGI(TAG, "Board: %s", pl_board_get()->name);
    pl_settings_set_eth_present(pl_board_get()->eth != NULL);
    pl_recovery_boot(nvs_ok);

    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) abort();
    pl_settings_get(s);
    esp_log_level_set("*", (esp_log_level_t)s->device.log_level);
    ESP_LOGI(TAG, "Hostname: %s", s->device.hostname);

    err = pl_web_auth_init(nvs_ok);
    if (err != ESP_OK) ESP_LOGE(TAG, "Admin password setup failed: %s", esp_err_to_name(err));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(PL_SETTINGS_EVENT, PL_SETTINGS_EVT_CHANGED,
                                               on_settings_changed, NULL));

    err = pl_console_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Console failed to start: %s", esp_err_to_name(err));

    ESP_ERROR_CHECK(pl_ts_start());
    err = pl_time_start(s->time.ntp_server);
    if (err != ESP_OK) ESP_LOGW(TAG, "Clock sync failed to start: %s", esp_err_to_name(err));
    if (!pl_settings_provisioned_by(s)) {
        ESP_LOGW(TAG, "No WiFi network configured. Join the setup WiFi shown above and open http://192.168.4.1/,");
        ESP_LOGW(TAG, "or use the serial console: set {\"wifi\":{\"networks\":[{\"ssid\":\"MyWiFi\",\"password\":\"...\"}]}}");
    }
    err = pl_uplink_mgr_start(s);
    if (err != ESP_OK) ESP_LOGE(TAG, "Uplink failed to start: %s", esp_err_to_name(err));
    err = pl_mdns_start(s->device.hostname, s->web.lan);
    if (err != ESP_OK) ESP_LOGW(TAG, "mDNS failed to start (%s): use the address instead of %s.local",
                                esp_err_to_name(err), s->device.hostname);
    err = pl_exitdns_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "DNS for exit-node clients failed to start: %s", esp_err_to_name(err));
    err = pl_web_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Web server failed to start: %s", esp_err_to_name(err));
    pl_recovery_watch_web(err == ESP_OK);
    err = pl_ota_confirm_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Firmware confirm watcher failed to start: %s", esp_err_to_name(err));
    err = pl_recovery_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "Recovery ladder failed to start: %s", esp_err_to_name(err));

    s_led_enabled = s->device.led;
    memset(s, 0, sizeof(*s));   /* holds secrets */
    free(s);
    status_loop();
}
