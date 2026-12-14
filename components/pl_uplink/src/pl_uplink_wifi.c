/*
 * WiFi station uplink.
 *
 * Up to PL_WIFI_MAX_NETWORKS networks, tried in list order (priority). Visible
 * networks are found with a scan; hidden ones are always tried (the driver
 * probes for them by SSID). An attempt gets CONNECT_TIMEOUT_MS to associate and
 * obtain an address. After every network has failed, the next round waits with
 * exponential backoff (2 s .. 60 s, +/-20 % jitter). Once connected the device
 * stays on that network; when it drops, a new round starts at once, unless the
 * connection lasted less than STABLE_MS (a flapping network then backs off).
 *
 * Credentials live only in Pilot Light's settings: the WiFi driver is told to
 * keep its configuration in RAM, never in its own NVS namespace.
 */
#include <string.h>
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "dhcpserver/dhcpserver.h"
#include "pl_backoff.h"
#include "pl_fwd_guard.h"
#include "pl_uplink.h"

static const char *TAG = "pl_wifi";

#define CONNECT_TIMEOUT_MS  30000      /* associate + DHCP */
#define STABLE_MS           60000      /* a connection this long resets the backoff */
#define MAX_SCAN_RECORDS    32
#define TASK_STACK          6144

#define BIT_CONNECTED       BIT0       /* associated (L2) */
#define BIT_GOT_IP          BIT1
#define BIT_DISCONNECTED    BIT2
#define BIT_RECONFIG        BIT3       /* network list changed */

typedef struct {
    pl_uplink_t base;
    esp_netif_t *netif;
    EventGroupHandle_t ev;
    SemaphoreHandle_t mux;              /* guards nets/count/hostname */
    SemaphoreHandle_t scan_mux;         /* one scan at a time (task or API) */
    pl_wifi_network_t nets[PL_WIFI_MAX_NETWORKS];
    uint8_t count;
    volatile bool got_ip;
    volatile uint32_t ip;               /* host byte order */
    volatile int current;               /* index being used, -1 if none */
    volatile uint8_t last_reason;
    pl_uplink_cb_t cb;
    void *cb_arg;
    bool started;
} wifi_t;

static wifi_t s_wifi;
static esp_netif_t *s_ap;
static volatile bool s_ap_on;

static void notify(pl_uplink_cb_evt_t evt) {
    if (s_wifi.cb) s_wifi.cb(&s_wifi.base, evt, s_wifi.cb_arg);
}

static const char *reason_hint(uint8_t reason) {
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return " (wrong password?)";
    case WIFI_REASON_NO_AP_FOUND:
        return " (network not found)";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return " (security mode not supported: WPA2 or WPA3 needed)";
    default:
        return "";
    }
}

/* ============================================================================
 * Driver events (default event loop task: keep short, never block)
 * ========================================================================== */

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(s_wifi.ev, BIT_CONNECTED);
        /* IPv6: link-local first, then SLAAC fills in global addresses */
        esp_netif_create_ip6_linklocal(s_wifi.netif);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        s_wifi.last_reason = d ? d->reason : 0;
        bool was_up = s_wifi.got_ip;
        s_wifi.got_ip = false;
        s_wifi.ip = 0;
        xEventGroupClearBits(s_wifi.ev, BIT_CONNECTED | BIT_GOT_IP);
        xEventGroupSetBits(s_wifi.ev, BIT_DISCONNECTED);
        if (was_up) notify(PL_UPLINK_CB_DOWN);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *g = data;
        bool was_up = s_wifi.got_ip;
        s_wifi.ip = ntohl(g->ip_info.ip.addr);
        s_wifi.got_ip = true;
        xEventGroupSetBits(s_wifi.ev, BIT_GOT_IP);
        notify(was_up ? PL_UPLINK_CB_ADDR : PL_UPLINK_CB_UP);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        bool was_up = s_wifi.got_ip;
        s_wifi.got_ip = false;
        s_wifi.ip = 0;
        xEventGroupClearBits(s_wifi.ev, BIT_GOT_IP);
        if (was_up) notify(PL_UPLINK_CB_DOWN);
    } else if (base == IP_EVENT && id == IP_EVENT_GOT_IP6) {
        const ip_event_got_ip6_t *g = data;
        if (g->esp_netif == s_wifi.netif) {
            ESP_LOGI(TAG, "IPv6 address " IPV6STR, IPV62STR(g->ip6_info.ip));
        }
    }
}

