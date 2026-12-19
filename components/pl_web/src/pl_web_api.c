/*
 * REST API handlers (docs/DESIGN.md 6.3). Every handler starts with
 * pl_web_begin(), which runs the interface, Host, CSRF and session checks.
 */
#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "pl_diag.h"
#include "pl_exitdns.h"
#include "pl_fwd_guard.h"
#include "pl_ota.h"
#include "pl_recovery.h"
#include "pl_settings.h"
#include "pl_text.h"
#include "pl_time.h"
#include "pl_ts.h"
#include "pl_board.h"
#include "pl_uplink.h"
#include "pl_web.h"
#include "pl_web_internal.h"

static const char *TAG = "pl_web";

#define BODY_MAX 8192

/* ---- small helpers ---- */

static void add_ipv4(cJSON *o, const char *key, uint32_t host_order) {
    char buf[16];
    if (host_order) {
        cJSON_AddStringToObject(o, key, pl_text_ipv4_format(host_order, buf));
    } else {
        cJSON_AddNullToObject(o, key);
    }
}

/* RFC 5952 text (zero runs compressed) */
static void ipv6_str(const uint8_t a[16], char out[40]) {
    if (!inet_ntop(AF_INET6, a, out, 40)) snprintf(out, 40, "?");
    for (char *c = out; *c; c++) *c = (char)tolower((unsigned char)*c);   /* lwIP prints uppercase */
}

static const char *json_str(const cJSON *o, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static void wipe_strings(cJSON *o) {          /* passwords in request bodies */
    for (cJSON *c = o ? o->child : NULL; c; c = c->next) {
        if (cJSON_IsString(c) && c->valuestring) memset(c->valuestring, 0, strlen(c->valuestring));
    }
}

static cJSON *changes_json(unsigned bits) {
    cJSON *a = cJSON_CreateArray();
    if (!a) return NULL;
    if (bits & PL_CHANGE_LIVE) cJSON_AddItemToArray(a, cJSON_CreateString("device"));
    if (bits & PL_CHANGE_UPLINK) cJSON_AddItemToArray(a, cJSON_CreateString("wifi"));
    if (bits & PL_CHANGE_ETH) cJSON_AddItemToArray(a, cJSON_CreateString("ethernet"));
    if (bits & PL_CHANGE_TS) cJSON_AddItemToArray(a, cJSON_CreateString("tailscale"));
    if (bits & PL_CHANGE_WEB) cJSON_AddItemToArray(a, cJSON_CreateString("web"));
    return a;
}


/* ---- health, login ---- */

static esp_err_t h_health(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_LOOPBACK, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    pl_ts_status_t *ts = malloc(sizeof(*ts));
    cJSON *doc = cJSON_CreateObject();
    if (ts && doc) {
        pl_ts_get_status(ts);
        cJSON_AddBoolToObject(doc, "ok", true);
        cJSON_AddStringToObject(doc, "ts_state", ts->running ? pl_ts_state_name(ts->state) : "stopped");
        cJSON_AddNumberToObject(doc, "uptime", (double)pl_web_now_s());
        if (r.cls == PL_WEB_RESCUE) {
            /* on the rescue AP (whose users have its password): what setup needs to show */
            bool setup = pl_web_setup_open();
            cJSON_AddBoolToObject(doc, "setup", setup);
            cJSON_AddBoolToObject(doc, "provisioned", !setup);
            pl_uplink_info_t ui;
            if (pl_uplink_get_info(&ui) && ui.up) {
                add_ipv4(doc, "lan_ip", ui.ipv4);
                cJSON_AddStringToObject(doc, "ssid", ui.ssid);
            }
            if (ts->auth_url[0]) cJSON_AddStringToObject(doc, "auth_url", ts->auth_url);
        }
    }
    free(ts);
    return pl_web_send_json(req, "200 OK", doc);
}

static esp_err_t send_session(httpd_req_t *req, char token[PL_SESSION_HEX_LEN + 1]) {
    cJSON *doc = cJSON_CreateObject();
    if (doc) {
        cJSON_AddStringToObject(doc, "token", token);
        cJSON_AddNumberToObject(doc, "idle_timeout_s", PL_SESSION_IDLE_S);
        cJSON_AddNumberToObject(doc, "max_age_s", PL_SESSION_ABS_S);
    }
    memset(token, 0, PL_SESSION_HEX_LEN + 1);
    return pl_web_send_json(req, "200 OK", doc);
}

static esp_err_t h_login(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, 0, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 512);
    if (!body) return ESP_OK;
    const char *pw = json_str(body, "password");
    char token[PL_SESSION_HEX_LEN + 1] = { 0 };
    uint32_t retry = 0;
    const char *status = pl_web_login(&r.peer, pw ? pw : "", token, &retry);
    wipe_strings(body);
    cJSON_Delete(body);
    if (strncmp(status, "200", 3) != 0) {
        if (retry) {
            char s[12];
            snprintf(s, sizeof(s), "%" PRIu32, retry);
            httpd_resp_set_hdr(req, "Retry-After", s);
        }
        cJSON *doc = cJSON_CreateObject();
        if (doc) {
            cJSON_AddStringToObject(doc, "error", retry ? "too many failed logins; wait and try again"
                                                        : "wrong password");
            if (retry) cJSON_AddNumberToObject(doc, "retry_after_s", retry);
        }
        return pl_web_send_json(req, status, doc);
    }
    ESP_LOGI(TAG, "Login from %s", pl_web_class_name(r.cls));
    return send_session(req, token);
}

