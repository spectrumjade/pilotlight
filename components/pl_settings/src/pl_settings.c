#include "pl_settings.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "pl_settings";

ESP_EVENT_DEFINE_BASE(PL_SETTINGS_EVENT);

#define NS        "pl_cfg"
#define KEY_CUR   "cur"
#define KEY_LKG   "lkg"

static const char *const s_keys[] = { "cur", "lkg", "prev", "revfrom" };
#define MAX_BLOB  (16 * 1024)

static pl_settings_t s_cur;
static pl_settings_t s_defaults;
static pl_settings_source_t s_source = PL_SETTINGS_SRC_DEFAULTS;
static bool s_nvs_ok;
static SemaphoreHandle_t s_mux;
static StaticSemaphore_t s_mux_buf;

static void lock(void)   { xSemaphoreTake(s_mux, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mux); }

static void log_errors(const char *what, const pl_errors_t *e) {
    for (int i = 0; i < e->count; i++) {
        ESP_LOGW(TAG, "%s: %s: %s", what, e->items[i].path[0] ? e->items[i].path : "(document)",
                 e->items[i].msg);
    }
    if (e->truncated) ESP_LOGW(TAG, "%s: (more errors)", what);
}

/* Read one stored settings document. *migrated is set if it was an older
 * version (the caller rewrites it). */
static esp_err_t read_key(const char *key, pl_settings_t *out, bool *migrated) {
    if (!s_nvs_ok) return ESP_ERR_INVALID_STATE;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_ERR_NOT_FOUND;   /* namespace never written */
    if (err != ESP_OK) return err;

    size_t len = 0;
    err = nvs_get_blob(h, key, NULL, &len);
    if (err == ESP_OK && (len == 0 || len > MAX_BLOB)) err = ESP_ERR_INVALID_SIZE;
    char *buf = NULL;
    if (err == ESP_OK) {
        buf = malloc(len);
        err = buf ? nvs_get_blob(h, key, buf, &len) : ESP_ERR_NO_MEM;
    }
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_ERR_NOT_FOUND;
    if (err != ESP_OK) {
        free(buf);
        return err;
    }

    cJSON *doc = cJSON_ParseWithLength(buf, len);
    memset(buf, 0, len);   /* contains secrets */
    free(buf);
    if (!doc) {
        ESP_LOGE(TAG, "\"%s\": not valid JSON", key);
        return ESP_ERR_INVALID_STATE;
    }
    pl_errors_t *e = malloc(sizeof(*e));   /* ~2.5 KB: not on the caller's stack */
    if (!e) {
        cJSON_Delete(doc);
        return ESP_ERR_NO_MEM;
    }
    pl_errors_clear(e);
    int ver = pl_settings_migrate(doc, e);
    bool ok = ver > 0 && pl_settings_from_json(doc, &s_defaults, false, out, e) &&
              pl_settings_validate(out, e);
    cJSON_Delete(doc);
    if (!ok) log_errors(key, e);
    free(e);
    if (!ok) return ESP_ERR_INVALID_STATE;
    if (migrated) *migrated = ver != PL_SETTINGS_VERSION;
    if (ver != PL_SETTINGS_VERSION) {
        ESP_LOGW(TAG, "\"%s\": migrated settings from version %d to %d", key, ver, PL_SETTINGS_VERSION);
    }
    return ESP_OK;
}

static esp_err_t write_key(const char *key, const pl_settings_t *s) {
    if (!s_nvs_ok) return ESP_ERR_INVALID_STATE;
    cJSON *doc = pl_settings_to_json(s, true);
    char *text = doc ? cJSON_PrintUnformatted(doc) : NULL;
    cJSON_Delete(doc);
    if (!text) return ESP_ERR_NO_MEM;

    size_t len = strlen(text);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, key, text, len);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    memset(text, 0, len);   /* contains secrets */
    cJSON_free(text);
    if (err != ESP_OK) ESP_LOGE(TAG, "Saving \"%s\" failed: %s", key, esp_err_to_name(err));
    return err;
}