/* ============================================================================
 * Connection task
 * ========================================================================== */

/* Which configured networks a scan can see (hidden ones always count). */
static void scan_visible(const pl_wifi_network_t *nets, int count, bool *visible) {
    for (int i = 0; i < count; i++) visible[i] = nets[i].hidden;
    wifi_scan_config_t cfg = { .show_hidden = false };
    xSemaphoreTake(s_wifi.scan_mux, portMAX_DELAY);
    if (esp_wifi_scan_start(&cfg, true) != ESP_OK) {
        xSemaphoreGive(s_wifi.scan_mux);
        ESP_LOGW(TAG, "Scan failed; trying every network");
        for (int i = 0; i < count; i++) visible[i] = true;
        return;
    }
    uint16_t n = MAX_SCAN_RECORDS;
    wifi_ap_record_t *recs = calloc(n, sizeof(*recs));
    if (!recs || esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) {
        for (int i = 0; i < count; i++) visible[i] = true;
        n = 0;
    }
    for (int r = 0; r < n; r++) {
        for (int i = 0; i < count; i++) {
            if (strncmp((const char *)recs[r].ssid, nets[i].ssid, sizeof(recs[r].ssid)) == 0) visible[i] = true;
        }
    }
    free(recs);
    esp_wifi_clear_ap_list();
    xSemaphoreGive(s_wifi.scan_mux);
}

static const char *auth_name(wifi_auth_mode_t m) {
    switch (m) {
    case WIFI_AUTH_OPEN:            return "open";
    case WIFI_AUTH_WEP:             return "wep";
    case WIFI_AUTH_WPA_PSK:         return "wpa";
    case WIFI_AUTH_WPA2_PSK:        return "wpa2";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "wpa/wpa2";
    case WIFI_AUTH_WPA3_PSK:        return "wpa3";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "wpa2/wpa3";
    case WIFI_AUTH_OWE:             return "owe";
    case WIFI_AUTH_WPA2_ENTERPRISE:
    case WIFI_AUTH_WPA3_ENTERPRISE:
    case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
    case WIFI_AUTH_WPA3_ENT_192:    return "enterprise";
    default:                        return "other";
    }
}

int pl_uplink_wifi_scan(pl_wifi_scan_entry_t *out, int max) {
    if (!s_wifi.started || max <= 0) return -1;
    /* mid-connect the driver refuses to scan; the task's own scan waits for us */
    if (xSemaphoreTake(s_wifi.scan_mux, pdMS_TO_TICKS(5000)) != pdTRUE) return -1;
    wifi_scan_config_t cfg = { .show_hidden = false };
    esp_err_t err = esp_wifi_scan_start(&cfg, true);
    uint16_t n = MAX_SCAN_RECORDS;
    wifi_ap_record_t *recs = err == ESP_OK ? calloc(n, sizeof(*recs)) : NULL;
    int count = -1;
    if (recs && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
        count = 0;
        for (int r = 0; r < n && count < max; r++) {
            if (!recs[r].ssid[0]) continue;
            int dup = -1;          /* one entry per SSID: the strongest AP */
            for (int k = 0; k < count; k++) {
                if (strncmp(out[k].ssid, (const char *)recs[r].ssid, sizeof(out[k].ssid)) == 0) dup = k;
            }
            if (dup >= 0) {
                if (recs[r].rssi > out[dup].rssi) {
                    out[dup].rssi = recs[r].rssi;
                    out[dup].channel = recs[r].primary;
                }
                continue;
            }
            pl_wifi_scan_entry_t *e = &out[count++];
            memset(e, 0, sizeof(*e));
            memcpy(e->ssid, recs[r].ssid, strnlen((const char *)recs[r].ssid, sizeof(recs[r].ssid)));
            e->rssi = recs[r].rssi;
            e->channel = recs[r].primary;
            e->auth = auth_name(recs[r].authmode);
        }
    } else if (err != ESP_OK) {
        ESP_LOGW(TAG, "Scan: %s", esp_err_to_name(err));
    }
    free(recs);
    if (err == ESP_OK) esp_wifi_clear_ap_list();
    xSemaphoreGive(s_wifi.scan_mux);
    return count;
}

