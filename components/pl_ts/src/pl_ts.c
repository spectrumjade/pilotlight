#include "pl_ts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/opt.h"
#include "nvs.h"
#include "pl_routes.h"
#include "pl_settings.h"
#include "pl_text.h"
#include "pl_uplink.h"

/* Otherwise esp_netif takes the WireGuard device for an esp_netif_t and, from
 * ESP-IDF 6.1, crashes on most devices (sdkconfig.defaults). */
_Static_assert(LWIP_ESP_NETIF_DATA, "CONFIG_ESP_NETIF_BRIDGE_EN or CONFIG_LWIP_PPP_SUPPORT is needed");

static const char *TAG = "pl_ts";

#define TASK_STACK          6144
#define POLL_MS             1000
#define INIT_RETRY_MS       30000
#define STOP_ATTEMPTS       3
#define PEER_CACHE_NS       "ml_peers"   /* MicroLink's peer cache (src/ml_peer_nvs.c) */

typedef enum {
    CMD_UPLINK_UP,
    CMD_UPLINK_DOWN,
    CMD_UPLINK_ADDR,
    CMD_APPLY,          /* Tailscale settings changed: reinit */
    CMD_APPLY_CTRL,     /* ... and the control server changed: also drop the peer cache */
    CMD_RESTART,        /* same settings, fresh instance */
} cmd_t;

static QueueHandle_t s_cmds;
static SemaphoreHandle_t s_mux;          /* guards s_ml and s_status */
static microlink_t *s_ml;
static bool s_exit_node;                 /* s_ml was started as an exit node */
static pl_ts_status_t s_status;
static int64_t s_connected_at_us;

/* Everything microlink_config_t points at. MicroLink keeps the auth key and
 * device name pointers for the life of the instance; the rest is read in
 * microlink_init(). Only the pl_ts task touches this. */
static struct {
    char auth_key[PL_AUTH_KEY_MAX + 1];
    char device_name[PL_HOSTNAME_MAX + 1];
    char ctrl_host[PL_CTRL_HOST_MAX + 1];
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
 * MicroLink lifecycle (pl_ts task only)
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
    cfg->derp_region = s->tailscale.derp_region;   /* 0 = build default */

    bool custom = s->tailscale.ctrl_host[0] != '\0';
    if (custom) {
        strlcpy(s_cfgstr.ctrl_host, s->tailscale.ctrl_host, sizeof(s_cfgstr.ctrl_host));
        if (!pl_text_hex_decode(s->tailscale.ctrl_noise_key, s_cfgstr.noise_key, sizeof(s_cfgstr.noise_key))) {
            ESP_LOGE(TAG, "Control server Noise key unusable");
            return false;
        }
        cfg->ctrl_host = s_cfgstr.ctrl_host;
        cfg->ctrl_noise_pubkey = s_cfgstr.noise_key;
    }
    switch (s->tailscale.ctrl_transport) {
    case PL_CTRL_TRANSPORT_TLS:   cfg->ctrl_transport = ML_CTRL_TRANSPORT_TLS; break;
    case PL_CTRL_TRANSPORT_PLAIN: cfg->ctrl_transport = ML_CTRL_TRANSPORT_PLAIN; break;
    default:
        /* auto: Tailscale's own server takes ts2021 on port 80 (its clients
         * start there too). Self-hosted servers usually sit behind HTTPS. */
        cfg->ctrl_transport = custom ? ML_CTRL_TRANSPORT_TLS : ML_CTRL_TRANSPORT_DEFAULT;
        break;
    }

    int n = pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])s->routing.subnet_routes, s->routing.count,
                            s->routing.exit_node, s_cfgstr.routes, sizeof(s_cfgstr.routes));
    if (n < 0) {
        ESP_LOGE(TAG, "Routes rejected; advertising none");
        s_cfgstr.routes[0] = '\0';
    }
    cfg->advertise_routes = s_cfgstr.routes;   /* "" (not NULL): never the Kconfig fallback */
    cfg->exit_dns_port = n > 0 && s->routing.exit_node ? PL_TS_EXIT_DNS_PORT : 0;
    cfg->port_mapping = s->tailscale.port_mapping;
    return true;
}

