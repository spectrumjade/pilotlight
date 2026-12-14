/*
 * Web server: REST API and UI on port 80 (docs/DESIGN.md section 5).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PL_WEB_PASSWORD_LEN 16       /* generated admin passwords */

/* Load the admin password hash from NVS, or on first boot generate a
 * password, store its hash and print it once on the serial console (never
 * through ESP_LOG, so it stays out of the log ring). nvs_ok false: a fresh
 * password is generated and printed on every boot. */
esp_err_t pl_web_auth_init(bool nvs_ok);

/* Start the HTTP server. Settings changes need no call: every request
 * reads the current web.* settings. */
esp_err_t pl_web_start(void);

/* Console: generate a new admin password, store it, end every session and
 * print it on the serial console. */
esp_err_t pl_web_password_reset(void);

#ifdef __cplusplus
}
#endif
