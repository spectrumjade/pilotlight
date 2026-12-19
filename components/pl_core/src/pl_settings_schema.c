#include "pl_settings_schema.h"
#include "pl_text.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Enum names
 * ========================================================================== */

static const char *const LOG_NAMES[] = { "none", "error", "warn", "info", "debug", "verbose", NULL };
static const char *const CTRL_NAMES[] = { "auto", "tls", "plain", NULL };

const char *pl_log_level_name(uint8_t level) {
    return level <= PL_LOG_VERBOSE ? LOG_NAMES[level] : NULL;
}

const char *pl_ctrl_transport_name(uint8_t t) {
    return t <= PL_CTRL_TRANSPORT_PLAIN ? CTRL_NAMES[t] : NULL;
}

/* ============================================================================
 * Defaults
 * ========================================================================== */

void pl_settings_defaults(pl_settings_t *s, const char *hostname) {
    memset(s, 0, sizeof(*s));
    if (hostname && pl_text_hostname_ok(hostname)) {
        snprintf(s->device.hostname, sizeof(s->device.hostname), "%s", hostname);
    } else {
        snprintf(s->device.hostname, sizeof(s->device.hostname), "pilotlight");
    }
    s->device.led = true;
    s->device.log_level = PL_LOG_INFO;

    snprintf(s->wifi.country, sizeof(s->wifi.country), "01");
    s->wifi.tx_power_dbm = 0;

    s->ethernet.enabled = true;

    s->tailscale.ctrl_transport = PL_CTRL_TRANSPORT_AUTO;
    s->tailscale.max_peers = 64;
    s->tailscale.port_mapping = true;

    s->web.lan = true;
    s->web.tailnet = true;

    s->recovery.ml_restart_after_s = 300;
    s->recovery.reboot_after_s = 900;
    s->recovery.reboot_after_max_s = 3600;
    s->recovery.lkg_after_failed_boots = 3;
    s->recovery.rescue_after_failed_boots = 4;
    s->recovery.revert_window_s = 180;
    s->recovery.lkg_promote_after_s = 600;
    s->recovery.healthy_after_s = 60;

    s->ota.confirm_timeout_s = 300;
}

/* ============================================================================
 * To JSON
 * ========================================================================== */