static void make_defaults(void) {
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char host[PL_HOSTNAME_MAX + 1];
    snprintf(host, sizeof(host), "%.55s-%02x%02x%02x", CONFIG_PL_DEFAULT_HOSTNAME_PREFIX,
             mac[3], mac[4], mac[5]);
    pl_settings_defaults(&s_defaults, host);
    if (strcmp(s_defaults.device.hostname, host) != 0) {
        ESP_LOGW(TAG, "CONFIG_PL_DEFAULT_HOSTNAME_PREFIX gives an invalid hostname; using \"%s\"",
                 s_defaults.device.hostname);
    }
    s_defaults.tailscale.max_peers = CONFIG_PL_DEFAULT_MAX_PEERS;
#ifdef CONFIG_PL_DEFAULT_ETHERNET
    s_defaults.ethernet.enabled = true;
#else
    s_defaults.ethernet.enabled = false;
#endif
#ifdef CONFIG_PL_DEFAULT_WEB_LAN
    s_defaults.web.lan = true;
#else
    s_defaults.web.lan = false;
#endif
#ifdef CONFIG_PL_DEFAULT_WEB_TAILNET
    s_defaults.web.tailnet = true;
#else
    s_defaults.web.tailnet = false;
#endif
    if (!s_defaults.web.lan && !s_defaults.web.tailnet) {
        ESP_LOGW(TAG, "Kconfig turns off both web interfaces; enabling LAN access");
        s_defaults.web.lan = true;
    }
}

void pl_settings_init(bool nvs_ok) {
    s_mux = xSemaphoreCreateMutexStatic(&s_mux_buf);
    s_nvs_ok = nvs_ok;
    make_defaults();
    s_cur = s_defaults;
    s_source = PL_SETTINGS_SRC_DEFAULTS;

    if (!nvs_ok) {
        ESP_LOGE(TAG, "NVS unusable: running on defaults, settings can't be saved");
        return;
    }
    bool migrated = false;
    esp_err_t err = read_key(KEY_CUR, &s_cur, &migrated);
    if (err == ESP_OK) {
        s_source = PL_SETTINGS_SRC_STORED;
        if (migrated) write_key(KEY_CUR, &s_cur);
        ESP_LOGI(TAG, "Settings loaded (%u WiFi network%s)", s_cur.wifi.count,
                 s_cur.wifi.count == 1 ? "" : "s");
        return;
    }
    if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "No settings stored: unprovisioned device, using defaults");
        s_cur = s_defaults;
        return;
    }
    ESP_LOGE(TAG, "Stored settings unusable (%s); trying last-known-good", esp_err_to_name(err));
    if (read_key(KEY_LKG, &s_cur, NULL) == ESP_OK) {
        s_source = PL_SETTINGS_SRC_LKG;
        ESP_LOGW(TAG, "Running on last-known-good settings");
        return;
    }
    ESP_LOGE(TAG, "No usable last-known-good settings either: using defaults");
    s_cur = s_defaults;
}

void pl_settings_init_safe(bool nvs_ok) {
    s_mux = xSemaphoreCreateMutexStatic(&s_mux_buf);
    s_nvs_ok = nvs_ok;
    make_defaults();
    s_cur = s_defaults;
    s_source = PL_SETTINGS_SRC_SAFE;
    ESP_LOGW(TAG, "Safe mode: running on defaults; stored settings left untouched");
}

pl_settings_source_t pl_settings_source(void) {
    return s_source;
}

void pl_settings_get(pl_settings_t *out) {
    lock();
    *out = s_cur;
    unlock();
}

const pl_settings_t *pl_settings_defaults_get(void) {
    return &s_defaults;
}

static bool s_eth_present;

void pl_settings_set_eth_present(bool present) {
    s_eth_present = present;
}

bool pl_settings_provisioned_by(const pl_settings_t *s) {
    return pl_settings_has_uplink(s, s_eth_present);
}

