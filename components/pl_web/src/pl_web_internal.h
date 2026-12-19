/* pl_web internals shared by the server core, auth and API files. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_http_server.h"
#include "pl_errors.h"
#include "pl_ipaddr.h"
#include "pl_session.h"
#include "pl_webcheck.h"

typedef enum {
    PL_WEB_NONE = 0,     /* not one of ours, or not allowed: refuse */
    PL_WEB_LOOPBACK,
    PL_WEB_LAN,
    PL_WEB_TAILNET,
    PL_WEB_RESCUE,       /* the rescue / setup access point */
} pl_web_class_t;

/* Endpoint flags for pl_web_begin */
#define PL_EP_AUTH       (1u << 0)   /* needs a session */
#define PL_EP_LOOPBACK   (1u << 1)   /* also served on 127.0.0.1 */
#define PL_EP_SETUP      (1u << 2)   /* no session needed on the rescue AP while unprovisioned */

typedef struct {
    pl_web_class_t cls;
    pl_ipaddr_t local, peer;
    int session;                     /* index, -1 if none */
    char token[PL_SESSION_HEX_LEN + 1];
} pl_web_req_t;

/* Run the checks of DESIGN 6.2 in order. On ESP_OK the handler goes on;
 * otherwise an error response was sent and the handler returns ESP_OK. */
esp_err_t pl_web_begin(httpd_req_t *req, unsigned flags, pl_body_kind_t body, pl_web_req_t *r);

const char *pl_web_class_name(pl_web_class_t c);

/* Body as JSON (NULL body -> empty object). On failure a 400/413 was sent
 * and NULL is returned. */
cJSON *pl_web_read_json(httpd_req_t *req, size_t max);

/* Responses; all add the security headers. */
esp_err_t pl_web_send_json(httpd_req_t *req, const char *status, cJSON *doc);   /* frees doc */
esp_err_t pl_web_send_error(httpd_req_t *req, const char *status, const char *msg);
esp_err_t pl_web_send_errors(httpd_req_t *req, const pl_errors_t *e);           /* 422 */
esp_err_t pl_web_send_ok(httpd_req_t *req);                                      /* {"ok":true} */
void pl_web_common_headers(httpd_req_t *req);

/* Seconds since boot (session and rate-limit clock). */
uint32_t pl_web_now_s(void);

/* ---- auth (pl_web_auth.c) ---- */
bool pl_web_session_check(const char *token, int *index);
void pl_web_session_end(const char *token);
/* POST /api/login: checks the rate limit, verifies, creates a session.
 * Returns the HTTP status to send ("200 OK", "401 ...", "429 ...");
 * token_out gets the session token on success, retry_s the wait on 429. */
const char *pl_web_login(const pl_ipaddr_t *peer, const char *password, char token_out[PL_SESSION_HEX_LEN + 1],
                         uint32_t *retry_s);
/* Choose the first password with a token from pl_web_setup_token(), and log
 * in. ESP_ERR_NOT_FOUND: token wrong, used or expired; ESP_ERR_INVALID_ARG:
 * password not acceptable (the token stays good). */
/* The first-setup page is offered on the rescue AP (no session needed):
 * while the device has no way onto the network, or, on a board with
 * Ethernet, while it has no WiFi settings and nobody has chosen the admin
 * password yet. */
bool pl_web_setup_open(void);

esp_err_t pl_web_first_password(const char *setup, const char *password, char token_out[PL_SESSION_HEX_LEN + 1]);
bool pl_web_password_verify(const char *password);
/* Change the password; ends every session except keep (-1: all). */
esp_err_t pl_web_password_set(const char *password, int keep);

/* ---- API (pl_web_api.c) ---- */
esp_err_t pl_web_api_register(httpd_handle_t h);