static cJSON *secret_json(const char *value, bool include) {
    if (include) return cJSON_CreateString(value);
    cJSON *o = cJSON_CreateObject();
    if (o && !cJSON_AddBoolToObject(o, "set", value[0] != '\0')) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

/* Adds item to obj; on NULL item marks failure. */
static void add(cJSON *obj, const char *key, cJSON *item, bool *ok) {
    if (!item || !cJSON_AddItemToObject(obj, key, item)) {
        cJSON_Delete(item);
        *ok = false;
    }
}

static cJSON *obj(cJSON *parent, const char *key, bool *ok) {
    cJSON *o = cJSON_CreateObject();
    add(parent, key, o, ok);
    return *ok ? o : NULL;
}

cJSON *pl_settings_to_json(const pl_settings_t *s, bool include_secrets) {
    bool ok = true;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    add(root, "v", cJSON_CreateNumber(PL_SETTINGS_VERSION), &ok);

    cJSON *dev = obj(root, "device", &ok);
    if (dev) {
        add(dev, "hostname", cJSON_CreateString(s->device.hostname), &ok);
        add(dev, "led", cJSON_CreateBool(s->device.led), &ok);
        const char *lvl = pl_log_level_name(s->device.log_level);
        add(dev, "log_level", cJSON_CreateString(lvl ? lvl : "info"), &ok);
    }

    cJSON *wifi = obj(root, "wifi", &ok);
    if (wifi) {
        cJSON *nets = cJSON_CreateArray();
        add(wifi, "networks", nets, &ok);
        for (int i = 0; ok && i < s->wifi.count && i < PL_WIFI_MAX_NETWORKS; i++) {
            const pl_wifi_network_t *n = &s->wifi.networks[i];
            cJSON *e = cJSON_CreateObject();
            if (!e || !cJSON_AddItemToArray(nets, e)) {
                cJSON_Delete(e);
                ok = false;
                break;
            }
            add(e, "ssid", cJSON_CreateString(n->ssid), &ok);
            add(e, "password", secret_json(n->password, include_secrets), &ok);
            add(e, "hidden", cJSON_CreateBool(n->hidden), &ok);
        }
        add(wifi, "country", cJSON_CreateString(s->wifi.country), &ok);
        add(wifi, "tx_power_dbm", cJSON_CreateNumber(s->wifi.tx_power_dbm), &ok);
    }

    cJSON *ts = obj(root, "tailscale", &ok);
    if (ts) {
        add(ts, "auth_key", secret_json(s->tailscale.auth_key, include_secrets), &ok);
        add(ts, "ctrl_host", cJSON_CreateString(s->tailscale.ctrl_host), &ok);
        add(ts, "ctrl_noise_key", cJSON_CreateString(s->tailscale.ctrl_noise_key), &ok);
        const char *ct = pl_ctrl_transport_name(s->tailscale.ctrl_transport);
        add(ts, "ctrl_transport", cJSON_CreateString(ct ? ct : "auto"), &ok);
        add(ts, "streaming_map_fetch", cJSON_CreateBool(s->tailscale.streaming_map_fetch), &ok);
        add(ts, "port_mapping", cJSON_CreateBool(s->tailscale.port_mapping), &ok);
        add(ts, "derp_region", cJSON_CreateNumber(s->tailscale.derp_region), &ok);
        add(ts, "max_peers", cJSON_CreateNumber(s->tailscale.max_peers), &ok);
        add(ts, "priority_peer", cJSON_CreateString(s->tailscale.priority_peer), &ok);
    }

    cJSON *rt = obj(root, "routing", &ok);
    if (rt) {
        cJSON *arr = cJSON_CreateArray();
        add(rt, "subnet_routes", arr, &ok);
        for (int i = 0; ok && i < s->routing.count && i < PL_ROUTES_MAX; i++) {
            cJSON *str = cJSON_CreateString(s->routing.subnet_routes[i]);
            if (!str || !cJSON_AddItemToArray(arr, str)) {
                cJSON_Delete(str);
                ok = false;
            }
        }
        add(rt, "exit_node", cJSON_CreateBool(s->routing.exit_node), &ok);
    }

    cJSON *eth = obj(root, "ethernet", &ok);
    if (eth) {
        add(eth, "enabled", cJSON_CreateBool(s->ethernet.enabled), &ok);
    }

    cJSON *web = obj(root, "web", &ok);
    if (web) {
        add(web, "lan", cJSON_CreateBool(s->web.lan), &ok);
        add(web, "tailnet", cJSON_CreateBool(s->web.tailnet), &ok);
        cJSON *arr = cJSON_CreateArray();
        add(web, "extra_hosts", arr, &ok);
        for (int i = 0; ok && i < s->web.extra_host_count && i < PL_EXTRA_HOSTS_MAX; i++) {
            cJSON *str = cJSON_CreateString(s->web.extra_hosts[i]);
            if (!str || !cJSON_AddItemToArray(arr, str)) {
                cJSON_Delete(str);
                ok = false;
            }
        }
    }

    cJSON *rec = obj(root, "recovery", &ok);
    if (rec) {
        add(rec, "ml_restart_after_s", cJSON_CreateNumber(s->recovery.ml_restart_after_s), &ok);
        add(rec, "reboot_after_s", cJSON_CreateNumber(s->recovery.reboot_after_s), &ok);
        add(rec, "reboot_after_max_s", cJSON_CreateNumber(s->recovery.reboot_after_max_s), &ok);
        add(rec, "lkg_after_failed_boots", cJSON_CreateNumber(s->recovery.lkg_after_failed_boots), &ok);
        add(rec, "rescue_after_failed_boots", cJSON_CreateNumber(s->recovery.rescue_after_failed_boots), &ok);
        add(rec, "revert_window_s", cJSON_CreateNumber(s->recovery.revert_window_s), &ok);
        add(rec, "lkg_promote_after_s", cJSON_CreateNumber(s->recovery.lkg_promote_after_s), &ok);
        add(rec, "healthy_after_s", cJSON_CreateNumber(s->recovery.healthy_after_s), &ok);
    }

    cJSON *ota = obj(root, "ota", &ok);
    if (ota) {
        add(ota, "confirm_timeout_s", cJSON_CreateNumber(s->ota.confirm_timeout_s), &ok);
    }

    cJSON *tm = obj(root, "time", &ok);
    if (tm) {
        add(tm, "ntp_server", cJSON_CreateString(s->time.ntp_server), &ok);
    }

    if (!ok) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

/* ============================================================================
 * From JSON (types and lengths)
 * ========================================================================== */

typedef struct {
    pl_errors_t *errs;
    bool strict;
    bool failed;
} jctx_t;

/* Error-path labels: cutting one short is harmless, so format through
 * vsnprintf (GCC's -Wformat-truncation doesn't follow it). */
static void fmt_path(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void fmt_path(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, size, fmt, ap);
    va_end(ap);
}

static void jerr(jctx_t *c, const char *path, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void jerr(jctx_t *c, const char *path, const char *fmt, ...) {
    char msg[PL_ERROR_MSG_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    pl_errors_add(c->errs, path, "%s", msg);
    c->failed = true;
}

static void join(char *buf, size_t size, const char *path, const char *key) {
    fmt_path(buf, size, "%s%s%s", path, path[0] ? "." : "", key);
}

static void check_keys(jctx_t *c, const cJSON *o, const char *path, const char *const *known) {
    if (!c->strict) return;
    const cJSON *it;
    cJSON_ArrayForEach(it, o) {
        bool found = false;
        for (const char *const *k = known; *k; k++) {
            if (it->string && strcmp(it->string, *k) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            char p[PL_ERROR_PATH_MAX];
            join(p, sizeof(p), path, it->string ? it->string : "?");
            jerr(c, p, "unknown field");
        }
    }
}

/* Returns the object member or NULL; reports a non-object. */
static const cJSON *get_section(jctx_t *c, const cJSON *doc, const char *key) {
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(doc, key);
    if (o && !cJSON_IsObject(o)) {
        jerr(c, key, "must be an object");
        return NULL;
    }
    return o;
}

static void get_str(jctx_t *c, const cJSON *o, const char *path, const char *key,
                    char *dst, size_t size) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!it) return;
    char p[PL_ERROR_PATH_MAX];
    join(p, sizeof(p), path, key);
    if (!cJSON_IsString(it) || !it->valuestring) {
        jerr(c, p, "must be a string");
        return;
    }
    if (strlen(it->valuestring) >= size) {
        jerr(c, p, "too long (at most %u characters)", (unsigned)(size - 1));
        return;
    }
    memcpy(dst, it->valuestring, strlen(it->valuestring) + 1);
}

static void get_bool(jctx_t *c, const cJSON *o, const char *path, const char *key, bool *dst) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!it) return;
    if (!cJSON_IsBool(it)) {
        char p[PL_ERROR_PATH_MAX];
        join(p, sizeof(p), path, key);
        jerr(c, p, "must be true or false");
        return;
    }
    *dst = cJSON_IsTrue(it);
}

/* Integer in [min, max] (type range; semantic ranges are in validate). */
static bool get_int(jctx_t *c, const cJSON *o, const char *path, const char *key,
                    double min, double max, double *dst) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!it) return false;
    char p[PL_ERROR_PATH_MAX];
    join(p, sizeof(p), path, key);
    if (!cJSON_IsNumber(it) || it->valuedouble != floor(it->valuedouble) ||
        it->valuedouble < min || it->valuedouble > max) {
        jerr(c, p, "must be a whole number from %.0f to %.0f", min, max);
        return false;
    }
    *dst = it->valuedouble;
    return true;
}