/* One attempt. True once the network gave us an IPv4 address. */
/* xEventGroupWaitBits in 5 s slices, feeding the task watchdog in between:
 * the WiFi task waits indefinitely while connected and up to a minute
 * between rounds, longer than the watchdog's 30 s. Only for the WiFi task
 * (it is subscribed). */
static EventBits_t wait_bits(EventBits_t bits, TickType_t timeout) {
    const TickType_t slice = pdMS_TO_TICKS(5000);
    TickType_t start = xTaskGetTickCount();
    for (;;) {
        esp_task_wdt_reset();
        TickType_t waited = xTaskGetTickCount() - start;
        TickType_t left = timeout == portMAX_DELAY ? slice : (waited >= timeout ? 0 : timeout - waited);
        EventBits_t got = xEventGroupWaitBits(s_wifi.ev, bits, pdFALSE, pdFALSE, left < slice ? left : slice);
        if ((got & bits) || (timeout != portMAX_DELAY && xTaskGetTickCount() - start >= timeout)) return got;
    }
}

static bool connect_one(int idx, const pl_wifi_network_t *net) {
    wifi_config_t wc = { 0 };
    memcpy(wc.sta.ssid, net->ssid, strnlen(net->ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, net->password, strnlen(net->password, sizeof(wc.sta.password)));
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;      /* also finds hidden SSIDs */
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;  /* best AP of a mesh/ESS */
    wc.sta.threshold.authmode = net->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    ESP_LOGI(TAG, "Connecting to \"%s\"%s", net->ssid, net->hidden ? " (hidden)" : "");
    s_wifi.current = idx;
    xEventGroupClearBits(s_wifi.ev, BIT_CONNECTED | BIT_GOT_IP | BIT_DISCONNECTED);
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Connect failed to start: %s", esp_err_to_name(err));
        s_wifi.current = -1;
        return false;
    }
    EventBits_t bits = wait_bits(BIT_GOT_IP | BIT_DISCONNECTED | BIT_RECONFIG, pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
    if ((bits & BIT_GOT_IP) && !(bits & BIT_DISCONNECTED)) {
        ESP_LOGI(TAG, "Connected to \"%s\"", net->ssid);
        return true;
    }
    if (bits & BIT_DISCONNECTED) {
        ESP_LOGW(TAG, "\"%s\": disconnected, reason %u%s", net->ssid, s_wifi.last_reason,
                 reason_hint(s_wifi.last_reason));
    } else if (!(bits & BIT_RECONFIG)) {
        ESP_LOGW(TAG, "\"%s\": no connection within %d s", net->ssid, CONNECT_TIMEOUT_MS / 1000);
    }
    esp_wifi_disconnect();
    wait_bits(BIT_DISCONNECTED, pdMS_TO_TICKS(2000));
    s_wifi.current = -1;
    return false;
}

static void wifi_task(void *arg) {
    (void)arg;
    pl_backoff_t bo;
    pl_backoff_init(&bo, 2000, 60000, 20);
    pl_wifi_network_t *nets = calloc(PL_WIFI_MAX_NETWORKS, sizeof(*nets));
    bool visible[PL_WIFI_MAX_NETWORKS];
    if (!nets) {
        ESP_LOGE(TAG, "Out of memory");
        vTaskDelete(NULL);
        return;
    }

    /* Deadlock backstop (30 s watchdog): every wait below is sliced. */
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        xSemaphoreTake(s_wifi.mux, portMAX_DELAY);
        int count = s_wifi.count;
        memcpy(nets, s_wifi.nets, sizeof(s_wifi.nets));
        xEventGroupClearBits(s_wifi.ev, BIT_RECONFIG);
        xSemaphoreGive(s_wifi.mux);

        if (count == 0) {
            ESP_LOGW(TAG, "No WiFi networks configured");
            wait_bits(BIT_RECONFIG, portMAX_DELAY);
            continue;
        }

        scan_visible(nets, count, visible);
        bool any = false, stable = false;
        for (int i = 0; i < count; i++) {
            if (!visible[i]) continue;
            if (xEventGroupGetBits(s_wifi.ev) & BIT_RECONFIG) break;
            if (!connect_one(i, &nets[i])) continue;
            any = true;
            int64_t t0 = esp_timer_get_time();
            EventBits_t bits = wait_bits(BIT_DISCONNECTED | BIT_RECONFIG, portMAX_DELAY);
            stable = (esp_timer_get_time() - t0) / 1000 >= STABLE_MS;
            if (bits & BIT_RECONFIG) {
                ESP_LOGI(TAG, "Network list changed; reconnecting");
                esp_wifi_disconnect();
                wait_bits(BIT_DISCONNECTED, pdMS_TO_TICKS(2000));
                stable = true;
            } else {
                ESP_LOGW(TAG, "Lost \"%s\" (reason %u%s)", nets[i].ssid, s_wifi.last_reason,
                         reason_hint(s_wifi.last_reason));
            }
            s_wifi.current = -1;
            break;
        }
        if (stable) {
            pl_backoff_reset(&bo);
            continue;   /* straight into a new round */
        }
        if (xEventGroupGetBits(s_wifi.ev) & BIT_RECONFIG) continue;
        uint32_t wait = pl_backoff_next(&bo, esp_random());
        ESP_LOGW(TAG, "%s; next round in %lu s", any ? "Connection was unstable" : "No configured network reachable",
                 (unsigned long)(wait / 1000));
        wait_bits(BIT_RECONFIG, pdMS_TO_TICKS(wait));
    }
}

