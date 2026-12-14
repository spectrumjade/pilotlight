#include "pl_ts.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "pl_routes.h"
#include "pl_settings.h"
#include "pl_text.h"
#include "pl_uplink.h"

static const char *TAG = "pl_ts";

#define TASK_STACK         6144
#define POLL_MS            1000
#define INIT_RETRY_MS      30000

typedef enum { CMD_UPLINK_UP, CMD_UPLINK_DOWN, CMD_UPLINK_ADDR } cmd_t;

static QueueHandle_t s_cmds;
static SemaphoreHandle_t s_mux;          /* guards s_ml and s_status */
static microlink_t *s_ml;
static pl_ts_status_t s_status;
static int64_t s_connected_at_us;

/* Strings MicroLink keeps pointers to: valid while s_ml exists. */
static struct {
    char auth_key[PL_AUTH_KEY_MAX + 1];
    char device_name[PL_HOSTNAME_MAX + 1];
    uint8_t noise_key[32];
    char routes[PL_ROUTES_ML_STR_MAX];
} s_cfgstr;

const char *pl_ts_state_name(microlink_state_t st) {
    switch (st) {
    case ML_STATE_IDLE:         return "idle";
    case ML_STATE_WIFI_WAIT:    return "waiting for network";
    case ML_STATE_CONNECTING:   return "connecting";
    case ML_STATE_REGISTERING:  return "registering";
    case ML_STATE_CONNECTED:    return "connected";
    case ML_STATE_RECONNECTING: return "reconnecting";
    case ML_STATE_ERROR:        return "error";
    case ML_STATE_AUTH_FAILED:  return "auth failed";
    case ML_STATE_NEEDS_LOGIN:  return "needs login";
    default:                    return "unknown";
    }
}

/* ============================================================================
 * MicroLink lifecycle (manager task only)
 * ========================================================================== */

static bool build_config(const pl_settings_t *s, microlink_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    memset(&s_cfgstr, 0, sizeof(s_cfgstr));
    strlcpy(s_cfgstr.auth_key, s->tailscale.auth_key, sizeof(s_cfgstr.auth_key));
    strlcpy(s_cfgstr.device_name, s->device.hostname, sizeof(s_cfgstr.device_name));

    cfg->auth_key = s_cfgstr.auth_key;      /* "" = interactive login */
    cfg->device_name = s_cfgstr.device_name;
    cfg->enable_derp = true;
    cfg->enable_stun = true;
    cfg->enable_disco = true;
    cfg->max_peers = s->tailscale.max_peers;
    if (s->tailscale.priority_peer[0]) cfg->priority_peer_ip = microlink_parse_ip(s->tailscale.priority_peer);
    cfg->streaming_map_fetch = s->tailscale.streaming_map_fetch;

    if (s->tailscale.ctrl_host[0]) {
        cfg->ctrl_host = s->tailscale.ctrl_host;   /* copied by microlink_init() */
        if (!pl_text_hex_decode(s->tailscale.ctrl_noise_key, s_cfgstr.noise_key, sizeof(s_cfgstr.noise_key))) {
            ESP_LOGE(TAG, "Control server Noise key unusable");
            return false;
        }
        cfg->ctrl_noise_pubkey = s_cfgstr.noise_key;
    }
    if (s->tailscale.ctrl_transport != PL_CTRL_TRANSPORT_AUTO) {
        ESP_LOGW(TAG, "ctrl_transport \"%s\" is not supported by this firmware yet; using the build default",
                 pl_ctrl_transport_name(s->tailscale.ctrl_transport));
    }
    if (s->tailscale.derp_region != 0) {
        ESP_LOGW(TAG, "derp_region %u is not supported by this firmware yet; using the build default",
                 s->tailscale.derp_region);
    }

    int n = pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])s->routing.subnet_routes, s->routing.count,
                            s->routing.exit_node, s_cfgstr.routes, sizeof(s_cfgstr.routes));
    if (n < 0) {
        ESP_LOGE(TAG, "Routes rejected; advertising none");
        s_cfgstr.routes[0] = '\0';
    }
    cfg->advertise_routes = s_cfgstr.routes;   /* "" (not NULL): never the Kconfig fallback */
    return true;
}

static void ml_bring_up(void) {
    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) return;
    pl_settings_get(s);
    microlink_config_t cfg;
    bool ok = build_config(s, &cfg);
    memset(s, 0, sizeof(*s));
    free(s);
    if (!ok) {
        s_status.init_failures++;
        return;
    }

    ESP_LOGI(TAG, "Starting MicroLink as \"%s\"%s%s%s", s_cfgstr.device_name,
             s_cfgstr.routes[0] ? ", advertising " : "", s_cfgstr.routes,
             s_cfgstr.auth_key[0] ? "" : " (no auth key: interactive login)");
    microlink_t *ml = microlink_init(&cfg);
    if (!ml) {
        ESP_LOGE(TAG, "microlink_init failed; retrying in %d s", INIT_RETRY_MS / 1000);
        s_status.init_failures++;
        return;
    }
    esp_err_t err = microlink_start(ml);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "microlink_start failed (%s); retrying in %d s", esp_err_to_name(err), INIT_RETRY_MS / 1000);
        microlink_destroy(ml);
        s_status.init_failures++;
        return;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_ml = ml;
    s_status.running = true;
    strlcpy(s_status.advertised_routes, s_cfgstr.routes, sizeof(s_status.advertised_routes));
    xSemaphoreGive(s_mux);
}

