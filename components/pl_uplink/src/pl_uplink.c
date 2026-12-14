#include "pl_uplink.h"
#include <string.h>
#include "esp_log.h"
#include "pl_text.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "pl_uplink";

ESP_EVENT_DEFINE_BASE(PL_UPLINK_EVENT);

#define MAX_UPLINKS 2

static pl_uplink_t *s_uplinks[MAX_UPLINKS];   /* priority order */
static int s_count;
static pl_uplink_t *s_active;
static uint32_t s_active_ip;
static SemaphoreHandle_t s_mux;

static uint32_t uplink_ip(const pl_uplink_t *u) {
    pl_uplink_info_t info;
    u->get_info(u, &info);
    return info.ipv4;
}

static void post(pl_uplink_evt_id_t id, const pl_uplink_t *u, uint32_t ip) {
    pl_uplink_evt_t ev = { .ipv4 = ip };
    if (u) strlcpy(ev.name, u->name, sizeof(ev.name));
    esp_event_post(PL_UPLINK_EVENT, id, &ev, sizeof(ev), pdMS_TO_TICKS(100));
}

/* Re-evaluate which uplink is active after any uplink event. */
static void reevaluate(void) {
    xSemaphoreTake(s_mux, portMAX_DELAY);
    pl_uplink_t *best = NULL;
    for (int i = 0; i < s_count; i++) {
        if (s_uplinks[i]->is_up(s_uplinks[i])) {
            best = s_uplinks[i];
            break;
        }
    }
    uint32_t ip = best ? uplink_ip(best) : 0;
    pl_uplink_t *prev = s_active;
    uint32_t prev_ip = s_active_ip;
    s_active = best;
    s_active_ip = ip;
    if (best) {
        /* MicroLink and lwIP route through the default netif; never let the
         * rescue SoftAP become it. */
        esp_netif_set_default_netif(best->get_netif(best));
    }
    xSemaphoreGive(s_mux);

    if (!prev && best) {
        char buf[16];
        ESP_LOGI(TAG, "Uplink %s up (%s)", best->name, pl_text_ipv4_format(ip, buf));
        post(PL_UPLINK_EVT_UP, best, ip);
    } else if (prev && !best) {
        ESP_LOGW(TAG, "No uplink");
        post(PL_UPLINK_EVT_DOWN, prev, 0);
    } else if (best && (best != prev || ip != prev_ip)) {
        char buf[16];
        ESP_LOGI(TAG, "Uplink %s: address now %s", best->name, pl_text_ipv4_format(ip, buf));
        post(PL_UPLINK_EVT_ADDR_CHANGED, best, ip);
    }
}

static void on_uplink_event(pl_uplink_t *u, pl_uplink_cb_evt_t evt, void *arg) {
    (void)u;
    (void)evt;
    (void)arg;
    reevaluate();
}

esp_err_t pl_uplink_mgr_start(const pl_settings_t *s) {
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    if (!s_mux) return ESP_ERR_NO_MEM;
    /* Priority order: Ethernet first once it exists (TODO), then WiFi. */
    s_uplinks[s_count++] = pl_uplink_wifi_get();
    for (int i = 0; i < s_count; i++) {
        pl_uplink_t *u = s_uplinks[i];
        u->set_event_cb(u, on_uplink_event, NULL);
        esp_err_t err = u->start(u, s);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Uplink %s failed to start: %s", u->name, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}

pl_uplink_t *pl_uplink_active(void) {
    return s_active;
}

bool pl_uplink_get_info(pl_uplink_info_t *out) {
    memset(out, 0, sizeof(*out));
    pl_uplink_t *u = s_active ? s_active : (s_count ? s_uplinks[0] : NULL);
    if (!u) return false;
    u->get_info(u, out);
    return true;
}