/* ============================================================================
 * Uplink interface
 * ========================================================================== */

static void copy_settings(const pl_settings_t *s) {
    xSemaphoreTake(s_wifi.mux, portMAX_DELAY);
    memset(s_wifi.nets, 0, sizeof(s_wifi.nets));
    s_wifi.count = s->wifi.count;
    memcpy(s_wifi.nets, s->wifi.networks, sizeof(s_wifi.nets));
    xSemaphoreGive(s_wifi.mux);
}

/* Country (channel plan) and TX power cap. Driver must be started. */
static void apply_radio(const pl_settings_t *s) {
    esp_err_t err = esp_wifi_set_country_code(s->wifi.country, true);
    if (err != ESP_OK) ESP_LOGW(TAG, "Country %s: %s", s->wifi.country, esp_err_to_name(err));
    /* 0 = driver default (the maximum the country allows) */
    int8_t q = s->wifi.tx_power_dbm ? (int8_t)(s->wifi.tx_power_dbm * 4) : 84;
    err = esp_wifi_set_max_tx_power(q);
    if (err != ESP_OK) ESP_LOGW(TAG, "TX power: %s", esp_err_to_name(err));
}

static esp_err_t wifi_start(pl_uplink_t *u, const pl_settings_t *s) {
    (void)u;
    if (s_wifi.started) return ESP_ERR_INVALID_STATE;
    s_wifi.current = -1;
    s_wifi.ev = xEventGroupCreate();
    s_wifi.mux = xSemaphoreCreateMutex();
    s_wifi.scan_mux = xSemaphoreCreateMutex();
    if (!s_wifi.ev || !s_wifi.mux || !s_wifi.scan_mux) return ESP_ERR_NO_MEM;
    copy_settings(s);

    /* Default ifkey "WIFI_STA_DEF": MicroLink finds the LAN by it. */
    s_wifi.netif = esp_netif_create_default_wifi_sta();
    if (!s_wifi.netif) return ESP_FAIL;
    esp_netif_set_hostname(s_wifi.netif, s->device.hostname);   /* DHCP option 12 */
    esp_err_t gerr = pl_fwd_guard_watch(s_wifi.netif);
    if (gerr != ESP_OK) ESP_LOGE(TAG, "Forwarding guard: %s", esp_err_to_name(gerr));

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    /* Never read or write the driver's own NVS copy (which may hold another
     * firmware's credentials); esp_wifi_set_storage() below covers writes too. */
    cfg.nvs_enable = 0;
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_GOT_IP6, on_event, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* Always powered: no modem sleep, which adds up to a DTIM of latency. */
    esp_wifi_set_ps(WIFI_PS_NONE);
    apply_radio(s);

    if (xTaskCreate(wifi_task, "pl_wifi", TASK_STACK, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    s_wifi.started = true;
    return ESP_OK;
}

static esp_err_t wifi_stop(pl_uplink_t *u) {
    (void)u;
    if (!s_wifi.started) return ESP_OK;
    xSemaphoreTake(s_wifi.mux, portMAX_DELAY);
    s_wifi.count = 0;
    xSemaphoreGive(s_wifi.mux);
    xEventGroupSetBits(s_wifi.ev, BIT_RECONFIG);
    return esp_wifi_disconnect();
}

static bool wifi_is_up(const pl_uplink_t *u) {
    (void)u;
    return s_wifi.got_ip;
}

static esp_netif_t *wifi_get_netif(const pl_uplink_t *u) {
    (void)u;
    return s_wifi.netif;
}

static void wifi_get_info(const pl_uplink_t *u, pl_uplink_info_t *out) {
    (void)u;
    memset(out, 0, sizeof(*out));
    out->name = "wifi";
    out->up = s_wifi.got_ip;
    wifi_ap_record_t ap;
    if (s_wifi.got_ip && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        strlcpy(out->ssid, (const char *)ap.ssid, sizeof(out->ssid));
        memcpy(out->bssid, ap.bssid, 6);
        out->rssi = ap.rssi;
        out->channel = ap.primary;
    }
    esp_netif_ip_info_t ip;
    if (s_wifi.netif && esp_netif_get_ip_info(s_wifi.netif, &ip) == ESP_OK) {
        out->ipv4 = ntohl(ip.ip.addr);
        out->netmask = ntohl(ip.netmask.addr);
        out->gateway = ntohl(ip.gw.addr);
    }
    if (s_wifi.netif) {
        esp_ip6_addr_t addrs[LWIP_IPV6_NUM_ADDRESSES];
        int n = esp_netif_get_all_ip6(s_wifi.netif, addrs);
        for (int i = 0; i < n && out->ipv6_count < PL_UPLINK_MAX_IP6; i++) {
            out->ipv6[out->ipv6_count++] = addrs[i];
        }
    }
}

static void wifi_set_event_cb(pl_uplink_t *u, pl_uplink_cb_t cb, void *arg) {
    (void)u;
    s_wifi.cb = cb;
    s_wifi.cb_arg = arg;
}

/* Runtime settings change: new networks/radio settings, reconnect from the top. */
void pl_uplink_wifi_reconfigure(const pl_settings_t *s) {
    if (!s_wifi.started) return;
    copy_settings(s);
    apply_radio(s);
    ESP_LOGI(TAG, "WiFi settings changed: reconnecting");
    xEventGroupSetBits(s_wifi.ev, BIT_RECONFIG);
}

/* Hostname change: used from the next DHCP exchange on; no reconnect. */
void pl_uplink_wifi_set_hostname(const char *hostname) {
    if (s_wifi.netif) esp_netif_set_hostname(s_wifi.netif, hostname);
}

/* ============================================================================
 * Rescue access point
 * ========================================================================== */

static esp_err_t ap_netif_once(void) {
    if (s_ap) return ESP_OK;
    s_ap = esp_netif_create_default_wifi_ap();      /* 192.168.4.1/24, DHCP server */
    if (!s_ap) return ESP_FAIL;
    esp_err_t err = pl_fwd_guard_watch(s_ap);
    if (err != ESP_OK) ESP_LOGE(TAG, "Forwarding guard on the AP: %s", esp_err_to_name(err));
    /* offer ourselves as DNS server (the captive DNS answers everything) */
    esp_netif_dhcps_stop(s_ap);
    esp_netif_ip_info_t ip;
    esp_netif_get_ip_info(s_ap, &ip);
    esp_netif_dns_info_t dns = { .ip.type = ESP_IPADDR_TYPE_V4 };
    dns.ip.u_addr.ip4 = ip.ip;
    esp_netif_set_dns_info(s_ap, ESP_NETIF_DNS_MAIN, &dns);
    dhcps_offer_t offer = OFFER_DNS;
    esp_netif_dhcps_option(s_ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer));
    return esp_netif_dhcps_start(s_ap);
}

esp_err_t pl_uplink_wifi_ap_start(const char *ssid, const char *psk) {
    if (!s_wifi.started) return ESP_ERR_INVALID_STATE;
    size_t sl = strlen(ssid), pl = strlen(psk);
    if (sl < 1 || sl > 32 || pl < 8 || pl > 63) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ap_netif_once();
    if (err != ESP_OK) return err;
    wifi_config_t wc = { 0 };
    memcpy(wc.ap.ssid, ssid, sl);
    wc.ap.ssid_len = (uint8_t)sl;
    memcpy(wc.ap.password, psk, pl);
    wc.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wc.ap.max_connection = 4;
    wc.ap.pmf_cfg.capable = true;
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &wc);
    memset(&wc, 0, sizeof(wc));
    if (err != ESP_OK) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        return err;
    }
    s_ap_on = true;
    ESP_LOGI(TAG, "Access point \"%s\" on (http://192.168.4.1/)", ssid);
    return ESP_OK;
}

esp_err_t pl_uplink_wifi_ap_stop(void) {
    if (!s_ap_on) return ESP_OK;
    s_ap_on = false;
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    ESP_LOGI(TAG, "Access point off");
    return err;
}

bool pl_uplink_wifi_ap_on(void) {
    return s_ap_on;
}

int pl_uplink_wifi_ap_clients(void) {
    if (!s_ap_on) return 0;
    wifi_sta_list_t list;
    return esp_wifi_ap_get_sta_list(&list) == ESP_OK ? list.num : 0;
}

uint32_t pl_uplink_wifi_ap_ip(void) {
    if (!s_ap_on || !s_ap) return 0;
    esp_netif_ip_info_t ip;
    return esp_netif_get_ip_info(s_ap, &ip) == ESP_OK ? ntohl(ip.ip.addr) : 0;
}

pl_uplink_t *pl_uplink_wifi_get(void) {
    s_wifi.base = (pl_uplink_t){
        .name = "wifi",
        .start = wifi_start,
        .stop = wifi_stop,
        .is_up = wifi_is_up,
        .get_netif = wifi_get_netif,
        .get_info = wifi_get_info,
        .set_event_cb = wifi_set_event_cb,
        .priv = &s_wifi,
    };
    return &s_wifi.base;
}