/* The first admin password, chosen by whoever got the one-time link over USB */
static esp_err_t h_first_password(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, 0, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 512);
    if (!body) return ESP_OK;
    char token[PL_SESSION_HEX_LEN + 1] = { 0 };
    esp_err_t err = pl_web_first_password(json_str(body, "setup"), json_str(body, "password"), token);
    wipe_strings(body);
    cJSON_Delete(body);
    if (err == ESP_ERR_NOT_FOUND) return pl_web_send_error(req, "403 Forbidden", "this setup link was used already or has expired");
    if (err == ESP_ERR_INVALID_ARG) return pl_web_send_error(req, "422 Unprocessable Entity", "use 10 to 64 characters");
    if (err != ESP_OK) return pl_web_send_error(req, "500 Internal Server Error", "couldn't save the password");
    ESP_LOGI(TAG, "Admin password chosen with the setup link");
    return send_session(req, token);
}

static esp_err_t h_logout(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    pl_web_session_end(r.token);
    return pl_web_send_ok(req);
}

/* ---- status ---- */

static cJSON *ota_json(void) {
    pl_ota_info_t *i = malloc(sizeof(*i));
    cJSON *fw = cJSON_CreateObject();
    if (!i || !fw) {
        free(i);
        return fw;
    }
    pl_ota_get_info(i);
    const esp_app_desc_t *app = esp_app_get_description();
    cJSON_AddStringToObject(fw, "version", i->version);
    cJSON_AddStringToObject(fw, "elf_sha", i->elf_sha);
    cJSON_AddStringToObject(fw, "idf", app->idf_ver);
    char date[32];
    snprintf(date, sizeof(date), "%s %s", app->date, app->time);
    cJSON_AddStringToObject(fw, "build_date", date);
    cJSON_AddStringToObject(fw, "running_slot", i->running_slot);
    cJSON_AddBoolToObject(fw, "pending_verify", i->pending_verify);
    if (i->pending_verify) {
        cJSON_AddNumberToObject(fw, "confirm_left_s", i->confirm_left_s);
        cJSON_AddStringToObject(fw, "confirm_waiting_for", i->confirm_waiting_for);
    }
    cJSON_AddStringToObject(fw, "other_slot", i->other_slot);
    if (i->other_version[0]) cJSON_AddStringToObject(fw, "other_slot_version", i->other_version);
    else cJSON_AddNullToObject(fw, "other_slot_version");
    cJSON_AddNumberToObject(fw, "slot_size", (double)i->slot_size);
    cJSON_AddBoolToObject(fw, "uploading", i->busy);
    if (i->busy) {
        cJSON_AddNumberToObject(fw, "upload_done", (double)i->upload_done);
        cJSON_AddNumberToObject(fw, "upload_total", (double)i->upload_total);
    }
    if (i->last_result[0]) {
        cJSON *l = cJSON_AddObjectToObject(fw, "last_update");
        if (l) {
            cJSON_AddStringToObject(l, "result", i->last_result);
            cJSON_AddStringToObject(l, "version", i->last_version);
        }
    }
    free(i);
    return fw;
}

static void add_firmware(cJSON *doc) {
    cJSON *fw = ota_json();
    if (fw) cJSON_AddItemToObject(doc, "firmware", fw);
}

#define PL_DERP_REGIONS_MAX 32

/* "derp_region_name": the region's name from the DERP map, or null. */
static void add_region_name(cJSON *t, uint16_t id) {
    microlink_derp_region_info_t *rg = id ? calloc(PL_DERP_REGIONS_MAX, sizeof(*rg)) : NULL;
    int n = rg ? pl_ts_get_derp_regions(rg, PL_DERP_REGIONS_MAX) : 0;
    const char *name = NULL;
    for (int i = 0; i < n; i++) {
        if (rg[i].id == id) name = rg[i].name[0] ? rg[i].name : rg[i].code;
    }
    if (name && name[0]) cJSON_AddStringToObject(t, "derp_region_name", name);
    else cJSON_AddNullToObject(t, "derp_region_name");
    free(rg);
}

static void add_tailscale(cJSON *doc) {
    cJSON *t = cJSON_AddObjectToObject(doc, "tailscale");
    pl_ts_status_t *ts = malloc(sizeof(*ts));
    if (!t || !ts) {
        free(ts);
        return;
    }
    pl_ts_get_status(ts);
    cJSON_AddStringToObject(t, "state", ts->running ? pl_ts_state_name(ts->state) : "stopped");
    add_ipv4(t, "ipv4", ts->vpn_ip);
    if (ts->has_ip6) {
        char b[40];
        ipv6_str(ts->vpn_ip6, b);
        cJSON_AddStringToObject(t, "ipv6", b);
    } else {
        cJSON_AddNullToObject(t, "ipv6");
    }
    cJSON_AddBoolToObject(t, "ipv6_in_use", ts->ip6_in_use);
    if (ts->auth_url[0]) cJSON_AddStringToObject(t, "login_url", ts->auth_url);
    else cJSON_AddNullToObject(t, "login_url");
    cJSON_AddNumberToObject(t, "derp_region", ts->derp_region);
    add_region_name(t, ts->derp_region);
    cJSON_AddBoolToObject(t, "derp_connected", ts->derp_connected);
    if (ts->portmap_method) {
        cJSON *m = cJSON_AddObjectToObject(t, "port_mapping");
        cJSON_AddStringToObject(m, "method", ts->portmap_method);
        add_ipv4(m, "ip", ts->portmap_ip);
        cJSON_AddNumberToObject(m, "port", ts->portmap_port);
    } else {
        cJSON_AddNullToObject(t, "port_mapping");
    }
    if (ts->dns_name[0]) cJSON_AddStringToObject(t, "dns_name", ts->dns_name);
    else cJSON_AddNullToObject(t, "dns_name");
    cJSON_AddNumberToObject(t, "connected_for_s", ts->connected_for_s);
    cJSON_AddNumberToObject(t, "not_connected_for_s", ts->no_tailscale_s);
    cJSON_AddStringToObject(t, "advertised_routes", ts->advertised_routes);
    cJSON_AddNumberToObject(t, "peer_count", ts->peer_count);
    pl_exitdns_stats_t ed;
    pl_exitdns_get_stats(&ed);
    cJSON *x = cJSON_AddObjectToObject(t, "exit_dns");
    cJSON_AddNumberToObject(x, "answered", ed.answered);
    cJSON_AddNumberToObject(x, "failed", ed.failed);
    cJSON_AddNumberToObject(x, "refused", ed.refused);
    free(ts);

    const int max = 64;
    microlink_peer_info_t *peers = calloc(max, sizeof(*peers));
    cJSON *arr = cJSON_AddArrayToObject(t, "peers");
    int n = peers ? pl_ts_get_peers(peers, max) : 0;
    for (int i = 0; arr && i < n; i++) {
        cJSON *p = cJSON_CreateObject();
        if (!p) break;
        peers[i].hostname[sizeof(peers[i].hostname) - 1] = '\0';
        cJSON_AddStringToObject(p, "name", peers[i].hostname);
        add_ipv4(p, "ip", peers[i].vpn_ip);
        cJSON_AddBoolToObject(p, "online", peers[i].online);
        cJSON_AddBoolToObject(p, "direct", peers[i].direct_path);
        cJSON_AddItemToArray(arr, p);
    }
    free(peers);
}