#define GET_U8(c, o, path, key, dst)  do { double v_; if (get_int(c, o, path, key, 0, 255, &v_)) (dst) = (uint8_t)v_; } while (0)
#define GET_U16(c, o, path, key, dst) do { double v_; if (get_int(c, o, path, key, 0, 65535, &v_)) (dst) = (uint16_t)v_; } while (0)
#define GET_U32(c, o, path, key, dst) do { double v_; if (get_int(c, o, path, key, 0, 4294967295.0, &v_)) (dst) = (uint32_t)v_; } while (0)
#define GET_I8(c, o, path, key, dst)  do { double v_; if (get_int(c, o, path, key, -128, 127, &v_)) (dst) = (int8_t)v_; } while (0)

static void get_enum(jctx_t *c, const cJSON *o, const char *path, const char *key,
                     const char *const *names, uint8_t *dst) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!it) return;
    char p[PL_ERROR_PATH_MAX];
    join(p, sizeof(p), path, key);
    if (cJSON_IsString(it) && it->valuestring) {
        for (uint8_t i = 0; names[i]; i++) {
            if (strcmp(names[i], it->valuestring) == 0) {
                *dst = i;
                return;
            }
        }
    }
    char list[64] = "";
    for (int i = 0; names[i]; i++) {
        size_t l = strlen(list);
        snprintf(list + l, sizeof(list) - l, "%s%s", i ? ", " : "", names[i]);
    }
    jerr(c, p, "must be one of: %s", list);
}

/* Array of strings into a [max][width] table. */
static void get_str_array(jctx_t *c, const cJSON *o, const char *path, const char *key,
                          char *table, size_t width, int max, uint8_t *count) {
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!arr) return;
    char p[PL_ERROR_PATH_MAX];
    join(p, sizeof(p), path, key);
    if (!cJSON_IsArray(arr)) {
        jerr(c, p, "must be a list");
        return;
    }
    int n = cJSON_GetArraySize(arr);
    if (n > max) {
        jerr(c, p, "at most %d entries", max);
        return;
    }
    int i = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        char ip[PL_ERROR_PATH_MAX];
        fmt_path(ip, sizeof(ip), "%s[%d]", p, i);
        if (!cJSON_IsString(it) || !it->valuestring) {
            jerr(c, ip, "must be a string");
        } else if (strlen(it->valuestring) >= width) {
            jerr(c, ip, "too long (at most %u characters)", (unsigned)(width - 1));
        } else {
            memcpy(table + (size_t)i * width, it->valuestring, strlen(it->valuestring) + 1);
        }
        i++;
    }
    *count = (uint8_t)n;
}

static const char *const ROOT_KEYS[] = { "v", "device", "wifi", "ethernet", "tailscale", "routing", "web",
                                         "recovery", "ota", "time", NULL };
static const char *const DEVICE_KEYS[] = { "hostname", "led", "log_level", NULL };
static const char *const WIFI_KEYS[] = { "networks", "country", "tx_power_dbm", NULL };
static const char *const ETH_KEYS[] = { "enabled", NULL };
static const char *const NET_KEYS[] = { "ssid", "password", "hidden", NULL };
static const char *const TS_KEYS[] = { "auth_key", "ctrl_host", "ctrl_noise_key", "ctrl_transport",
                                       "streaming_map_fetch", "port_mapping", "derp_region", "max_peers",
                                       "priority_peer", NULL };
static const char *const RT_KEYS[] = { "subnet_routes", "exit_node", NULL };
static const char *const WEB_KEYS[] = { "lan", "tailnet", "extra_hosts", NULL };
static const char *const REC_KEYS[] = { "ml_restart_after_s", "reboot_after_s", "reboot_after_max_s",
                                        "lkg_after_failed_boots", "rescue_after_failed_boots",
                                        "revert_window_s", "lkg_promote_after_s", "healthy_after_s", NULL };
