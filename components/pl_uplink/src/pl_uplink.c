#include "pl_uplink.h"
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "pl_board.h"
#include "pl_text.h"
#include "pl_uplink_pick.h"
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
static bool s_was_up[MAX_UPLINKS];
static uint32_t s_up_since[MAX_UPLINKS];   /* ms since start */
static esp_timer_handle_t s_recheck;       /* a hold running out */
static pl_uplink_t *s_held;                /* waiting out its hold (logged once) */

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
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    pl_uplink_cand_t cand[MAX_UPLINKS];
    int active = -1;
    for (int i = 0; i < s_count; i++) {
        bool up = s_uplinks[i]->is_up(s_uplinks[i]);
        if (up && !s_was_up[i]) s_up_since[i] = now;
        s_was_up[i] = up;
        cand[i] = (pl_uplink_cand_t){ up, s_up_since[i] };
        if (s_uplinks[i] == s_active) active = i;
    }
    uint32_t recheck = 0;
    int pick = pl_uplink_pick(cand, s_count, active, now, PL_UPLINK_HOLD_MS, &recheck);
    pl_uplink_t *best = pick >= 0 ? s_uplinks[pick] : NULL;
    if (s_recheck) {
        esp_timer_stop(s_recheck);
        if (recheck) esp_timer_start_once(s_recheck, (uint64_t)recheck * 1000 + 50000);
    }
    pl_uplink_t *held = NULL;
    for (int i = 0; recheck && i < s_count && !held; i++) {
        if (cand[i].up) held = s_uplinks[i];
    }
    if (held && held != s_held) {
        ESP_LOGI(TAG, "Uplink %s is up: using it in %lu s if it stays up", held->name,
                 (unsigned long)((recheck + 999) / 1000));
    }
    s_held = held;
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

static void on_recheck(void *arg) {
    (void)arg;
    reevaluate();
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
    if (!s_recheck) {
        esp_timer_create_args_t t = { .callback = on_recheck, .name = "pl_uplink" };
        esp_err_t err = esp_timer_create(&t, &s_recheck);
        if (err != ESP_OK) return err;
    }
    /* Priority order: Ethernet (on boards that have it), then WiFi. */
    pl_uplink_t *eth = pl_uplink_eth_get();
    if (eth) s_uplinks[s_count++] = eth;
    s_uplinks[s_count++] = pl_uplink_wifi_get();
    for (int i = 0; i < s_count; i++) s_uplinks[i]->set_event_cb(s_uplinks[i], on_uplink_event, NULL);
    /* Started lowest priority first: lwIP tries interfaces newest first for
     * a subnet two of them are on, so the preferred one must be created last. */
    esp_err_t first_err = ESP_OK;
    for (int i = s_count - 1; i >= 0; i--) {
        pl_uplink_t *u = s_uplinks[i];
        esp_err_t err = u->start(u, s);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Uplink %s failed to start: %s", u->name, esp_err_to_name(err));
            if (first_err == ESP_OK) first_err = err;
        }
    }
    return first_err;
}

pl_uplink_t *pl_uplink_active(void) {
    return s_active;
}

bool pl_uplink_get_info(pl_uplink_info_t *out) {
    memset(out, 0, sizeof(*out));
    pl_uplink_t *u = s_active;
    for (int i = s_count - 1; !u && i >= 0; i--) u = s_uplinks[i];   /* none up: WiFi */
    if (!u) return false;
    u->get_info(u, out);
    out->active = u == s_active;
    return true;
}

int pl_uplink_get_all(pl_uplink_info_t *out, int max) {
    int n = 0;
    for (int i = 0; i < s_count && n < max; i++, n++) {
        s_uplinks[i]->get_info(s_uplinks[i], &out[n]);
        out[n].active = s_uplinks[i] == s_active;
    }
    return n;
}

bool pl_uplink_owns_ipv4(uint32_t ip) {
    for (int i = 0; ip && i < s_count; i++) {
        if (s_uplinks[i]->is_up(s_uplinks[i]) && uplink_ip(s_uplinks[i]) == ip) return true;
    }
    return false;
}
