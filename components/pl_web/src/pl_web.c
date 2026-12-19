/*
 * Web server core (docs/DESIGN.md 6.1, 6.2): one esp_http_server instance
 * on [::]:80. Each connection is classified by the local address it arrived
 * on before any HTTP parsing, and refused if that interface isn't allowed;
 * each request then runs the checks of 5.2 in order (interface again,
 * Host, CSRF, session). Static UI files come gzipped from flash.
 */
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "pl_settings.h"
#include "pl_ts.h"
#include "pl_uplink.h"
#include "pl_web.h"
#include "pl_web_assets.h"
#include "pl_web_internal.h"

static const char *TAG = "pl_web";

#define MAX_SOCKETS 5        /* lwIP has 16; MicroLink needs several */

static httpd_handle_t s_server;

uint32_t pl_web_now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

const char *pl_web_class_name(pl_web_class_t c) {
    switch (c) {
    case PL_WEB_LOOPBACK: return "loopback";
    case PL_WEB_LAN:      return "lan";
    case PL_WEB_TAILNET:  return "tailnet";
    case PL_WEB_RESCUE:   return "rescue";
    default:              return "none";
    }
}

/* ---- addresses and interface classes ---- */

static bool sockaddr_to_ip(const struct sockaddr_storage *ss, pl_ipaddr_t *out) {
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)ss;
        *out = pl_ipaddr_v4(ntohl(s4->sin_addr.s_addr));
        return true;
    }
    if (ss->ss_family == AF_INET6) {
        /* IPv4 clients of the dual-stack socket appear as ::ffff:a.b.c.d */
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)ss;
        pl_ipaddr_t v6 = pl_ipaddr_v6(s6->sin6_addr.s6_addr);
        *out = pl_ipaddr_normalize(&v6);
        return true;
    }
    return false;
}

static bool sock_addrs(int fd, pl_ipaddr_t *local, pl_ipaddr_t *peer) {
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    if (getsockname(fd, (struct sockaddr *)&ss, &len) != 0 || !sockaddr_to_ip(&ss, local)) return false;
    if (!peer) return true;
    len = sizeof(ss);
    return getpeername(fd, (struct sockaddr *)&ss, &len) == 0 && sockaddr_to_ip(&ss, peer);
}

/* Which of our interfaces a local address belongs to, if it's allowed now. */
static pl_web_class_t classify(const pl_ipaddr_t *local) {
    if (pl_ipaddr_is_loopback(local)) return PL_WEB_LOOPBACK;
    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) return PL_WEB_NONE;
    pl_settings_get(s);
    bool lan_ok = s->web.lan, tailnet_ok = s->web.tailnet;
    memset(s, 0, sizeof(*s));
    free(s);

    pl_web_class_t cls = PL_WEB_NONE;
    pl_ts_status_t *ts = malloc(sizeof(*ts));
    if (ts) {
        pl_ts_get_status(ts);
        if (ts->vpn_ip) {
            pl_ipaddr_t a = pl_ipaddr_v4(ts->vpn_ip);
            if (pl_ipaddr_equal(&a, local)) cls = PL_WEB_TAILNET;
        }
        if (ts->has_ip6) {
            pl_ipaddr_t a = pl_ipaddr_v6(ts->vpn_ip6);
            if (pl_ipaddr_equal(&a, local)) cls = PL_WEB_TAILNET;
        }
        free(ts);
    }
    uint32_t ap = pl_uplink_wifi_ap_ip();
    if (cls == PL_WEB_NONE && ap) {
        pl_ipaddr_t a = pl_ipaddr_v4(ap);
        if (pl_ipaddr_equal(&a, local)) return PL_WEB_RESCUE;     /* always allowed while the AP is on */
    }
    if (cls == PL_WEB_NONE) {
        /* any uplink that is up, active or standby (both are on the LAN side) */
        pl_uplink_info_t *ups = malloc(2 * sizeof(*ups));
        int n = ups ? pl_uplink_get_all(ups, 2) : 0;
        for (int u = 0; u < n && cls == PL_WEB_NONE; u++) {
            const pl_uplink_info_t *info = &ups[u];
            if (!info->up) continue;
            pl_ipaddr_t a = pl_ipaddr_v4(info->ipv4);
            if (info->ipv4 && pl_ipaddr_equal(&a, local)) cls = PL_WEB_LAN;
            for (int i = 0; cls == PL_WEB_NONE && i < info->ipv6_count; i++) {
                pl_ipaddr_t b = pl_ipaddr_v6((const uint8_t *)info->ipv6[i].addr);
                if (pl_ipaddr_equal(&b, local)) cls = PL_WEB_LAN;
            }
        }
        free(ups);
    }
    if (cls == PL_WEB_TAILNET && !tailnet_ok) return PL_WEB_NONE;
    if (cls == PL_WEB_LAN && !lan_ok) return PL_WEB_NONE;
    return cls;
}