static const char *const OTA_KEYS[] = { "confirm_timeout_s", NULL };
static const char *const TIME_KEYS[] = { "ntp_server", NULL };

static void parse_networks(jctx_t *c, const cJSON *wifi, pl_settings_t *s) {
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(wifi, "networks");
    if (!arr) return;
    if (!cJSON_IsArray(arr)) {
        jerr(c, "wifi.networks", "must be a list");
        return;
    }
    int n = cJSON_GetArraySize(arr);
    if (n > PL_WIFI_MAX_NETWORKS) {
        jerr(c, "wifi.networks", "at most %d networks", PL_WIFI_MAX_NETWORKS);
        return;
    }
    memset(s->wifi.networks, 0, sizeof(s->wifi.networks));
    int i = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        char p[PL_ERROR_PATH_MAX];
        fmt_path(p, sizeof(p), "wifi.networks[%d]", i);
        if (!cJSON_IsObject(it)) {
            jerr(c, p, "must be an object");
        } else {
            pl_wifi_network_t *net = &s->wifi.networks[i];
            check_keys(c, it, p, NET_KEYS);
            get_str(c, it, p, "ssid", net->ssid, sizeof(net->ssid));
            get_str(c, it, p, "password", net->password, sizeof(net->password));
            get_bool(c, it, p, "hidden", &net->hidden);
        }
        i++;
    }
    s->wifi.count = (uint8_t)n;
}

bool pl_settings_from_json(const cJSON *doc, const pl_settings_t *defaults, bool strict,
                           pl_settings_t *out, pl_errors_t *errs) {
    jctx_t ctx = { .errs = errs, .strict = strict, .failed = false };
    jctx_t *c = &ctx;
    *out = *defaults;
    if (!cJSON_IsObject(doc)) {
        jerr(c, "", "settings must be a JSON object");
        return false;
    }
    check_keys(c, doc, "", ROOT_KEYS);

    const cJSON *o;
    if ((o = get_section(c, doc, "device"))) {
        check_keys(c, o, "device", DEVICE_KEYS);
        get_str(c, o, "device", "hostname", out->device.hostname, sizeof(out->device.hostname));
        pl_text_lower(out->device.hostname);
        get_bool(c, o, "device", "led", &out->device.led);
        get_enum(c, o, "device", "log_level", LOG_NAMES, &out->device.log_level);
    }
    if ((o = get_section(c, doc, "wifi"))) {
        check_keys(c, o, "wifi", WIFI_KEYS);
        parse_networks(c, o, out);
        get_str(c, o, "wifi", "country", out->wifi.country, sizeof(out->wifi.country));
        GET_I8(c, o, "wifi", "tx_power_dbm", out->wifi.tx_power_dbm);
    }
    if ((o = get_section(c, doc, "tailscale"))) {
        check_keys(c, o, "tailscale", TS_KEYS);
        get_str(c, o, "tailscale", "auth_key", out->tailscale.auth_key, sizeof(out->tailscale.auth_key));
        get_str(c, o, "tailscale", "ctrl_host", out->tailscale.ctrl_host, sizeof(out->tailscale.ctrl_host));
        /* Accept the key as printed by /key?v=131 ("mkey:<hex>") too. */
        char key[sizeof(out->tailscale.ctrl_noise_key) + 5];
        snprintf(key, sizeof(key), "%s", out->tailscale.ctrl_noise_key);
        get_str(c, o, "tailscale", "ctrl_noise_key", key, sizeof(key));
        const char *k = strncmp(key, "mkey:", 5) == 0 ? key + 5 : key;
        if (strlen(k) >= sizeof(out->tailscale.ctrl_noise_key)) {
            jerr(c, "tailscale.ctrl_noise_key", "must be %d hex digits", PL_NOISE_KEY_HEX_LEN);
        } else {
            memmove(out->tailscale.ctrl_noise_key, k, strlen(k) + 1);
            pl_text_lower(out->tailscale.ctrl_noise_key);
        }
        get_enum(c, o, "tailscale", "ctrl_transport", CTRL_NAMES, &out->tailscale.ctrl_transport);
        get_bool(c, o, "tailscale", "streaming_map_fetch", &out->tailscale.streaming_map_fetch);
        get_bool(c, o, "tailscale", "port_mapping", &out->tailscale.port_mapping);
        GET_U16(c, o, "tailscale", "derp_region", out->tailscale.derp_region);
        GET_U8(c, o, "tailscale", "max_peers", out->tailscale.max_peers);
        get_str(c, o, "tailscale", "priority_peer", out->tailscale.priority_peer,
                sizeof(out->tailscale.priority_peer));
    }
    if ((o = get_section(c, doc, "routing"))) {
        check_keys(c, o, "routing", RT_KEYS);
        get_str_array(c, o, "routing", "subnet_routes", &out->routing.subnet_routes[0][0],
                      PL_ROUTE_STR_MAX, PL_ROUTES_MAX, &out->routing.count);
        get_bool(c, o, "routing", "exit_node", &out->routing.exit_node);
    }
    if ((o = get_section(c, doc, "ethernet"))) {
        check_keys(c, o, "ethernet", ETH_KEYS);
        get_bool(c, o, "ethernet", "enabled", &out->ethernet.enabled);
    }
    if ((o = get_section(c, doc, "web"))) {
        check_keys(c, o, "web", WEB_KEYS);
        get_bool(c, o, "web", "lan", &out->web.lan);
        get_bool(c, o, "web", "tailnet", &out->web.tailnet);
        get_str_array(c, o, "web", "extra_hosts", &out->web.extra_hosts[0][0],
                      PL_EXTRA_HOST_LEN_MAX + 1, PL_EXTRA_HOSTS_MAX, &out->web.extra_host_count);
    }
    if ((o = get_section(c, doc, "recovery"))) {
        check_keys(c, o, "recovery", REC_KEYS);
        GET_U32(c, o, "recovery", "ml_restart_after_s", out->recovery.ml_restart_after_s);
        GET_U32(c, o, "recovery", "reboot_after_s", out->recovery.reboot_after_s);
        GET_U32(c, o, "recovery", "reboot_after_max_s", out->recovery.reboot_after_max_s);
        GET_U8(c, o, "recovery", "lkg_after_failed_boots", out->recovery.lkg_after_failed_boots);
        GET_U8(c, o, "recovery", "rescue_after_failed_boots", out->recovery.rescue_after_failed_boots);
        GET_U32(c, o, "recovery", "revert_window_s", out->recovery.revert_window_s);
        GET_U32(c, o, "recovery", "lkg_promote_after_s", out->recovery.lkg_promote_after_s);
        GET_U32(c, o, "recovery", "healthy_after_s", out->recovery.healthy_after_s);
    }
    if ((o = get_section(c, doc, "ota"))) {
        check_keys(c, o, "ota", OTA_KEYS);
        GET_U32(c, o, "ota", "confirm_timeout_s", out->ota.confirm_timeout_s);
    }
    if ((o = get_section(c, doc, "time"))) {
        check_keys(c, o, "time", TIME_KEYS);
        get_str(c, o, "time", "ntp_server", out->time.ntp_server, sizeof(out->time.ntp_server));
    }
    return !c->failed;
}