static void fill_uplink(cJSON *u, const pl_uplink_info_t *info) {
    bool eth = info->name && strcmp(info->name, "ethernet") == 0;
    char b[40];
    cJSON_AddStringToObject(u, "type", info->name ? info->name : "?");
    cJSON_AddBoolToObject(u, "up", info->up);
    cJSON_AddBoolToObject(u, "active", info->active);
    if (eth) {
        cJSON_AddBoolToObject(u, "link", info->link);
        if (info->link) {
            cJSON_AddNumberToObject(u, "mbps", info->link_mbps);
            cJSON_AddBoolToObject(u, "full_duplex", info->full_duplex);
        }
        snprintf(b, sizeof(b), "%02x:%02x:%02x:%02x:%02x:%02x", info->mac[0], info->mac[1], info->mac[2],
                 info->mac[3], info->mac[4], info->mac[5]);
        cJSON_AddStringToObject(u, "mac", b);
    } else {
        cJSON_AddStringToObject(u, "ssid", info->ssid);
        snprintf(b, sizeof(b), "%02x:%02x:%02x:%02x:%02x:%02x", info->bssid[0], info->bssid[1], info->bssid[2],
                 info->bssid[3], info->bssid[4], info->bssid[5]);
        cJSON_AddStringToObject(u, "bssid", b);
        cJSON_AddNumberToObject(u, "rssi", info->rssi);
        cJSON_AddNumberToObject(u, "channel", info->channel);
    }
    add_ipv4(u, "ipv4", info->ipv4);
    add_ipv4(u, "netmask", info->netmask);
    add_ipv4(u, "gateway", info->gateway);
    cJSON *v6 = cJSON_AddArrayToObject(u, "ipv6");
    for (int i = 0; v6 && i < info->ipv6_count; i++) {
        ipv6_str((const uint8_t *)info->ipv6[i].addr, b);
        cJSON_AddItemToArray(v6, cJSON_CreateString(b));
    }
}

/* "uplink": the active one (or WiFi when none is up); "uplinks": all of them. */
static void add_uplink(cJSON *doc) {
    pl_uplink_info_t *ups = malloc(3 * sizeof(*ups));
    if (!ups) return;
    cJSON *u = cJSON_AddObjectToObject(doc, "uplink");
    if (u && pl_uplink_get_info(&ups[0])) fill_uplink(u, &ups[0]);
    int n = pl_uplink_get_all(ups + 1, 2);
    cJSON *arr = cJSON_AddArrayToObject(doc, "uplinks");
    for (int i = 0; arr && i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        if (!o) break;
        fill_uplink(o, &ups[1 + i]);
        cJSON_AddItemToArray(arr, o);
    }
    free(ups);
}

static void add_recovery(cJSON *doc) {
    pl_recovery_info_t *i = malloc(sizeof(*i));
    cJSON *rc = i ? cJSON_AddObjectToObject(doc, "recovery") : NULL;
    if (!rc) {
        free(i);
        return;
    }
    pl_recovery_get_info(i);
    cJSON_AddNumberToObject(rc, "failed_boots", i->failed_boots);
    cJSON_AddStringToObject(rc, "boot_settings", i->boot_settings);
    cJSON_AddBoolToObject(rc, "safe_mode", i->safe_mode);
    if (i->pending) {
        cJSON *p = cJSON_AddObjectToObject(rc, "pending");
        if (p) {
            cJSON_AddNumberToObject(p, "revert_in_s", i->pending_left_s);
            cJSON_AddBoolToObject(p, "needs_connect", i->pending_needs_connect);
            cJSON_AddBoolToObject(p, "needs_confirm", i->pending_needs_confirm);
        }
    } else {
        cJSON_AddNullToObject(rc, "pending");
    }
    cJSON_AddBoolToObject(rc, "have_lkg", i->have_lkg);
    cJSON_AddBoolToObject(rc, "lkg_is_current", i->lkg_same);
    cJSON_AddBoolToObject(rc, "have_reverted", i->have_revfrom);
    cJSON_AddStringToObject(rc, "last_event", i->last_event);
    cJSON_AddNumberToObject(rc, "reboot_in_s", i->reboot_in_s);
    cJSON_AddNumberToObject(rc, "tailscale_restarts", i->ml_restarts);
    cJSON *ap = cJSON_AddObjectToObject(rc, "rescue_ap");
    if (ap) {
        cJSON_AddBoolToObject(ap, "on", i->ap_on);
        cJSON_AddStringToObject(ap, "reason", pl_ap_reason_name(i->ap_reason));
        cJSON_AddStringToObject(ap, "ssid", i->ap_ssid);
        cJSON_AddStringToObject(ap, "password", i->ap_psk);
        cJSON_AddNumberToObject(ap, "clients", i->ap_clients);
        cJSON_AddNumberToObject(ap, "off_in_s", i->ap_off_in_s);
    }
    memset(i, 0, sizeof(*i));
    free(i);
}