/* Before any HTTP parsing: unknown or disallowed interfaces get nothing. */
static esp_err_t on_open(httpd_handle_t hd, int fd) {
    (void)hd;
    pl_ipaddr_t local;
    if (!sock_addrs(fd, &local, NULL) || classify(&local) == PL_WEB_NONE) {
        ESP_LOGD(TAG, "Refused a connection on fd %d", fd);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* ---- responses ---- */

void pl_web_common_headers(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
}

esp_err_t pl_web_send_json(httpd_req_t *req, const char *status, cJSON *doc) {
    char *text = doc ? cJSON_PrintUnformatted(doc) : NULL;
    cJSON_Delete(doc);
    if (!text) {
        status = "500 Internal Server Error";
        text = strdup("{\"error\":\"out of memory\"}");
        if (!text) return httpd_resp_send_500(req);
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    pl_web_common_headers(req);
    esp_err_t err = httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
    free(text);
    return err;
}

esp_err_t pl_web_send_error(httpd_req_t *req, const char *status, const char *msg) {
    cJSON *doc = cJSON_CreateObject();
    if (doc) cJSON_AddStringToObject(doc, "error", msg);
    return pl_web_send_json(req, status, doc);
}

esp_err_t pl_web_send_errors(httpd_req_t *req, const pl_errors_t *e) {
    cJSON *doc = cJSON_CreateObject();
    cJSON *arr = doc ? cJSON_AddArrayToObject(doc, "errors") : NULL;
    for (int i = 0; arr && i < e->count; i++) {
        cJSON *it = cJSON_CreateObject();
        if (!it) break;
        cJSON_AddStringToObject(it, "path", e->items[i].path);
        cJSON_AddStringToObject(it, "message", e->items[i].msg);
        cJSON_AddItemToArray(arr, it);
    }
    if (doc && e->truncated) cJSON_AddBoolToObject(doc, "truncated", true);
    return pl_web_send_json(req, "422 Unprocessable Entity", doc);
}

esp_err_t pl_web_send_ok(httpd_req_t *req) {
    cJSON *doc = cJSON_CreateObject();
    if (doc) cJSON_AddBoolToObject(doc, "ok", true);
    return pl_web_send_json(req, "200 OK", doc);
}

cJSON *pl_web_read_json(httpd_req_t *req, size_t max) {
    if (req->content_len == 0) {
        cJSON *empty = cJSON_CreateObject();
        if (!empty) pl_web_send_error(req, "500 Internal Server Error", "out of memory");
        return empty;
    }
    if (req->content_len > max) {
        pl_web_send_error(req, "413 Payload Too Large", "request body too large");
        return NULL;
    }
    char *buf = malloc(req->content_len + 1);
    if (!buf) {
        pl_web_send_error(req, "500 Internal Server Error", "out of memory");
        return NULL;
    }
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, buf + got, req->content_len - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) {
            free(buf);
            return NULL;            /* connection gone: nothing to answer */
        }
        got += (size_t)n;
    }
    buf[got] = '\0';
    cJSON *doc = cJSON_ParseWithLength(buf, got);
    memset(buf, 0, got);           /* may hold passwords */
    free(buf);
    if (!doc || !cJSON_IsObject(doc)) {
        cJSON_Delete(doc);
        pl_web_send_error(req, "400 Bad Request", "body must be a JSON object");
        return NULL;
    }
    return doc;
}

/* ---- the checks of DESIGN 6.2 ---- */

static char *get_hdr(httpd_req_t *req, const char *name, size_t max) {
    size_t n = httpd_req_get_hdr_value_len(req, name);
    if (n == 0 || n > max) return NULL;
    char *v = malloc(n + 1);
    if (v && httpd_req_get_hdr_value_str(req, name, v, n + 1) != ESP_OK) {
        free(v);
        v = NULL;
    }
    return v;
}

static bool host_ok(httpd_req_t *req, const pl_ipaddr_t *local) {
    char *host = get_hdr(req, "Host", PL_HOST_HEADER_MAX);
    if (!host) return false;
    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) {
        free(host);
        return false;
    }
    pl_settings_get(s);
    char local_name[PL_HOSTNAME_MAX + 8];
    snprintf(local_name, sizeof(local_name), "%s.local", s->device.hostname);
    /* The tailnet's name for the device (MagicDNS), which may differ from
     * the hostname setting (e.g. "-1" added for a duplicate): the full name
     * and its first label, which MagicDNS also resolves. */
    char dns[128], short_dns[64] = "";
    if (pl_ts_get_dns_name(dns, sizeof(dns))) {
        size_t l = strcspn(dns, ".");
        if (dns[l] == '.' && l < sizeof(short_dns)) {
            memcpy(short_dns, dns, l);
            short_dns[l] = '\0';
        }
    }
    const char *names[4 + PL_EXTRA_HOSTS_MAX];
    size_t n = 0;
    names[n++] = s->device.hostname;
    names[n++] = local_name;
    if (dns[0]) names[n++] = dns;
    if (short_dns[0]) names[n++] = short_dns;
    for (int i = 0; i < s->web.extra_host_count && i < PL_EXTRA_HOSTS_MAX; i++) names[n++] = s->web.extra_hosts[i];
    bool ok = pl_host_check(host, local, names, n);
    if (!ok) ESP_LOGW(TAG, "Refused Host \"%.64s\"", host);
    memset(s, 0, sizeof(*s));
    free(s);
    free(host);
    return ok;
}