/* ============================================================================
 * Validation (semantics)
 * ========================================================================== */

static void range_u32(pl_errors_t *e, const char *path, uint32_t v, uint32_t lo, uint32_t hi) {
    if (v < lo || v > hi) pl_errors_add(e, path, "must be from %u to %u", (unsigned)lo, (unsigned)hi);
}

static bool psk_ok(const char *p) {
    size_t n = strlen(p);
    if (n == 0) return true;                                   /* open network */
    if (n == 64) return pl_text_hex_decode(p, NULL, 32);        /* raw PSK */
    return n >= 8 && n <= 63 && pl_text_printable(p, true);     /* passphrase */
}

static bool validate_into(const pl_settings_t *s, pl_errors_t *e) {
    uint8_t before = e->count;
    bool trunc_before = e->truncated;
    char p[PL_ERROR_PATH_MAX];

    /* device */
    if (!pl_text_hostname_ok(s->device.hostname)) {
        pl_errors_add(e, "device.hostname",
                      "1-63 characters: lowercase letters, digits and '-' (not first or last)");
    }
    if (s->device.log_level > PL_LOG_VERBOSE) pl_errors_add(e, "device.log_level", "unknown level");

    /* wifi */
    if (s->wifi.count > PL_WIFI_MAX_NETWORKS) {
        pl_errors_add(e, "wifi.networks", "at most %d networks", PL_WIFI_MAX_NETWORKS);
    } else {
        for (int i = 0; i < s->wifi.count; i++) {
            const pl_wifi_network_t *n = &s->wifi.networks[i];
            size_t sl = strlen(n->ssid);
            fmt_path(p, sizeof(p), "wifi.networks[%d].ssid", i);
            if (sl < 1 || sl > PL_SSID_MAX) pl_errors_add(e, p, "1-%d bytes", PL_SSID_MAX);
            for (int j = 0; j < i; j++) {
                if (strcmp(s->wifi.networks[j].ssid, n->ssid) == 0) {
                    pl_errors_add(e, p, "listed twice");
                    break;
                }
            }
            fmt_path(p, sizeof(p), "wifi.networks[%d].password", i);
            if (!psk_ok(n->password)) {
                pl_errors_add(e, p, "8-63 printable characters, 64 hex digits, or empty for an open network");
            }
        }
    }
    const char *cc = s->wifi.country;
    bool cc_ok = strcmp(cc, "01") == 0 ||
                 (strlen(cc) == 2 && cc[0] >= 'A' && cc[0] <= 'Z' && cc[1] >= 'A' && cc[1] <= 'Z');
    if (!cc_ok) pl_errors_add(e, "wifi.country", "two capital letters (ISO 3166), or \"01\" for worldwide");
    if (s->wifi.tx_power_dbm != 0 && (s->wifi.tx_power_dbm < 2 || s->wifi.tx_power_dbm > 20)) {
        pl_errors_add(e, "wifi.tx_power_dbm", "0 (default) or 2 to 20");
    }

    /* tailscale */
    if (!pl_text_printable(s->tailscale.auth_key, false)) {
        pl_errors_add(e, "tailscale.auth_key", "printable characters without spaces");
    }
    bool host_set = s->tailscale.ctrl_host[0] != '\0';
    if (host_set && !pl_text_dns_name_ok(s->tailscale.ctrl_host, PL_CTRL_HOST_MAX)) {
        pl_errors_add(e, "tailscale.ctrl_host", "a host name (letters, digits, '-' and '.'), or empty for Tailscale");
    }
    bool key_set = s->tailscale.ctrl_noise_key[0] != '\0';
    if (key_set && !pl_text_hex_decode(s->tailscale.ctrl_noise_key, NULL, PL_NOISE_KEY_HEX_LEN / 2)) {
        pl_errors_add(e, "tailscale.ctrl_noise_key", "must be %d hex digits (from https://<host>/key?v=131)",
                      PL_NOISE_KEY_HEX_LEN);
    } else if (host_set && !key_set) {
        pl_errors_add(e, "tailscale.ctrl_noise_key", "required with a custom control server");
    } else if (!host_set && key_set) {
        pl_errors_add(e, "tailscale.ctrl_noise_key", "only used with a custom control server (set ctrl_host)");
    }
    if (s->tailscale.ctrl_transport > PL_CTRL_TRANSPORT_PLAIN) {
        pl_errors_add(e, "tailscale.ctrl_transport", "unknown transport");
    }
    if (s->tailscale.derp_region > 999) pl_errors_add(e, "tailscale.derp_region", "0 (default) or 1 to 999");
    if (s->tailscale.max_peers < 1 || s->tailscale.max_peers > 64) {
        pl_errors_add(e, "tailscale.max_peers", "must be from 1 to 64");
    }
    if (s->tailscale.priority_peer[0]) {
        uint32_t ip;
        if (!pl_text_ipv4_parse(s->tailscale.priority_peer, &ip) || (ip & 0xFFC00000u) != 0x64400000u) {
            pl_errors_add(e, "tailscale.priority_peer", "a tailnet IPv4 address (100.64.0.0/10), or empty");
        }
    }

    /* routing */
    pl_routes_check_list((const char (*)[PL_ROUTE_STR_MAX])s->routing.subnet_routes,
                         s->routing.count, s->routing.exit_node, "routing.subnet_routes", e);

    /* web */
    if (!s->web.lan && !s->web.tailnet) {
        pl_errors_add(e, "web", "LAN and tailnet access can't both be off: the device would be unmanageable");
    }
    if (s->web.extra_host_count > PL_EXTRA_HOSTS_MAX) {
        pl_errors_add(e, "web.extra_hosts", "at most %d names", PL_EXTRA_HOSTS_MAX);
    } else {
        for (int i = 0; i < s->web.extra_host_count; i++) {
            fmt_path(p, sizeof(p), "web.extra_hosts[%d]", i);
            if (!pl_text_dns_name_ok(s->web.extra_hosts[i], PL_EXTRA_HOST_LEN_MAX)) {
                pl_errors_add(e, p, "a host name (letters, digits, '-' and '.')");
            }
        }
    }

    /* recovery */
    range_u32(e, "recovery.ml_restart_after_s", s->recovery.ml_restart_after_s, 60, 86400);
    range_u32(e, "recovery.reboot_after_s", s->recovery.reboot_after_s, 120, 86400);
    if (s->recovery.reboot_after_s <= s->recovery.ml_restart_after_s) {
        pl_errors_add(e, "recovery.reboot_after_s", "must be longer than ml_restart_after_s");
    }
    range_u32(e, "recovery.reboot_after_max_s", s->recovery.reboot_after_max_s, 120, 7 * 86400);
    if (s->recovery.reboot_after_max_s < s->recovery.reboot_after_s) {
        pl_errors_add(e, "recovery.reboot_after_max_s", "must be at least reboot_after_s");
    }
    range_u32(e, "recovery.lkg_after_failed_boots", s->recovery.lkg_after_failed_boots, 1, 20);
    range_u32(e, "recovery.rescue_after_failed_boots", s->recovery.rescue_after_failed_boots, 1, 50);
    if (s->recovery.rescue_after_failed_boots < s->recovery.lkg_after_failed_boots) {
        pl_errors_add(e, "recovery.rescue_after_failed_boots", "must be at least lkg_after_failed_boots");
    }
    range_u32(e, "recovery.revert_window_s", s->recovery.revert_window_s, 60, 1800);
    range_u32(e, "recovery.lkg_promote_after_s", s->recovery.lkg_promote_after_s, 60, 86400);
    range_u32(e, "recovery.healthy_after_s", s->recovery.healthy_after_s, 10, 3600);

    /* ota */
    range_u32(e, "ota.confirm_timeout_s", s->ota.confirm_timeout_s, 60, 1800);

    /* time */
    if (s->time.ntp_server[0] && !pl_text_dns_name_ok(s->time.ntp_server, PL_NTP_SERVER_MAX)) {
        pl_errors_add(e, "time.ntp_server", "a host name or IPv4 address, or empty for the built-in servers");
    }

    return e->count == before && e->truncated == trunc_before;
}