static esp_err_t h_status(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    cJSON *doc = cJSON_CreateObject();
    if (!doc) return pl_web_send_json(req, "500 Internal Server Error", NULL);
    cJSON *dev = cJSON_AddObjectToObject(doc, "device");
    if (dev) {
        pl_settings_t *s = malloc(sizeof(*s));
        if (s) {
            pl_settings_get(s);
            cJSON_AddStringToObject(dev, "hostname", s->device.hostname);
            memset(s, 0, sizeof(*s));
            free(s);
        }
        cJSON_AddStringToObject(dev, "board", pl_board_get()->name);
        cJSON_AddBoolToObject(dev, "ethernet", pl_board_get()->eth != NULL);
        cJSON_AddNumberToObject(dev, "uptime_s", (double)pl_web_now_s());
        pl_time_info_t t;
        pl_time_get(&t);
        if (t.set) cJSON_AddNumberToObject(dev, "time_ms", (double)t.now_ms);
        else cJSON_AddNullToObject(dev, "time_ms");
        if (t.synced) cJSON_AddNumberToObject(dev, "time_synced_ago_s", t.synced_ago_s);
        else cJSON_AddNullToObject(dev, "time_synced_ago_s");
        cJSON_AddStringToObject(dev, "reset_reason", pl_diag_reset_reason_name(esp_reset_reason()));
        cJSON_AddNumberToObject(dev, "heap_internal_free", (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(dev, "heap_internal_min",
                                (double)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(dev, "heap_internal_largest",
                                (double)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(dev, "heap_psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        cJSON_AddNumberToObject(dev, "forwarding_guard_drops", (double)pl_fwd_guard_drops());
        cJSON_AddStringToObject(dev, "connection", pl_web_class_name(r.cls));
    }
    add_firmware(doc);
    add_tailscale(doc);
    add_uplink(doc);
    add_recovery(doc);
    return pl_web_send_json(req, "200 OK", doc);
}

/* ---- settings ---- */

static esp_err_t h_settings_get(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    return pl_web_send_json(req, "200 OK", pl_settings_export(false));
}

/* Shared tail of PATCH and import. */
static esp_err_t send_apply_result(httpd_req_t *req, esp_err_t err, const pl_errors_t *e, const pl_apply_result_t *res) {
    if (err == ESP_ERR_INVALID_ARG) return pl_web_send_errors(req, e);
    if (err == ESP_ERR_INVALID_STATE) {
        return pl_web_send_error(req, "409 Conflict",
                                 "another change is still on trial: wait until it is kept or undone");
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Saving settings: %s", esp_err_to_name(err));
        return pl_web_send_error(req, "500 Internal Server Error", "couldn't save the settings");
    }
    cJSON *doc = cJSON_CreateObject();
    if (doc) {
        cJSON_AddBoolToObject(doc, "applied", res->changes != 0);
        cJSON *c = changes_json(res->changes);
        if (c) cJSON_AddItemToObject(doc, "changes", c);
        if (res->revert_in_s) {
            cJSON_AddNumberToObject(doc, "revert_in_s", res->revert_in_s);
            cJSON_AddBoolToObject(doc, "needs_confirm", res->needs_confirm);
        }
    }
    return pl_web_send_json(req, "200 OK", doc);
}

static esp_err_t h_settings_patch(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *patch = pl_web_read_json(req, BODY_MAX);
    if (!patch) return ESP_OK;
    pl_errors_t *e = calloc(1, sizeof(*e));
    pl_apply_result_t res;
    esp_err_t err = e ? pl_recovery_apply(patch, false, PL_APPLY_REMOTE, e, &res) : ESP_ERR_NO_MEM;
    cJSON_Delete(patch);
    if (err == ESP_OK && res.changes) ESP_LOGI(TAG, "Settings changed over the web (%s)", pl_web_class_name(r.cls));
    esp_err_t ret = send_apply_result(req, err, e, &res);
    free(e);
    return ret;
}

static esp_err_t h_settings_export(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 512);
    if (!body) return ESP_OK;
    bool secrets = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "include_secrets"));
    bool ok = !secrets || pl_web_password_verify(json_str(body, "password"));
    wipe_strings(body);
    cJSON_Delete(body);
    if (!ok) return pl_web_send_error(req, "403 Forbidden", "exporting secrets needs the admin password");
    if (secrets) ESP_LOGI(TAG, "Settings exported with secrets");
    return pl_web_send_json(req, "200 OK", pl_settings_export(secrets));
}

static esp_err_t h_settings_import(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *doc = pl_web_read_json(req, BODY_MAX);
    if (!doc) return ESP_OK;
    pl_errors_t *e = calloc(1, sizeof(*e));
    pl_apply_result_t res;
    esp_err_t err = e ? pl_recovery_apply(doc, true, PL_APPLY_REMOTE, e, &res) : ESP_ERR_NO_MEM;
    cJSON_Delete(doc);
    if (err == ESP_OK) ESP_LOGI(TAG, "Settings imported over the web");
    esp_err_t ret = send_apply_result(req, err, e, &res);
    free(e);
    return ret;
}

static esp_err_t h_settings_confirm(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    if (pl_recovery_confirm() != ESP_OK) return pl_web_send_error(req, "404 Not Found", "nothing to confirm");
    ESP_LOGI(TAG, "Change confirmed over the web (%s)", pl_web_class_name(r.cls));
    return pl_web_send_ok(req);
}

static esp_err_t h_settings_revert(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    if (pl_recovery_revert_now() != ESP_OK) return pl_web_send_error(req, "404 Not Found", "no change is on trial");
    return pl_web_send_ok(req);       /* the device restarts shortly */
}

static esp_err_t h_settings_restore_reverted(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    pl_errors_t *e = calloc(1, sizeof(*e));
    pl_apply_result_t res;
    esp_err_t err = e ? pl_recovery_restore_reverted(e, &res) : ESP_ERR_NO_MEM;
    esp_err_t ret = err == ESP_ERR_NOT_FOUND ? pl_web_send_error(req, "404 Not Found", "nothing was reverted")
                                             : send_apply_result(req, err, e, &res);
    free(e);
    return ret;
}

/* Safe mode: {"from": "cur" | "lkg" | "revfrom"} */
static esp_err_t h_recovery_restore(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 256);
    if (!body) return ESP_OK;
    const char *from = json_str(body, "from");
    esp_err_t err = pl_recovery_restore(from ? from : "");
    cJSON_Delete(body);
    if (err == ESP_ERR_INVALID_ARG) return pl_web_send_error(req, "422 Unprocessable Entity", "from: cur, lkg or revfrom");
    if (err == ESP_ERR_NOT_FOUND) return pl_web_send_error(req, "404 Not Found", "no such stored settings");
    if (err != ESP_OK) return pl_web_send_error(req, "422 Unprocessable Entity", "those settings can't be used");
    return pl_web_send_ok(req);
}

static esp_err_t h_rescue_ap(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 128);
    if (!body) return ESP_OK;
    cJSON *on = cJSON_GetObjectItemCaseSensitive(body, "on");
    bool valid = cJSON_IsBool(on), want = cJSON_IsTrue(on);
    cJSON_Delete(body);
    if (!valid) return pl_web_send_error(req, "422 Unprocessable Entity", "send {\"on\": true or false}");
    ESP_LOGI(TAG, "Rescue access point %s over the web", want ? "requested" : "turned off");
    pl_recovery_rescue_ap(want);
    return pl_web_send_ok(req);
}