static void ml_rebind(void) {
    if (!s_ml) return;
    ESP_LOGI(TAG, "Network changed: rebinding MicroLink");
    esp_err_t err = microlink_rebind(s_ml);
    if (err != ESP_OK) ESP_LOGW(TAG, "microlink_rebind: %s", esp_err_to_name(err));
}

/* 1 Hz: refresh the status snapshot and log state changes. */
static void poll_state(void) {
    if (!s_ml) return;
    microlink_state_t st = microlink_get_state(s_ml);
    uint32_t ip = microlink_get_vpn_ip(s_ml);
    int peers = microlink_get_peer_count(s_ml);
    char url[MICROLINK_AUTH_URL_MAX] = "";
    if (st == ML_STATE_NEEDS_LOGIN) microlink_get_auth_url(s_ml, url, sizeof(url));

    xSemaphoreTake(s_mux, portMAX_DELAY);
    microlink_state_t prev = s_status.state;
    bool url_new = strcmp(url, s_status.auth_url) != 0;
    s_status.state = st;
    s_status.vpn_ip = ip;
    s_status.peer_count = peers;
    strlcpy(s_status.auth_url, url, sizeof(s_status.auth_url));
    if (st == ML_STATE_CONNECTED && prev != ML_STATE_CONNECTED) s_connected_at_us = esp_timer_get_time();
    s_status.connected_for_s = st == ML_STATE_CONNECTED
                                   ? (uint32_t)((esp_timer_get_time() - s_connected_at_us) / 1000000) : 0;
    xSemaphoreGive(s_mux);

    if (st != prev) {
        char buf[16];
        if (st == ML_STATE_CONNECTED) {
            ESP_LOGI(TAG, "Tailscale %s: %s, %d peer%s", pl_ts_state_name(st), pl_text_ipv4_format(ip, buf),
                     peers, peers == 1 ? "" : "s");
        } else if (st == ML_STATE_AUTH_FAILED) {
            ESP_LOGE(TAG, "Tailscale %s: the auth key was rejected (expired, revoked or used up?)",
                     pl_ts_state_name(st));
        } else {
            ESP_LOGI(TAG, "Tailscale %s", pl_ts_state_name(st));
        }
    }
    if (st == ML_STATE_NEEDS_LOGIN && url[0] && url_new) {
        /* Serial console only: whoever opens it can add this device to their tailnet. */
        ESP_LOGW(TAG, "Log in to add this device to your tailnet: %s", url);
    }
}

static void ts_task(void *arg) {
    (void)arg;
    bool uplink_up = false;
    int64_t next_init_us = 0;
    for (;;) {
        cmd_t cmd;
        if (xQueueReceive(s_cmds, &cmd, pdMS_TO_TICKS(POLL_MS)) == pdTRUE) {
            switch (cmd) {
            case CMD_UPLINK_UP:
                uplink_up = true;
                if (s_ml) ml_rebind();      /* after a DOWN the network may be another one */
                break;
            case CMD_UPLINK_ADDR:
                uplink_up = true;
                ml_rebind();
                break;
            case CMD_UPLINK_DOWN:
                uplink_up = false;          /* MicroLink retries by itself */
                break;
            }
        }
        if (!s_ml && uplink_up && esp_timer_get_time() >= next_init_us) {
            ml_bring_up();
            if (!s_ml) next_init_us = esp_timer_get_time() + (int64_t)INIT_RETRY_MS * 1000;
        }
        poll_state();
    }
}

static void on_uplink(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    (void)data;
    cmd_t cmd = id == PL_UPLINK_EVT_UP ? CMD_UPLINK_UP
              : id == PL_UPLINK_EVT_DOWN ? CMD_UPLINK_DOWN : CMD_UPLINK_ADDR;
    if (xQueueSend(s_cmds, &cmd, 0) != pdTRUE) ESP_LOGW(TAG, "Command queue full");
}

/* ============================================================================
 * Public API
 * ========================================================================== */

esp_err_t pl_ts_start(void) {
    s_mux = xSemaphoreCreateMutex();
    s_cmds = xQueueCreate(8, sizeof(cmd_t));
    if (!s_mux || !s_cmds) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_event_handler_register(PL_UPLINK_EVENT, ESP_EVENT_ANY_ID, on_uplink, NULL);
    if (err != ESP_OK) return err;
    if (xTaskCreate(ts_task, "pl_ts", TASK_STACK, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void pl_ts_get_status(pl_ts_status_t *out) {
    if (!s_mux) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_mux);
}

int pl_ts_get_peers(microlink_peer_info_t *out, int max) {
    if (!s_mux) return 0;
    int n = 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (s_ml) {
        int count = microlink_get_peer_count(s_ml);
        for (int i = 0; i < count && n < max; i++) {
            if (microlink_get_peer_info(s_ml, i, &out[n]) == ESP_OK) n++;
        }
    }
    xSemaphoreGive(s_mux);
    return n;
}