bool pl_settings_validate(const pl_settings_t *s, pl_errors_t *e) {
    if (e) return validate_into(s, e);
    /* No caller list: use a heap one (a pl_errors_t is ~2.5 KB, too big for
     * the small stacks this runs on). */
    pl_errors_t *tmp = malloc(sizeof(*tmp));
    if (!tmp) return false;
    pl_errors_clear(tmp);
    bool ok = validate_into(s, tmp);
    free(tmp);
    return ok;
}

/* ============================================================================
 * Migration
 * ========================================================================== */

/* Step n migrates a version-n document to n+1, in place. None yet: version
 * 1 is the first. Add `[1] = migrate_1_to_2,` etc. and a test fixture. */
typedef bool (*migrate_step_t)(cJSON *doc, pl_errors_t *errs);
static const migrate_step_t MIGRATIONS[PL_SETTINGS_VERSION + 1] = { 0 };

int pl_settings_migrate(cJSON *doc, pl_errors_t *errs) {
    if (!cJSON_IsObject(doc)) {
        pl_errors_add(errs, "", "settings must be a JSON object");
        return -1;
    }
    cJSON *v = cJSON_GetObjectItemCaseSensitive(doc, "v");
    if (!cJSON_IsNumber(v) || v->valuedouble != floor(v->valuedouble) || v->valuedouble < 1) {
        pl_errors_add(errs, "v", "missing or invalid settings version");
        return -1;
    }
    if (v->valuedouble > PL_SETTINGS_VERSION) {
        pl_errors_add(errs, "v", "settings version %.0f is newer than this firmware supports (%d)",
                      v->valuedouble, PL_SETTINGS_VERSION);
        return -1;
    }
    int from = (int)v->valuedouble;
    for (int n = from; n < PL_SETTINGS_VERSION; n++) {
        if (!MIGRATIONS[n] || !MIGRATIONS[n](doc, errs)) {
            pl_errors_add(errs, "v", "could not migrate settings from version %d", n);
            return -1;
        }
        cJSON_SetNumberValue(v, n + 1);
    }
    return from;
}