/* Returns true if an instance is running afterwards. */
static bool ml_bring_up(void) {
    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) return false;
    pl_settings_get(s);
    microlink_config_t cfg;
    bool ok = build_config(s, &cfg);
    memset(s, 0, sizeof(*s));   /* holds secrets; cfg points only into s_cfgstr */
    free(s);
    if (!ok) {
        s_status.init_failures++;
        return false;
    }

    ESP_LOGI(TAG, "Starting MicroLink as \"%s\"%s%s%s%s%s", s_cfgstr.device_name,
             s_cfgstr.ctrl_host[0] ? " on " : "", s_cfgstr.ctrl_host,
             s_cfgstr.routes[0] ? ", advertising " : "", s_cfgstr.routes,
             s_cfgstr.auth_key[0] ? "" : " (no auth key: logs in with this device's key, or prints a login URL)");
    microlink_t *ml = microlink_init(&cfg);
    if (!ml) {
        ESP_LOGE(TAG, "microlink_init failed; retrying in %d s", INIT_RETRY_MS / 1000);
        s_status.init_failures++;
        return false;
    }
    esp_err_t err = microlink_start(ml);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "microlink_start failed (%s); retrying in %d s", esp_err_to_name(err), INIT_RETRY_MS / 1000);
        microlink_destroy(ml);
        s_status.init_failures++;
        return false;
    }
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_ml = ml;
    s_exit_node = cfg.exit_dns_port != 0;
    s_status.running = true;
    strlcpy(s_status.advertised_routes, s_cfgstr.routes, sizeof(s_status.advertised_routes));
    xSemaphoreGive(s_mux);
    return true;
}

static void ml_tear_down(void) {
    if (!s_ml) return;
    ESP_LOGI(TAG, "Stopping MicroLink");
    /* Unpublish first: status/peer readers take s_mux and then use s_ml. */
    xSemaphoreTake(s_mux, portMAX_DELAY);
    microlink_t *ml = s_ml;
    s_ml = NULL;
    s_status.running = false;
    s_status.state = ML_STATE_IDLE;
    s_status.vpn_ip = 0;
    s_status.has_ip6 = false;
    s_status.peer_count = 0;
    s_status.connected_for_s = 0;
    s_status.derp_region = 0;
    s_status.derp_connected = false;
    s_status.portmap_method = NULL;
    s_status.auth_url[0] = '\0';
    s_status.advertised_routes[0] = '\0';
    xSemaphoreGive(s_mux);

    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < STOP_ATTEMPTS && err != ESP_OK; i++) {
        err = microlink_stop(ml);
        if (err != ESP_OK) ESP_LOGW(TAG, "microlink_stop: %s (attempt %d)", esp_err_to_name(err), i + 1);
    }
    /* Frees it, or parks it until its last task exits (MicroLink's contract). */
    microlink_destroy(ml);
}

static void drop_peer_cache(void) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(PEER_CACHE_NS, NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return;
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) ESP_LOGI(TAG, "Control server changed: peer cache cleared");
    else ESP_LOGW(TAG, "Clearing the peer cache failed: %s", esp_err_to_name(err));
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
    uint8_t ip6[16];
    bool ip6_in_use = false;
    bool has_ip6 = microlink_get_vpn_ip6(s_ml, ip6, &ip6_in_use);
    uint16_t derp_region = 0;
    bool derp_connected = false;
    microlink_get_derp_status(s_ml, &derp_region, &derp_connected);
    uint32_t map_ip = 0;
    uint16_t map_port = 0;
    const char *map_method = microlink_get_port_mapping(s_ml, &map_ip, &map_port);
    char url[MICROLINK_AUTH_URL_MAX] = "";
    if (st == ML_STATE_NEEDS_LOGIN) microlink_get_auth_url(s_ml, url, sizeof(url));
    char dns[sizeof(s_status.dns_name)];
    microlink_get_self_dns_name(s_ml, dns, sizeof(dns));

    xSemaphoreTake(s_mux, portMAX_DELAY);
    microlink_state_t prev = s_status.state;
    bool url_new = strcmp(url, s_status.auth_url) != 0;
    s_status.state = st;
    s_status.vpn_ip = ip;
    s_status.peer_count = peers;
    s_status.has_ip6 = has_ip6;
    s_status.ip6_in_use = ip6_in_use;
    if (has_ip6) memcpy(s_status.vpn_ip6, ip6, 16);
    s_status.derp_region = derp_region;
    s_status.derp_connected = derp_connected;
    s_status.portmap_method = map_method;
    s_status.portmap_ip = map_ip;
    s_status.portmap_port = map_port;
    strlcpy(s_status.auth_url, url, sizeof(s_status.auth_url));
    if (dns[0]) strlcpy(s_status.dns_name, dns, sizeof(s_status.dns_name));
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