bool pl_settings_is_provisioned(void) {
    lock();
    bool p = pl_settings_has_uplink(&s_cur, s_eth_present);
    unlock();
    return p;
}

bool pl_settings_has_wifi(void) {
    lock();
    bool p = s_cur.wifi.count > 0;
    unlock();
    return p;
}

static void post_changed(unsigned changes) {
    if (!changes) return;
    pl_settings_changed_t ev = { .changes = changes };
    esp_err_t err = esp_event_post(PL_SETTINGS_EVENT, PL_SETTINGS_EVT_CHANGED, &ev, sizeof(ev),
                                   pdMS_TO_TICKS(1000));
    if (err != ESP_OK) ESP_LOGE(TAG, "Couldn't announce the change (%s); it applies at reboot", esp_err_to_name(err));
}

esp_err_t pl_settings_patch(const cJSON *patch, pl_errors_t *errs, unsigned *changes) {
    unsigned bits = 0;
    if (changes) *changes = 0;
    pl_settings_t *next = malloc(sizeof(*next));
    if (!next) return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_OK;
    lock();
    if (!pl_settings_apply_patch(&s_cur, &s_defaults, patch, next, errs)) {
        err = ESP_ERR_INVALID_ARG;
    } else if ((bits = pl_settings_diff(&s_cur, next)) != 0) {
        err = write_key(KEY_CUR, next);
        if (err == ESP_OK) {
            s_cur = *next;
            s_source = PL_SETTINGS_SRC_STORED;
        } else {
            bits = 0;
        }
    }
    unlock();
    memset(next, 0, sizeof(*next));
    free(next);
    if (changes) *changes = bits;
    post_changed(bits);
    return err;
}

esp_err_t pl_settings_import_doc(const cJSON *doc, pl_errors_t *errs, unsigned *changes) {
    unsigned bits = 0;
    if (changes) *changes = 0;
    pl_settings_t *next = malloc(sizeof(*next));
    if (!next) return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_OK;
    lock();
    if (!pl_settings_import(&s_cur, &s_defaults, doc, next, errs)) {
        err = ESP_ERR_INVALID_ARG;
    } else if ((bits = pl_settings_diff(&s_cur, next)) != 0) {
        err = write_key(KEY_CUR, next);
        if (err == ESP_OK) {
            s_cur = *next;
            s_source = PL_SETTINGS_SRC_STORED;
        } else {
            bits = 0;
        }
    }
    unlock();
    memset(next, 0, sizeof(*next));
    free(next);
    if (changes) *changes = bits;
    post_changed(bits);
    return err;
}

esp_err_t pl_settings_set_ex(const pl_settings_t *s, bool announce, unsigned *changes);

esp_err_t pl_settings_set(const pl_settings_t *s) {
    return pl_settings_set_ex(s, true, NULL);
}

cJSON *pl_settings_export(bool include_secrets) {
    lock();
    cJSON *doc = pl_settings_to_json(&s_cur, include_secrets);
    unlock();
    return doc;
}

esp_err_t pl_settings_lkg_get(pl_settings_t *out) {
    return read_key(KEY_LKG, out, NULL);
}

esp_err_t pl_settings_lkg_save(const pl_settings_t *s) {
    return write_key(KEY_LKG, s);
}