/* ============================================================================
 * Patch and import
 * ========================================================================== */

/* RFC 7396. Consumes target, returns the result (NULL on allocation failure). */
static cJSON *merge_patch(cJSON *target, const cJSON *patch) {
    if (!cJSON_IsObject(patch)) {
        cJSON_Delete(target);
        return cJSON_Duplicate(patch, 1);
    }
    if (!cJSON_IsObject(target)) {
        cJSON_Delete(target);
        target = cJSON_CreateObject();
        if (!target) return NULL;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, patch) {
        if (!item->string) continue;
        if (cJSON_IsNull(item)) {
            cJSON_DeleteItemFromObjectCaseSensitive(target, item->string);
            continue;
        }
        cJSON *cur = cJSON_DetachItemFromObjectCaseSensitive(target, item->string);
        cJSON *merged = merge_patch(cur, item);
        if (!merged || !cJSON_AddItemToObject(target, item->string, merged)) {
            cJSON_Delete(merged);
            cJSON_Delete(target);
            return NULL;
        }
    }
    return target;
}

/* Secrets the caller didn't send keep their stored values.
 *  - A secret in the redacted {"set": ...} form a GET returned: keep.
 *  - A WiFi network without "password": keep the password stored for the
 *    same SSID (networks are matched by SSID, since the list is replaced
 *    as a whole).
 *  - The auth key absent: keep it on import. In a patch the merged document
 *    always has it unless the patch set it to null, which clears it (RFC
 *    7396: null resets a field to its default). */
static bool set_string(cJSON *o, const char *key, const char *value) {
    cJSON *s = cJSON_CreateString(value);
    if (!s) return false;
    if (cJSON_GetObjectItemCaseSensitive(o, key)) {
        return cJSON_ReplaceItemInObjectCaseSensitive(o, key, s);
    }
    return cJSON_AddItemToObject(o, key, s);
}

/* Fill kept secrets in doc from cur. Returns false on allocation failure. */
static bool resolve_secrets(cJSON *doc, const pl_settings_t *cur, bool absent_auth_key_keeps) {
    cJSON *ts = cJSON_GetObjectItemCaseSensitive(doc, "tailscale");
    if (!ts && absent_auth_key_keeps && cur->tailscale.auth_key[0]) {
        ts = cJSON_CreateObject();
        if (!ts || !cJSON_AddItemToObject(doc, "tailscale", ts)) {
            cJSON_Delete(ts);
            return false;
        }
    }
    if (cJSON_IsObject(ts)) {
        const cJSON *k = cJSON_GetObjectItemCaseSensitive(ts, "auth_key");
        if (cJSON_IsObject(k) || (!k && absent_auth_key_keeps)) {
            if (!set_string(ts, "auth_key", cur->tailscale.auth_key)) return false;
        }
    }
    cJSON *wifi = cJSON_GetObjectItemCaseSensitive(doc, "wifi");
    cJSON *nets = cJSON_IsObject(wifi) ? cJSON_GetObjectItemCaseSensitive(wifi, "networks") : NULL;
    if (cJSON_IsArray(nets)) {
        cJSON *n;
        cJSON_ArrayForEach(n, nets) {
            if (!cJSON_IsObject(n)) continue;
            const cJSON *pw_item = cJSON_GetObjectItemCaseSensitive(n, "password");
            if (pw_item && !cJSON_IsObject(pw_item)) continue;
            const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(n, "ssid");
            const char *pw = "";
            for (int i = 0; cJSON_IsString(ssid) && i < cur->wifi.count; i++) {
                if (strcmp(cur->wifi.networks[i].ssid, ssid->valuestring) == 0) {
                    pw = cur->wifi.networks[i].password;
                    break;
                }
            }
            if (!set_string(n, "password", pw)) return false;
        }
    }
    return true;
}