/* ---- first setup (on the rescue AP; no session while unprovisioned) ---- */

static esp_err_t h_setup(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH | PL_EP_SETUP, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    if (!pl_web_setup_open()) {
        return pl_web_send_error(req, "409 Conflict", "already set up: change settings from the normal pages");
    }
    cJSON *body = pl_web_read_json(req, 1024);
    if (!body) return ESP_OK;
    const char *ssid = json_str(body, "ssid"), *wpw = json_str(body, "password");
    const char *key = json_str(body, "auth_key"), *host = json_str(body, "hostname");
    const char *admin = json_str(body, "admin_password");
    esp_err_t ret;
    if (!admin || strlen(admin) < 10) {
        ret = pl_web_send_error(req, "422 Unprocessable Entity", "choose an admin password of at least 10 characters");
    } else {
        cJSON *patch = cJSON_CreateObject();
        cJSON *wifi = cJSON_AddObjectToObject(patch, "wifi");
        cJSON *nets = wifi ? cJSON_AddArrayToObject(wifi, "networks") : NULL;
        cJSON *net = cJSON_CreateObject();
        if (net) {
            cJSON_AddStringToObject(net, "ssid", ssid ? ssid : "");
            cJSON_AddStringToObject(net, "password", wpw ? wpw : "");
            cJSON_AddItemToArray(nets, net);
        }
        if (key && *key) cJSON_AddStringToObject(cJSON_AddObjectToObject(patch, "tailscale"), "auth_key", key);
        if (host && *host) cJSON_AddStringToObject(cJSON_AddObjectToObject(patch, "device"), "hostname", host);
        pl_errors_t *e = calloc(1, sizeof(*e));
        pl_apply_result_t res;
        esp_err_t err = (patch && e) ? pl_recovery_apply(patch, false, PL_APPLY_LOCAL, e, &res) : ESP_ERR_NO_MEM;
        wipe_strings(patch);
        cJSON_Delete(patch);
        if (err == ESP_OK) {
            err = pl_web_password_set(admin, -1);
            if (err != ESP_OK) ESP_LOGE(TAG, "Setup: admin password not set: %s", esp_err_to_name(err));
            ESP_LOGI(TAG, "Set up over the rescue access point");
            ret = err == ESP_OK ? pl_web_send_ok(req)
                                : pl_web_send_error(req, "422 Unprocessable Entity",
                                                    "WiFi saved, but the admin password needs 10 to 64 characters");
        } else {
            ret = send_apply_result(req, err, e, &res);
        }
        free(e);
    }
    wipe_strings(body);
    cJSON_Delete(body);
    return ret;
}

/* ---- password ---- */

static esp_err_t h_password(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 512);
    if (!body) return ESP_OK;
    const char *old = json_str(body, "old"), *nw = json_str(body, "new");
    esp_err_t ret;
    if (!pl_web_password_verify(old)) {
        ret = pl_web_send_error(req, "403 Forbidden", "the current password is wrong");
    } else {
        esp_err_t err = pl_web_password_set(nw, r.session);
        if (err == ESP_ERR_INVALID_ARG) {
            ret = pl_web_send_error(req, "422 Unprocessable Entity",
                                    "the new password needs 10 to 64 characters, no control characters");
        } else if (err != ESP_OK) {
            ret = pl_web_send_error(req, "500 Internal Server Error", "couldn't save the password");
        } else {
            ESP_LOGI(TAG, "Admin password changed; other sessions ended");
            ret = pl_web_send_ok(req);
        }
    }
    wipe_strings(body);
    cJSON_Delete(body);
    return ret;
}

/* ---- WiFi scan ---- */

