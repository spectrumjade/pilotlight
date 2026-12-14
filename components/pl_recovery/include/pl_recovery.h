/*
 * pl_recovery (docs/DESIGN.md 7, 8.1, 8.4): the failed-boot counter and the
 * boot-time choice of settings, the runtime recovery ladder, auto-revert of
 * risky settings changes, last-known-good promotion, the rescue AP, and
 * deliberate restarts and factory reset. The decisions themselves are the
 * pure, host-tested state machines in pl_ladder.h.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "esp_err.h"
#include "pl_errors.h"
#include "pl_ladder.h"

#ifdef __cplusplus
extern "C" {
#endif

/* At boot, before anything reads settings (after NVS and pl_ota_init):
 * count this boot, pick the settings (normal, revert, last-known-good or
 * safe mode) and load them. Replaces pl_settings_init(). */
void pl_recovery_boot(bool nvs_ok);

/* Once WiFi, Tailscale and the web server are running: the ladder task,
 * and the rescue AP if the boot decision asked for it. */
esp_err_t pl_recovery_start(void);

/* Call once the web server is up: from then on it is checked every minute
 * over loopback, and a web server that stops answering restarts the device. */
void pl_recovery_watch_web(bool on);

/* ---- settings changes ---- */

typedef enum {
    PL_APPLY_REMOTE = 0,     /* web API: risky changes get the auto-revert window */
    PL_APPLY_LOCAL,          /* console, Improv, the setup page: someone is at the device */
} pl_apply_source_t;

typedef struct {
    unsigned changes;        /* PL_CHANGE_* bits; 0: nothing changed */
    uint32_t revert_in_s;    /* > 0: auto-revert window running */
    bool needs_confirm;      /* POST /api/settings/confirm must arrive in time */
} pl_apply_result_t;

/* Validate and apply a merge-patch (or, with import, a whole document).
 * ESP_ERR_INVALID_ARG with errs filled when it doesn't validate;
 * ESP_ERR_INVALID_STATE if a risky change is already pending (409). */
esp_err_t pl_recovery_apply(const cJSON *doc, bool import, pl_apply_source_t src, pl_errors_t *errs,
                            pl_apply_result_t *res);

/* Keep a pending web-access change (ESP_ERR_NOT_FOUND if none needs it). */
esp_err_t pl_recovery_confirm(void);

/* Revert the pending change now (restarts). ESP_ERR_NOT_FOUND if none. */
esp_err_t pl_recovery_revert_now(void);

/* Apply the settings last reverted away from, with a new window. */
esp_err_t pl_recovery_restore_reverted(pl_errors_t *errs, pl_apply_result_t *res);

/* Safe mode: make "cur", "lkg" or "revfrom" current, clear the failed-boot
 * count, restart. */
esp_err_t pl_recovery_restore(const char *which);

/* ---- rescue AP ---- */

typedef enum {
    PL_AP_OFF = 0,
    PL_AP_PROVISIONING,      /* no WiFi configured */
    PL_AP_LADDER,            /* too many failed boots */
    PL_AP_MANUAL,            /* button, API or console */
} pl_ap_reason_t;

esp_err_t pl_recovery_rescue_ap(bool on);

/* ---- restarts ---- */

/* The next boot doesn't count as failed (deliberate restart). */
void pl_recovery_mark_deliberate(void);

/* Log why, mark deliberate, restart after delay_ms (from a timer, so it
 * can be called from a handler that still has to answer). */
void pl_recovery_restart(const char *why, uint32_t delay_ms);

/* Erase settings, keys, password, coredump; restart into a first boot. */
void pl_recovery_factory_reset(const char *why);

/* ---- state ---- */

typedef struct {
    uint8_t failed_boots;            /* before this boot */
    const char *boot_settings;       /* "normal", "reverted", "last-known-good", "safe" */
    bool safe_mode;
    bool pending;
    uint32_t pending_left_s;
    bool pending_needs_connect, pending_needs_confirm;
    bool have_lkg, lkg_same, have_revfrom;
    char last_event[96];             /* last revert / LKG use, for the UI; "" if none */
    uint32_t reboot_in_s;            /* ladder reboot scheduled (0: none) */
    uint32_t ml_restarts;
    bool ap_on;
    pl_ap_reason_t ap_reason;
    char ap_ssid[33];
    char ap_psk[13];                 /* secret: shown only to logged-in users */
    int ap_clients;
    uint32_t ap_off_in_s;            /* automatic shutdown (0: none scheduled) */
} pl_recovery_info_t;

void pl_recovery_get_info(pl_recovery_info_t *out);
const char *pl_ap_reason_name(pl_ap_reason_t r);

#ifdef __cplusplus
}
#endif
