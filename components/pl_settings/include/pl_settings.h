/*
 * pl_settings: the settings store (NVS namespace "pl_cfg").
 *
 * Holds the current settings in RAM behind a mutex; every write is
 * validated (pl_settings_schema) and committed to NVS before it becomes
 * current. Secrets are stored, and handed out only by pl_settings_get().
 *
 * Keys: "cur" (current, JSON) and "lkg" (last-known-good, JSON). The
 * pending-apply keys of docs/DESIGN.md 4.1 arrive with the recovery code.
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "cJSON.h"
#include "pl_errors.h"
#include "pl_settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PL_SETTINGS_SRC_DEFAULTS = 0,   /* nothing stored (or storage unusable) */
    PL_SETTINGS_SRC_STORED,         /* "cur" loaded */
    PL_SETTINGS_SRC_LKG,            /* "cur" unreadable; "lkg" loaded */
} pl_settings_source_t;

/* Load settings. NVS must be initialised (nvs_flash_init) first; if it is
 * not usable the device runs on defaults and writes fail. Never fails:
 * whatever happens, some valid settings are current afterwards. */
void pl_settings_init(bool nvs_ok);

/* Where the current settings came from at boot. */
pl_settings_source_t pl_settings_source(void);

/* Copy of the current settings, including secrets. */
void pl_settings_get(pl_settings_t *out);

/* The built-in defaults for this device (hostname from its MAC). */
const pl_settings_t *pl_settings_defaults_get(void);

/* True once at least one WiFi network is configured. */
bool pl_settings_is_provisioned(void);

/* Apply an RFC 7396 merge-patch: validate, store, make current. *changed is
 * set if the result differs from before (nothing is written otherwise).
 * ESP_ERR_INVALID_ARG with errs filled when validation fails; another error
 * if NVS can't be written (settings unchanged). */
esp_err_t pl_settings_patch(const cJSON *patch, pl_errors_t *errs, bool *changed);

/* Store already-validated settings and make them current. */
esp_err_t pl_settings_set(const pl_settings_t *s);

/* Current settings as JSON (caller frees); secrets redacted unless asked. */
cJSON *pl_settings_export(bool include_secrets);

/* Last-known-good copy: read (ESP_ERR_NOT_FOUND if none) / write. */
esp_err_t pl_settings_lkg_get(pl_settings_t *out);
esp_err_t pl_settings_lkg_save(const pl_settings_t *s);

/* Erase every Pilot Light settings key (factory reset). */
esp_err_t pl_settings_erase_all(void);

#ifdef __cplusplus
}
#endif