static esp_err_t h_wifi_scan(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH | PL_EP_SETUP, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    const int max = 32;
    pl_wifi_scan_entry_t *list = calloc(max, sizeof(*list));
    int n = list ? pl_uplink_wifi_scan(list, max) : -1;
    if (n < 0) {
        free(list);
        return pl_web_send_error(req, "503 Service Unavailable", "the radio is busy (connecting); try again shortly");
    }
    cJSON *doc = cJSON_CreateObject();
    cJSON *arr = doc ? cJSON_AddArrayToObject(doc, "networks") : NULL;
    for (int i = 0; arr && i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        if (!o) break;
        cJSON_AddStringToObject(o, "ssid", list[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", list[i].rssi);
        cJSON_AddNumberToObject(o, "channel", list[i].channel);
        cJSON_AddStringToObject(o, "auth", list[i].auth);
        cJSON_AddItemToArray(arr, o);
    }
    free(list);
    return pl_web_send_json(req, "200 OK", doc);
}

/* The DERP map's regions, for choosing a relay region by name. Empty until
 * Tailscale has connected once since the last start. */
static esp_err_t h_derp_regions(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    microlink_derp_region_info_t *rg = calloc(PL_DERP_REGIONS_MAX, sizeof(*rg));
    int n = rg ? pl_ts_get_derp_regions(rg, PL_DERP_REGIONS_MAX) : 0;
    cJSON *doc = cJSON_CreateObject();
    cJSON *arr = doc ? cJSON_AddArrayToObject(doc, "regions") : NULL;
    for (int i = 0; arr && i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        if (!o) break;
        cJSON_AddNumberToObject(o, "id", rg[i].id);
        cJSON_AddStringToObject(o, "code", rg[i].code);
        cJSON_AddStringToObject(o, "name", rg[i].name);
        cJSON_AddBoolToObject(o, "avoid", rg[i].avoid);
        cJSON_AddItemToArray(arr, o);
    }
    free(rg);
    return pl_web_send_json(req, "200 OK", doc);
}

/* ---- diagnostics ---- */

static esp_err_t h_ping(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 512);
    if (!body) return ESP_OK;
    const char *host = json_str(body, "host");
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(body, "count");
    int count = cJSON_IsNumber(c) ? c->valueint : 4;
    pl_diag_ping_t *res = calloc(1, sizeof(*res));
    if (!res) {
        cJSON_Delete(body);
        return pl_web_send_error(req, "500 Internal Server Error", "out of memory");
    }
    esp_err_t err = pl_diag_ping(host ? host : "", count, res);
    cJSON_Delete(body);
    cJSON *doc = cJSON_CreateObject();
    if (doc) {
        cJSON_AddStringToObject(doc, "addr", res->addr);
        if (err != ESP_OK) cJSON_AddStringToObject(doc, "error", res->error[0] ? res->error : "ping failed");
        cJSON_AddNumberToObject(doc, "sent", res->sent);
        cJSON_AddNumberToObject(doc, "received", res->received);
        cJSON *arr = cJSON_AddArrayToObject(doc, "rtt_ms");
        for (int i = 0; arr && i < res->sent && i < PL_DIAG_PING_MAX; i++) {
            cJSON_AddItemToArray(arr, res->rtt_ms[i] >= 0 ? cJSON_CreateNumber(res->rtt_ms[i]) : cJSON_CreateNull());
        }
    }
    free(res);
    return pl_web_send_json(req, err == ESP_ERR_INVALID_ARG ? "422 Unprocessable Entity" : "200 OK", doc);
}

static esp_err_t h_tcp(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 512);
    if (!body) return ESP_OK;
    const char *host = json_str(body, "host");
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(body, "port");
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(body, "timeout_ms");
    int port = cJSON_IsNumber(p) ? p->valueint : 0;
    int timeout = cJSON_IsNumber(t) ? t->valueint : 3000;
    pl_diag_tcp_t res;
    esp_err_t err = (port >= 1 && port <= 65535)
                        ? pl_diag_tcp(host ? host : "", (uint16_t)port, (uint32_t)(timeout > 0 ? timeout : 0), &res)
                        : ESP_ERR_INVALID_ARG;
    if (err == ESP_ERR_INVALID_ARG && !(port >= 1 && port <= 65535)) {
        memset(&res, 0, sizeof(res));
        snprintf(res.error, sizeof(res.error), "port must be 1-65535");
    }
    cJSON_Delete(body);
    cJSON *doc = cJSON_CreateObject();
    if (doc) {
        cJSON_AddStringToObject(doc, "addr", res.addr);
        cJSON_AddBoolToObject(doc, "ok", res.ok);
        cJSON_AddNumberToObject(doc, "ms", res.ms);
        if (!res.ok) {
            cJSON_AddNumberToObject(doc, "errno", res.err);
            cJSON_AddStringToObject(doc, "error", res.error);
        }
    }
    return pl_web_send_json(req, err == ESP_ERR_INVALID_ARG ? "422 Unprocessable Entity" : "200 OK", doc);
}

static void scan_json(void *ctx, const pl_mdns_scan_info_t *info, const pl_netbrowse_t *nb) {
    cJSON *doc = ctx;
    cJSON_AddBoolToObject(doc, "running", info->running);
    cJSON_AddNumberToObject(doc, "done", info->done);
    cJSON_AddNumberToObject(doc, "total", info->total);
    if (info->finished) cJSON_AddNumberToObject(doc, "age_s", info->age_s);
    else cJSON_AddNullToObject(doc, "age_s");
    cJSON_AddBoolToObject(doc, "truncated", nb && nb->truncated);
    cJSON *arr = cJSON_AddArrayToObject(doc, "devices");
    for (int i = 0; arr && nb && i < nb->count; i++) {
        const pl_nb_host_t *h = &nb->hosts[i];
        cJSON *o = cJSON_CreateObject();
        if (!o) return;
        cJSON_AddItemToArray(arr, o);
        cJSON_AddStringToObject(o, "name", h->name);
        add_ipv4(o, "ipv4", h->ipv4);
        char ip6[40];
        if (h->has_ipv6) {
            ipv6_str(h->ipv6, ip6);
            cJSON_AddStringToObject(o, "ipv6", ip6);
        } else {
            cJSON_AddNullToObject(o, "ipv6");
        }
        cJSON *svcs = cJSON_AddArrayToObject(o, "services");
        for (int k = 0; svcs && k < h->service_count; k++) {
            cJSON *s = cJSON_CreateObject();
            if (!s) return;
            cJSON_AddItemToArray(svcs, s);
            cJSON_AddStringToObject(s, "type", h->services[k].type);
            cJSON_AddStringToObject(s, "name", h->services[k].name);
            cJSON_AddNumberToObject(s, "port", h->services[k].port);
        }
    }
}