esp_err_t pl_web_begin(httpd_req_t *req, unsigned flags, pl_body_kind_t body, pl_web_req_t *r) {
    memset(r, 0, sizeof(*r));
    r->session = -1;
    if (!sock_addrs(httpd_req_to_sockfd(req), &r->local, &r->peer)) {
        pl_web_send_error(req, "500 Internal Server Error", "no socket address");
        return ESP_FAIL;
    }
    /* 1. interface, again: addresses and settings change during keep-alive */
    r->cls = classify(&r->local);
    if (r->cls == PL_WEB_NONE || (r->cls == PL_WEB_LOOPBACK && !(flags & PL_EP_LOOPBACK))) {
        httpd_resp_set_hdr(req, "Connection", "close");
        pl_web_send_error(req, "403 Forbidden", "not available on this interface");
        return ESP_FAIL;
    }
    /* 2. Host header (DNS rebinding) */
    if (!host_ok(req, &r->local)) {
        if (r->cls == PL_WEB_RESCUE && req->method == HTTP_GET && strncmp(req->uri, "/api/", 5) != 0) {
            /* captive portal: a phone checking for internet access lands on the setup page */
            char loc[40];
            snprintf(loc, sizeof(loc), "http://%u.%u.%u.%u/", r->local.a[0], r->local.a[1], r->local.a[2], r->local.a[3]);
            httpd_resp_set_status(req, "302 Found");
            httpd_resp_set_hdr(req, "Location", loc);
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            httpd_resp_send(req, NULL, 0);
            return ESP_FAIL;
        }
        pl_web_send_error(req, "421 Misdirected Request",
                          "unknown Host: use the device's address or hostname (or add the name under Web access)");
        return ESP_FAIL;
    }
    /* 3./4. CSRF rule, then the session */
    const char *method = http_method_str((enum http_method)req->method);
    char *xpl = get_hdr(req, "X-PilotLight", 8);
    char *ct = get_hdr(req, "Content-Type", 128);
    const char *why = pl_csrf_check(method, xpl, ct, req->content_len, body);
    free(xpl);
    free(ct);
    if (why) {
        pl_web_send_error(req, "403 Forbidden", why);
        return ESP_FAIL;
    }
    bool setup_open = (flags & PL_EP_SETUP) && r->cls == PL_WEB_RESCUE && pl_web_setup_open();
    if ((flags & PL_EP_AUTH) && !setup_open) {
        char *auth = get_hdr(req, "Authorization", 64);
        bool ok = auth && pl_session_bearer(auth, r->token) && pl_web_session_check(r->token, &r->session);
        free(auth);
        if (!ok) {
            pl_web_send_error(req, "401 Unauthorized", "log in first");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

/* ---- static files ---- */

static esp_err_t static_handler(httpd_req_t *req) {
    pl_web_req_t r;
    if (pl_web_begin(req, 0, PL_BODY_NONE, &r) != ESP_OK) return ESP_OK;
    char path[64];
    size_t n = strcspn(req->uri, "?#");
    if (n >= sizeof(path)) n = sizeof(path) - 1;
    memcpy(path, req->uri, n);
    path[n] = '\0';
    if (strcmp(path, "/") == 0) strcpy(path, "/index.html");
    const pl_web_asset_t *a = NULL;
    for (size_t i = 0; i < pl_web_asset_count; i++) {
        if (strcmp(pl_web_assets[i].path, path) == 0) a = &pl_web_assets[i];
    }
    if (!a) {
        if (strncmp(path, "/api/", 5) == 0) return pl_web_send_error(req, "404 Not Found", "no such endpoint");
        pl_web_common_headers(req);
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "Not found", HTTPD_RESP_USE_STRLEN);
    }
    pl_web_common_headers(req);
    /* revalidate every time: cheap, and a firmware update changes the UI */
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "ETag", a->etag);
    char inm[24];
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm, sizeof(inm)) == ESP_OK && strcmp(inm, a->etag) == 0) {
        httpd_resp_set_status(req, "304 Not Modified");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_type(req, a->mime);
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, (const char *)a->gz, (ssize_t)a->gz_len);
}

esp_err_t pl_web_start(void) {
    if (s_server) return ESP_ERR_INVALID_STATE;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.stack_size = 8192;
    cfg.max_open_sockets = MAX_SOCKETS;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 40;
    cfg.max_resp_headers = 12;
    cfg.recv_wait_timeout = 10;
    cfg.send_wait_timeout = 10;
    cfg.open_fn = on_open;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server failed to start: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    err = pl_web_api_register(s_server);
    /* last: the catch-all for static files */
    httpd_uri_t st = { .uri = "/*", .method = HTTP_GET, .handler = static_handler };
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &st);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Registering handlers: %s", esp_err_to_name(err));
        httpd_stop(s_server);
        s_server = NULL;
        return err;
    }
    ESP_LOGI(TAG, "Web server listening on port 80");
    return ESP_OK;
}
