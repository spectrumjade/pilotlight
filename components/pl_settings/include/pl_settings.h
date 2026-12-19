/*
 * pl_settings: the settings store (NVS namespace "pl_cfg").
 *
 * Holds the current settings in RAM behind a mutex; every write is
 * validated (pl_settings_schema) and committed to NVS before it becomes
 * current. Secrets are stored, and handed out only by pl_settings_get().
 *
 * Keys (docs/DESIGN.md 5.1): "cur" (current), "lkg" (last-known-good),
 * "prev" (before a pending risky change), "revfrom" (what was last
 * reverted away from), all JSON. pl_recovery decides when to use which.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "esp_event.h"
#include "cJSON.h"
#include "pl_errors.h"
#include "pl_settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Posted on the default event loop after new settings became current.
 * Data: pl_settings_changed_t. Handlers apply their part (DESIGN 5.3). */
ESP_EVENT_DECLARE_BASE(PL_SETTINGS_EVENT);
enum { PL_SETTINGS_EVT_CHANGED = 0 };
typedef struct {
    unsigned changes;   /* PL_CHANGE_* bits (pl_settings_diff) */
} pl_settings_changed_t;

typedef enum {
    PL_SETTINGS_SRC_DEFAULTS = 0,   /* nothing stored (or storage unusable) */
    PL_SETTINGS_SRC_STORED,         /* "cur" loaded */
    PL_SETTINGS_SRC_LKG,            /* "cur" unreadable; "lkg" loaded */
    PL_SETTINGS_SRC_SAFE,           /* safe mode: defaults in RAM, NVS untouched */
} pl_settings_source_t;

typedef enum {
    PL_SETTINGS_KEY_CUR = 0,
    PL_SETTINGS_KEY_LKG,
    PL_SETTINGS_KEY_PREV,
    PL_SETTINGS_KEY_REVFROM,
} pl_settings_key_t;

/* Load settings. NVS must be initialised (nvs_flash_init) first; if it is
 * not usable the device runs on defaults and writes fail. Never fails:
 * whatever happens, some valid settings are current afterwards. */
void pl_settings_init(bool nvs_ok);

/* Safe mode boot: set up, but don't read the stored settings at all
 * (parsing them may be what crashes); run on defaults in RAM. */
void pl_settings_init_safe(bool nvs_ok);

/* Where the current settings came from at boot. */
pl_settings_source_t pl_settings_source(void);

/* Copy of the current settings, including secrets. */
void pl_settings_get(pl_settings_t *out);

/* The built-in defaults for this device (hostname from its MAC). */
const pl_settings_t *pl_settings_defaults_get(void);

/* Provisioned: the current settings give the device a way onto the network
 * (WiFi networks, or Ethernet on a board that has it; pl_settings_has_uplink). */
bool pl_settings_is_provisioned(void);
bool pl_settings_provisioned_by(const pl_settings_t *s);

/* At least one WiFi network is configured. */
bool pl_settings_has_wifi(void);

/* The board has Ethernet (pl_board, found at start). Call before
 * pl_recovery_boot(). */
void pl_settings_set_eth_present(bool present);

/* Apply an RFC 7396 merge-patch: validate, store, make current, and post
 * PL_SETTINGS_EVT_CHANGED. *changes gets the PL_CHANGE_* bits (0: nothing
 * differed, nothing was written). ESP_ERR_INVALID_ARG with errs filled when
 * validation fails; another error if NVS can't be written (settings
 * unchanged). */
esp_err_t pl_settings_patch(const cJSON *patch, pl_errors_t *errs, unsigned *changes);

/* Replace the settings with a whole document (export format, any
 * supported version): absent fields take defaults, absent secrets keep
 * their current values. Same results as pl_settings_patch. */
esp_err_t pl_settings_import_doc(const cJSON *doc, pl_errors_t *errs, unsigned *changes);

/* Store already-validated settings and make them current. */
esp_err_t pl_settings_set(const pl_settings_t *s);

/* Current settings as JSON (caller frees); secrets redacted unless asked. */
cJSON *pl_settings_export(bool include_secrets);

/* Last-known-good copy: read (ESP_ERR_NOT_FOUND if none) / write. */
esp_err_t pl_settings_lkg_get(pl_settings_t *out);
esp_err_t pl_settings_lkg_save(const pl_settings_t *s);

/* What a patch (or, with import, a whole document) would make of the
 * current settings, without storing anything: *next and its PL_CHANGE_*
 * bits. ESP_ERR_INVALID_ARG with errs filled when it doesn't validate. */
esp_err_t pl_settings_preview(const cJSON *doc, bool import, pl_errors_t *errs, pl_settings_t *next,
                              unsigned *changes);

/* Store validated settings as current; announce the change unless quiet
 * (at boot the event loop doesn't exist yet). *changes may be NULL. */
esp_err_t pl_settings_set_ex(const pl_settings_t *s, bool announce, unsigned *changes);

/* The stored copies. load: ESP_ERR_NOT_FOUND if absent, ESP_ERR_INVALID_STATE
 * if unusable. same: both keys exist with identical contents. */
esp_err_t pl_settings_load(pl_settings_key_t key, pl_settings_t *out);
esp_err_t pl_settings_store(pl_settings_key_t key, const pl_settings_t *s);
esp_err_t pl_settings_erase(pl_settings_key_t key);
bool pl_settings_exists(pl_settings_key_t key);
bool pl_settings_same(pl_settings_key_t a, pl_settings_key_t b);

/* Safe mode: run on the defaults (in RAM only) until the next write. */
void pl_settings_use_defaults(void);

/* Factory reset: erase the settings, Pilot Light's system namespace
 * (admin password, rescue AP key) and MicroLink's NVS (node key, peer
 * cache). The caller reboots next: running modules still hold old state. */
esp_err_t pl_settings_factory_reset(void);

/* Erase every Pilot Light settings key. */
esp_err_t pl_settings_erase_all(void);

#ifdef __cplusplus
}
#endif