static esp_err_t send_scan(httpd_req_t *req) {
    cJSON *doc = cJSON_CreateObject();
    if (doc) pl_mdns_scan_read(scan_json, doc);
    return pl_web_send_json(req, "200 OK", doc);
}

static esp_err_t h_network_get(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    return send_scan(req);
}

static esp_err_t h_network_scan(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 256);
    if (!body) return ESP_OK;
    cJSON_Delete(body);
    esp_err_t err = pl_mdns_scan_start();
    if (err == ESP_ERR_INVALID_STATE) return pl_web_send_error(req, "409 Conflict", "the device isn't connected to a network");
    if (err != ESP_OK) return pl_web_send_error(req, "500 Internal Server Error", "out of memory");
    return send_scan(req);
}

typedef struct {
    cJSON *arr;
    uint32_t last;
    int n, max;
} logs_ctx_t;

static bool add_line(void *ctx, uint32_t seq, uint64_t up_ms, const char *text) {
    logs_ctx_t *c = ctx;
    cJSON *pair = cJSON_CreateArray();      /* [seq, text, uptime in ms] */
    if (!pair) return false;
    cJSON_AddItemToArray(pair, cJSON_CreateNumber(seq));
    cJSON_AddItemToArray(pair, cJSON_CreateString(text));
    cJSON_AddItemToArray(pair, cJSON_CreateNumber((double)up_ms));
    cJSON_AddItemToArray(c->arr, pair);
    c->last = seq;
    return ++c->n < c->max;
}

static esp_err_t h_logs(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    uint32_t after = 0;
    char q[48], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
        httpd_query_key_value(q, "after", v, sizeof(v)) == ESP_OK) {
        after = (uint32_t)strtoul(v, NULL, 10);
    }
    cJSON *doc = cJSON_CreateObject();
    logs_ctx_t c = { .arr = doc ? cJSON_AddArrayToObject(doc, "lines") : NULL, .last = after, .max = 300 };
    if (c.arr) pl_diag_log_read(after, add_line, &c);
    if (doc) {
        cJSON_AddNumberToObject(doc, "next", c.last);
        cJSON_AddBoolToObject(doc, "more", c.n >= c.max);
        pl_time_info_t t;
        pl_time_get(&t);
        if (t.set) cJSON_AddNumberToObject(doc, "boot_ms", (double)t.boot_ms);
        else cJSON_AddNullToObject(doc, "boot_ms");
    }
    return pl_web_send_json(req, "200 OK", doc);
}

static esp_err_t h_coredump_info(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    pl_diag_coredump_info_t *i = calloc(1, sizeof(*i));
    cJSON *doc = cJSON_CreateObject();
    if (i && doc) {
        pl_diag_coredump_info(i);
        cJSON_AddBoolToObject(doc, "present", i->present);
        if (i->present) {
            cJSON_AddNumberToObject(doc, "size", (double)i->size);
            cJSON_AddStringToObject(doc, "task", i->task);
            char b[12];
            snprintf(b, sizeof(b), "0x%08" PRIx32, i->pc);
            cJSON_AddStringToObject(doc, "pc", b);
            cJSON *bt = cJSON_AddArrayToObject(doc, "backtrace");
            for (int k = 0; bt && k < i->backtrace_depth; k++) {
                snprintf(b, sizeof(b), "0x%08" PRIx32, i->backtrace[k]);
                cJSON_AddItemToArray(bt, cJSON_CreateString(b));
            }
            cJSON_AddBoolToObject(doc, "backtrace_corrupted", i->backtrace_corrupted);
            cJSON_AddStringToObject(doc, "app_sha256", i->app_sha256);
            cJSON_AddStringToObject(doc, "reason", i->reason);
        }
    }
    free(i);
    return pl_web_send_json(req, "200 OK", doc);
}

static esp_err_t h_coredump_get(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    pl_diag_coredump_info_t *i = calloc(1, sizeof(*i));
    if (!i) return pl_web_send_error(req, "500 Internal Server Error", "out of memory");
    pl_diag_coredump_info(i);
    size_t total = i->present ? i->size : 0;
    free(i);
    if (!total) return pl_web_send_error(req, "404 Not Found", "no coredump stored");
    const size_t chunk = 2048;
    char *buf = malloc(chunk);
    if (!buf) return pl_web_send_error(req, "500 Internal Server Error", "out of memory");
    pl_web_common_headers(req);
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"pilotlight-coredump.bin\"");
    esp_err_t err = ESP_OK;
    for (size_t off = 0; err == ESP_OK && off < total; off += chunk) {
        size_t n = total - off < chunk ? total - off : chunk;
        err = pl_diag_coredump_read(off, buf, n);
        if (err == ESP_OK) err = httpd_resp_send_chunk(req, buf, (ssize_t)n);
    }
    free(buf);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t h_coredump_delete(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    esp_err_t err = pl_diag_coredump_erase();
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        return pl_web_send_error(req, "500 Internal Server Error", "couldn't erase the coredump");
    }
    ESP_LOGI(TAG, "Coredump erased");
    return pl_web_send_ok(req);
}

/* ---- firmware ---- */

static esp_err_t h_ota_get(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    return pl_web_send_json(req, "200 OK", ota_json());
}