esp_err_t pl_settings_preview(const cJSON *doc, bool import, pl_errors_t *errs, pl_settings_t *next,
                              unsigned *changes) {
    *changes = 0;
    lock();
    bool ok = import ? pl_settings_import(&s_cur, &s_defaults, doc, next, errs)
                     : pl_settings_apply_patch(&s_cur, &s_defaults, doc, next, errs);
    if (ok) *changes = pl_settings_diff(&s_cur, next);
    unlock();
    return ok ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t pl_settings_set_ex(const pl_settings_t *s, bool announce, unsigned *changes) {
    if (changes) *changes = 0;
    pl_errors_t *e = malloc(sizeof(*e));
    if (!e) return ESP_ERR_NO_MEM;
    pl_errors_clear(e);
    bool ok = pl_settings_validate(s, e);
    if (!ok) log_errors("set", e);
    free(e);
    if (!ok) return ESP_ERR_INVALID_ARG;
    unsigned bits = 0;
    lock();
    esp_err_t err = write_key(KEY_CUR, s);
    if (err == ESP_OK) {
        bits = pl_settings_diff(&s_cur, s);
        s_cur = *s;
        s_source = PL_SETTINGS_SRC_STORED;
    }
    unlock();
    if (changes) *changes = bits;
    if (announce) post_changed(bits);
    return err;
}

esp_err_t pl_settings_load(pl_settings_key_t key, pl_settings_t *out) {
    return read_key(s_keys[key], out, NULL);
}

esp_err_t pl_settings_store(pl_settings_key_t key, const pl_settings_t *s) {
    if (key == PL_SETTINGS_KEY_CUR) return pl_settings_set_ex(s, true, NULL);
    return write_key(s_keys[key], s);
}

esp_err_t pl_settings_erase(pl_settings_key_t key) {
    if (!s_nvs_ok) return ESP_ERR_INVALID_STATE;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(h, s_keys[key]);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

static size_t blob_len(nvs_handle_t h, const char *key) {
    size_t n = 0;
    return nvs_get_blob(h, key, NULL, &n) == ESP_OK ? n : 0;
}

bool pl_settings_exists(pl_settings_key_t key) {
    if (!s_nvs_ok) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = blob_len(h, s_keys[key]) > 0;
    nvs_close(h);
    return ok;
}

bool pl_settings_same(pl_settings_key_t a, pl_settings_key_t b) {
    if (!s_nvs_ok) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t la = blob_len(h, s_keys[a]), lb = blob_len(h, s_keys[b]);
    bool same = false;
    if (la && la == lb && la <= MAX_BLOB) {
        char *x = malloc(la), *y = malloc(lb);
        if (x && y && nvs_get_blob(h, s_keys[a], x, &la) == ESP_OK && nvs_get_blob(h, s_keys[b], y, &lb) == ESP_OK) {
            same = la == lb && memcmp(x, y, la) == 0;
        }
        if (x) memset(x, 0, la);
        if (y) memset(y, 0, lb);
        free(x);
        free(y);
    }
    nvs_close(h);
    return same;
}

void pl_settings_use_defaults(void) {
    lock();
    s_cur = s_defaults;
    s_source = PL_SETTINGS_SRC_SAFE;
    unlock();
}

esp_err_t pl_settings_factory_reset(void) {
    if (!s_nvs_ok) return ESP_ERR_INVALID_STATE;
    /* ours, then MicroLink's (node key, peer cache, its own config UI) */
    static const char *const namespaces[] = { NS, "pl_sys", "microlink", "ml_peers", "ml_config" };
    esp_err_t first_err = ESP_OK;
    lock();
    for (size_t i = 0; i < sizeof(namespaces) / sizeof(namespaces[0]); i++) {
        nvs_handle_t h;
        esp_err_t err = nvs_open(namespaces[i], NVS_READWRITE, &h);
        if (err == ESP_OK) {
            err = nvs_erase_all(h);
            if (err == ESP_OK) err = nvs_commit(h);
            nvs_close(h);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Factory reset: erasing \"%s\": %s", namespaces[i], esp_err_to_name(err));
            if (first_err == ESP_OK) first_err = err;
        }
    }
    s_cur = s_defaults;
    s_source = PL_SETTINGS_SRC_DEFAULTS;
    unlock();
    return first_err;
}

esp_err_t pl_settings_erase_all(void) {
    if (!s_nvs_ok) return ESP_ERR_INVALID_STATE;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) {
        lock();
        s_cur = s_defaults;
        s_source = PL_SETTINGS_SRC_DEFAULTS;
        unlock();
    }
    return err;
}