static bool finish(cJSON *doc, const pl_settings_t *cur, const pl_settings_t *defaults,
                   bool absent_auth_key_keeps, pl_settings_t *out, pl_errors_t *errs) {
    if (!resolve_secrets(doc, cur, absent_auth_key_keeps)) {
        pl_errors_add(errs, "", "out of memory");
        return false;
    }
    if (!pl_settings_from_json(doc, defaults, true, out, errs)) return false;
    return pl_settings_validate(out, errs);
}

bool pl_settings_apply_patch(const pl_settings_t *cur, const pl_settings_t *defaults,
                             const cJSON *patch, pl_settings_t *out, pl_errors_t *errs) {
    if (!cJSON_IsObject(patch)) {
        pl_errors_add(errs, "", "a patch must be a JSON object");
        return false;
    }
    const cJSON *pv = cJSON_GetObjectItemCaseSensitive(patch, "v");
    if (pv && !(cJSON_IsNumber(pv) && pv->valuedouble == PL_SETTINGS_VERSION)) {
        pl_errors_add(errs, "v", "the settings version can't be changed by a patch");
        return false;
    }
    cJSON *doc = pl_settings_to_json(cur, true);
    if (doc) doc = merge_patch(doc, patch);
    if (!doc) {
        pl_errors_add(errs, "", "out of memory");
        return false;
    }
    bool ok = finish(doc, cur, defaults, false, out, errs);
    cJSON_Delete(doc);
    return ok;
}

bool pl_settings_import(const pl_settings_t *cur, const pl_settings_t *defaults,
                        const cJSON *doc, pl_settings_t *out, pl_errors_t *errs) {
    cJSON *copy = cJSON_Duplicate(doc, 1);
    if (!copy) {
        pl_errors_add(errs, "", cJSON_IsObject(doc) ? "out of memory" : "settings must be a JSON object");
        return false;
    }
    bool ok = pl_settings_migrate(copy, errs) >= 0 && finish(copy, cur, defaults, true, out, errs);
    cJSON_Delete(copy);
    return ok;
}

bool pl_settings_equal(const pl_settings_t *a, const pl_settings_t *b) {
    cJSON *ja = pl_settings_to_json(a, true), *jb = pl_settings_to_json(b, true);
    char *sa = ja ? cJSON_PrintUnformatted(ja) : NULL;
    char *sb = jb ? cJSON_PrintUnformatted(jb) : NULL;
    bool eq = sa && sb && strcmp(sa, sb) == 0;
    cJSON_free(sa);
    cJSON_free(sb);
    cJSON_Delete(ja);
    cJSON_Delete(jb);
    return eq;
}

/* True if the item at path (dot-separated) differs between two documents. */
static bool json_path_differs(const cJSON *a, const cJSON *b, const char *path) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%s", path);
    char *save = NULL;
    for (char *k = strtok_r(buf, ".", &save); k; k = strtok_r(NULL, ".", &save)) {
        a = a ? cJSON_GetObjectItemCaseSensitive(a, k) : NULL;
        b = b ? cJSON_GetObjectItemCaseSensitive(b, k) : NULL;
    }
    if (!a || !b) return a != b;
    return !cJSON_Compare(a, b, true);
}

unsigned pl_settings_diff(const pl_settings_t *a, const pl_settings_t *b) {
    static const struct { const char *path; unsigned bits; } map[] = {
        { "device.hostname",          PL_CHANGE_TS | PL_CHANGE_HOSTNAME },
        { "device.led",               PL_CHANGE_LIVE },
        { "device.log_level",         PL_CHANGE_LIVE },
        { "wifi",                     PL_CHANGE_UPLINK },
        { "ethernet",                 PL_CHANGE_ETH },
        { "tailscale",                PL_CHANGE_TS },
        { "tailscale.ctrl_host",      PL_CHANGE_TS_CTRL },
        { "tailscale.ctrl_noise_key", PL_CHANGE_TS_CTRL },
        { "routing",                  PL_CHANGE_TS },
        { "web",                      PL_CHANGE_WEB },
        { "recovery",                 PL_CHANGE_LIVE },
        { "ota",                      PL_CHANGE_LIVE },
        { "time",                     PL_CHANGE_LIVE },
    };
    cJSON *ja = pl_settings_to_json(a, true), *jb = pl_settings_to_json(b, true);
    unsigned bits = 0;
    if (!ja || !jb) {
        /* Out of memory: claim everything changed, the safe answer. */
        bits = PL_CHANGE_LIVE | PL_CHANGE_TS | PL_CHANGE_TS_CTRL | PL_CHANGE_UPLINK |
               PL_CHANGE_HOSTNAME | PL_CHANGE_WEB | PL_CHANGE_ETH;
    } else {
        for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
            if (json_path_differs(ja, jb, map[i].path)) bits |= map[i].bits;
        }
    }
    cJSON_Delete(ja);
    cJSON_Delete(jb);
    return bits;
}

bool pl_settings_has_uplink(const pl_settings_t *s, bool eth_present) {
    return s->wifi.count > 0 || (eth_present && s->ethernet.enabled);
}