static esp_err_t h_ota_post(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_BINARY, &r) != ESP_OK) return ESP_OK;
    char q[32], v[4];
    bool force = httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
                 httpd_query_key_value(q, "force", v, sizeof(v)) == ESP_OK && strcmp(v, "1") == 0;
    char err[128] = "";
    pl_ota_upload_t *u = NULL;
    esp_err_t e = pl_ota_upload_begin(req->content_len, force, &u, err, sizeof(err));
    if (e != ESP_OK) {
        httpd_resp_set_hdr(req, "Connection", "close");
        return pl_web_send_error(req, e == ESP_ERR_INVALID_STATE  ? "409 Conflict"
                                      : e == ESP_ERR_INVALID_SIZE ? "413 Payload Too Large"
                                                                  : "500 Internal Server Error", err);
    }
    ESP_LOGI(TAG, "Firmware upload started over the web (%s)", pl_web_class_name(r.cls));
    const size_t chunk = 4096;
    char *buf = malloc(chunk);
    size_t left = req->content_len;
    int timeouts = 0;
    while (buf && left > 0 && e == ESP_OK) {
        int n = httpd_req_recv(req, buf, left < chunk ? left : chunk);
        /* httpd serves one request at a time: a stalled upload holds up the
         * whole web server, so give up after 20 s of silence */
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 2) continue;
        if (n <= 0) {
            free(buf);
            pl_ota_upload_abort(u);
            return ESP_FAIL;                                              /* the client went away */
        }
        timeouts = 0;
        e = pl_ota_upload_write(u, buf, (size_t)n, err, sizeof(err));
        left -= (size_t)n;
    }
    free(buf);
    if (e != ESP_OK || left) {
        pl_ota_upload_abort(u);
        httpd_resp_set_hdr(req, "Connection", "close");
        return pl_web_send_error(req, "422 Unprocessable Entity", err[0] ? err : "out of memory");
    }
    char version[33] = "";
    e = pl_ota_upload_finish(u, version, err, sizeof(err));
    if (e != ESP_OK) return pl_web_send_error(req, "422 Unprocessable Entity", err);
    cJSON *doc = cJSON_CreateObject();
    if (doc) {
        cJSON_AddBoolToObject(doc, "ok", true);
        cJSON_AddStringToObject(doc, "version", version);
        cJSON_AddBoolToObject(doc, "restarting", true);
    }
    esp_err_t ret = pl_web_send_json(req, "200 OK", doc);
    char why[64];
    snprintf(why, sizeof(why), "into new firmware %s", version);
    pl_recovery_restart(why, 1000);
    return ret;
}

/* ---- system ---- */

static esp_err_t h_reboot(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    esp_err_t err = pl_web_send_ok(req);
    pl_recovery_restart("requested over the web", 500);
    return err;
}

static esp_err_t h_factory_reset(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, PL_EP_AUTH, PL_BODY_JSON, &r) != ESP_OK) return ESP_OK;
    cJSON *body = pl_web_read_json(req, 256);
    if (!body) return ESP_OK;
    const char *c = json_str(body, "confirm");
    bool confirmed = c && strcmp(c, "factory-reset") == 0;
    cJSON_Delete(body);
    if (!confirmed) return pl_web_send_error(req, "422 Unprocessable Entity", "send {\"confirm\":\"factory-reset\"}");
    esp_err_t err = pl_web_send_ok(req);
    pl_recovery_factory_reset("requested over the web");
    return err;
}

/* ---- registration ---- */

esp_err_t pl_web_api_register(httpd_handle_t h) {
    static const httpd_uri_t uris[] = {
        { .uri = "/api/health", .method = HTTP_GET, .handler = h_health },
        { .uri = "/api/login", .method = HTTP_POST, .handler = h_login },
        { .uri = "/api/logout", .method = HTTP_POST, .handler = h_logout },
        { .uri = "/api/status", .method = HTTP_GET, .handler = h_status },
        { .uri = "/api/settings", .method = HTTP_GET, .handler = h_settings_get },
        { .uri = "/api/settings", .method = HTTP_PATCH, .handler = h_settings_patch },
        { .uri = "/api/settings/export", .method = HTTP_POST, .handler = h_settings_export },
        { .uri = "/api/settings/import", .method = HTTP_POST, .handler = h_settings_import },
        { .uri = "/api/first-password", .method = HTTP_POST, .handler = h_first_password },
        { .uri = "/api/password", .method = HTTP_POST, .handler = h_password },
        { .uri = "/api/wifi/scan", .method = HTTP_GET, .handler = h_wifi_scan },
        { .uri = "/api/derp-regions", .method = HTTP_GET, .handler = h_derp_regions },
        { .uri = "/api/diag/ping", .method = HTTP_POST, .handler = h_ping },
        { .uri = "/api/diag/tcp", .method = HTTP_POST, .handler = h_tcp },
        { .uri = "/api/diag/network", .method = HTTP_GET, .handler = h_network_get },
        { .uri = "/api/diag/network", .method = HTTP_POST, .handler = h_network_scan },
        { .uri = "/api/logs", .method = HTTP_GET, .handler = h_logs },
        { .uri = "/api/coredump/info", .method = HTTP_GET, .handler = h_coredump_info },
        { .uri = "/api/coredump", .method = HTTP_GET, .handler = h_coredump_get },
        { .uri = "/api/coredump", .method = HTTP_DELETE, .handler = h_coredump_delete },
        { .uri = "/api/ota", .method = HTTP_GET, .handler = h_ota_get },
        { .uri = "/api/ota", .method = HTTP_POST, .handler = h_ota_post },
        { .uri = "/api/settings/confirm", .method = HTTP_POST, .handler = h_settings_confirm },
        { .uri = "/api/settings/revert", .method = HTTP_POST, .handler = h_settings_revert },
        { .uri = "/api/settings/restore-reverted", .method = HTTP_POST, .handler = h_settings_restore_reverted },
        { .uri = "/api/recovery/restore", .method = HTTP_POST, .handler = h_recovery_restore },
        { .uri = "/api/rescue-ap", .method = HTTP_POST, .handler = h_rescue_ap },
        { .uri = "/api/setup", .method = HTTP_POST, .handler = h_setup },
        { .uri = "/api/reboot", .method = HTTP_POST, .handler = h_reboot },
        { .uri = "/api/factory-reset", .method = HTTP_POST, .handler = h_factory_reset },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(h, &uris[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