/* For how long has what been missing? A restart of MicroLink doesn't start over. */
static void track_outages(bool uplink_up) {
    static int64_t uplink_ok_us, ts_ok_us;
    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool connected = s_status.running && s_status.state == ML_STATE_CONNECTED;
    if (uplink_up) uplink_ok_us = now;
    if (!uplink_up || connected) ts_ok_us = now;
    s_status.no_uplink_s = (uint32_t)((now - uplink_ok_us) / 1000000);
    s_status.no_tailscale_s = (uint32_t)((now - ts_ok_us) / 1000000);
    xSemaphoreGive(s_mux);
}

static void ts_task(void *arg) {
    (void)arg;
    bool uplink_up = false;
    int64_t next_init_us = 0;
    /* Deadlock backstop: one pass per POLL_MS at most (30 s watchdog). */
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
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
            case CMD_APPLY:
            case CMD_APPLY_CTRL:
            case CMD_RESTART:
                ESP_LOGI(TAG, "%s", cmd == CMD_RESTART ? "Restarting MicroLink" : "Tailscale settings changed: applying");
                ml_tear_down();
                if (cmd == CMD_APPLY_CTRL) drop_peer_cache();
                next_init_us = 0;           /* start again at once if the network is up */
                break;
            }
        }
        if (!s_ml && uplink_up && esp_timer_get_time() >= next_init_us) {
            if (!ml_bring_up()) next_init_us = esp_timer_get_time() + (int64_t)INIT_RETRY_MS * 1000;
        }
        poll_state();
        track_outages(uplink_up);
    }
}

static void post_cmd(cmd_t cmd) {
    if (xQueueSend(s_cmds, &cmd, pdMS_TO_TICKS(100)) != pdTRUE) ESP_LOGW(TAG, "Command queue full");
}

static void on_uplink(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    (void)data;
    post_cmd(id == PL_UPLINK_EVT_UP ? CMD_UPLINK_UP : id == PL_UPLINK_EVT_DOWN ? CMD_UPLINK_DOWN : CMD_UPLINK_ADDR);
}

static void on_settings(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    const pl_settings_changed_t *ev = data;
    if (id != PL_SETTINGS_EVT_CHANGED || !ev || !(ev->changes & PL_CHANGE_TS)) return;
    post_cmd((ev->changes & PL_CHANGE_TS_CTRL) ? CMD_APPLY_CTRL : CMD_APPLY);
}

/* ============================================================================
 * Public API
 * ========================================================================== */

esp_err_t pl_ts_start(void) {
    s_mux = xSemaphoreCreateMutex();
    s_cmds = xQueueCreate(8, sizeof(cmd_t));
    if (!s_mux || !s_cmds) return ESP_ERR_NO_MEM;
    esp_err_t err = esp_event_handler_register(PL_UPLINK_EVENT, ESP_EVENT_ANY_ID, on_uplink, NULL);
    if (err == ESP_OK) err = esp_event_handler_register(PL_SETTINGS_EVENT, PL_SETTINGS_EVT_CHANGED, on_settings, NULL);
    if (err != ESP_OK) return err;
    if (xTaskCreate(ts_task, "pl_ts", TASK_STACK, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void pl_ts_restart(void) {
    if (s_cmds) post_cmd(CMD_RESTART);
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

int pl_ts_get_derp_regions(microlink_derp_region_info_t *out, int max) {
    if (!s_mux) return 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    int n = s_ml ? microlink_get_derp_regions(s_ml, out, max) : 0;
    xSemaphoreGive(s_mux);
    return n;
}

bool pl_ts_get_dns_name(char *buf, size_t len) {
    if (!buf || len == 0) return false;
    buf[0] = '\0';
    if (!s_mux) return false;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    strlcpy(buf, s_status.dns_name, len);
    xSemaphoreGive(s_mux);
    return buf[0] != '\0';
}

uint32_t pl_ts_exit_node_ip(void) {
    if (!s_mux) return 0;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    uint32_t ip = s_ml && s_exit_node ? s_status.vpn_ip : 0;
    xSemaphoreGive(s_mux);
    return ip;
}

bool pl_ts_exit_dns_allowed(uint32_t peer_ip) {
    if (!s_mux) return false;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool ok = s_ml && microlink_exit_dns_allowed(s_ml, peer_ip);
    xSemaphoreGive(s_mux);
    return ok;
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
