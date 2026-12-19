/*
 * pl_settings_schema: Pilot Light's runtime settings (docs/DESIGN.md 5.2).
 *
 * Pure C + cJSON, host-tested. Storage (NVS), locking and change handling
 * live in the pl_settings component; everything that decides what a valid
 * settings document is lives here.
 *
 * Settings are stored and exchanged as JSON:
 *   - pl_settings_to_json(): document with or without secrets;
 *   - pl_settings_from_json(): document -> struct (types/lengths only);
 *   - pl_settings_validate(): every semantic rule, with per-field errors;
 *   - pl_settings_migrate(): bring an older document to the current version;
 *   - pl_settings_apply_patch(): RFC 7396 merge-patch + secret rules;
 *   - pl_settings_import(): a whole document replacing the current one.
 *
 * Secrets (WiFi passwords, the Tailscale auth key) are written out only
 * when asked for; otherwise each appears as {"set": true|false}. Input
 * keeps a stored secret when it sends the {"set": ...} form back or leaves
 * the secret out (a WiFi network without "password" keeps the password of
 * the stored network with the same SSID); "" clears it, and so does null in
 * a patch (RFC 7396: reset to default).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "pl_errors.h"
#include "pl_routes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PL_SETTINGS_VERSION      1

#define PL_HOSTNAME_MAX          63
#define PL_WIFI_MAX_NETWORKS     8
#define PL_SSID_MAX              32
#define PL_PSK_MAX               64
#define PL_AUTH_KEY_MAX          200
#define PL_CTRL_HOST_MAX         63    /* MicroLink's ctrl_host buffer is 64 */
#define PL_NOISE_KEY_HEX_LEN     64
#define PL_EXTRA_HOSTS_MAX       4
#define PL_EXTRA_HOST_LEN_MAX    63
#define PL_NTP_SERVER_MAX        63

/* Same numbering as esp_log_level_t. */
typedef enum {
    PL_LOG_NONE = 0, PL_LOG_ERROR, PL_LOG_WARN, PL_LOG_INFO, PL_LOG_DEBUG, PL_LOG_VERBOSE,
} pl_log_level_t;

typedef enum {
    PL_CTRL_TRANSPORT_AUTO = 0,   /* build default (CONFIG_ML_CTRL_TLS) */
    PL_CTRL_TRANSPORT_TLS,        /* port 443 + TLS */
    PL_CTRL_TRANSPORT_PLAIN,      /* port 80 */
} pl_ctrl_transport_t;

typedef struct {
    char ssid[PL_SSID_MAX + 1];
    char password[PL_PSK_MAX + 1];          /* secret; "" = open network */
    bool hidden;
} pl_wifi_network_t;

typedef struct {
    struct {
        char hostname[PL_HOSTNAME_MAX + 1];
        bool led;
        uint8_t log_level;                  /* pl_log_level_t */
    } device;
    struct {
        uint8_t count;
        pl_wifi_network_t networks[PL_WIFI_MAX_NETWORKS];   /* priority = order */
        char country[3];                    /* ISO 3166 alpha-2, or "01" (world) */
        int8_t tx_power_dbm;                /* 0 = driver default, else 2..20 */
    } wifi;
    struct {
        bool enabled;                       /* used only on boards that have Ethernet */
    } ethernet;
    struct {
        char auth_key[PL_AUTH_KEY_MAX + 1]; /* secret; "" = interactive login */
        char ctrl_host[PL_CTRL_HOST_MAX + 1];       /* "" = Tailscale */
        char ctrl_noise_key[PL_NOISE_KEY_HEX_LEN + 1];  /* 64 hex (lowercase) or "" */
        uint8_t ctrl_transport;             /* pl_ctrl_transport_t */
        bool streaming_map_fetch;
        bool port_mapping;                  /* ask the router to forward a port */
        uint16_t derp_region;               /* 0 = build default */
        uint8_t max_peers;                  /* 1..64 */
        char priority_peer[16];             /* "" or IPv4 in 100.64.0.0/10 */
    } tailscale;
    struct {
        uint8_t count;
        char subnet_routes[PL_ROUTES_MAX][PL_ROUTE_STR_MAX];
        bool exit_node;
    } routing;
    struct {
        bool lan;
        bool tailnet;
        uint8_t extra_host_count;
        char extra_hosts[PL_EXTRA_HOSTS_MAX][PL_EXTRA_HOST_LEN_MAX + 1];
    } web;
    struct {
        uint32_t ml_restart_after_s;
        uint32_t reboot_after_s;
        uint32_t reboot_after_max_s;
        uint8_t  lkg_after_failed_boots;
        uint8_t  rescue_after_failed_boots;
        uint32_t revert_window_s;
        uint32_t lkg_promote_after_s;
        uint32_t healthy_after_s;
    } recovery;
    struct {
        uint32_t confirm_timeout_s;
    } ota;
    struct {
        char ntp_server[PL_NTP_SERVER_MAX + 1];     /* "" = the built-in public servers */
    } time;
} pl_settings_t;

/* Built-in defaults for an empty device. hostname must be a valid hostname
 * (the device shell passes "<prefix>-<mac suffix>"); invalid -> "pilotlight". */
void pl_settings_defaults(pl_settings_t *s, const char *hostname);

/* The settings as a JSON document (caller frees). NULL on allocation failure. */
cJSON *pl_settings_to_json(const pl_settings_t *s, bool include_secrets);

/* Parse a document of the current version into *out, starting from
 * *defaults for absent fields. Checks JSON types and lengths only (call
 * pl_settings_validate() too). strict: unknown fields are errors (API
 * input); otherwise ignored (stored documents). Light normalisation:
 * hostname and noise key are lowercased, a "mkey:" prefix on the noise key
 * is dropped. Returns false if errs got any errors. */
bool pl_settings_from_json(const cJSON *doc, const pl_settings_t *defaults, bool strict,
                           pl_settings_t *out, pl_errors_t *errs);

/* Every semantic rule. Returns false if errs got any errors. */
bool pl_settings_validate(const pl_settings_t *s, pl_errors_t *errs);

/* Bring doc ("v": n) to PL_SETTINGS_VERSION in place. Refuses documents
 * without a version, from a newer firmware, or not objects. Returns the
 * version the document had (>= 1), or -1 with an error in errs. */
int pl_settings_migrate(cJSON *doc, pl_errors_t *errs);

/* cur + RFC 7396 merge-patch -> *out (validated). The patch may not change
 * "v". Unknown fields are errors. Returns false (out undefined) on error. */
bool pl_settings_apply_patch(const pl_settings_t *cur, const pl_settings_t *defaults,
                             const cJSON *patch, pl_settings_t *out, pl_errors_t *errs);

/* A whole document (any supported version) replacing cur: absent fields
 * take their defaults, absent secrets keep cur's values. doc is not
 * modified. Returns false on error. */
bool pl_settings_import(const pl_settings_t *cur, const pl_settings_t *defaults,
                        const cJSON *doc, pl_settings_t *out, pl_errors_t *errs);

/* Same content (field by field, ignoring unused buffer space). */
bool pl_settings_equal(const pl_settings_t *a, const pl_settings_t *b);

/* Provisioned: the settings give the device a way onto the network, i.e.
 * WiFi networks, or Ethernet on a board that has it (and not turned off). */
bool pl_settings_has_uplink(const pl_settings_t *s, bool eth_present);

/* What a change from a to b needs (docs/DESIGN.md 5.3). Bits: */
#define PL_CHANGE_LIVE      (1u << 0)   /* device.led/log_level, recovery.*, ota.*, time.*: apply in place */
#define PL_CHANGE_TS        (1u << 1)   /* tailscale.*, routing.*, device.hostname: MicroLink reinit */
#define PL_CHANGE_TS_CTRL   (1u << 2)   /* control server (host or key) changed: also drop its peer cache */
#define PL_CHANGE_UPLINK    (1u << 3)   /* wifi.*: reconnect the uplink */
#define PL_CHANGE_HOSTNAME  (1u << 4)   /* device.hostname (also part of PL_CHANGE_TS) */
#define PL_CHANGE_WEB       (1u << 5)   /* web.*: confirm-required */
#define PL_CHANGE_ETH       (1u << 6)   /* ethernet.*: start or stop Ethernet */
unsigned pl_settings_diff(const pl_settings_t *a, const pl_settings_t *b);

/* Name <-> value helpers for the enums (NULL / -1 if unknown). */
const char *pl_log_level_name(uint8_t level);
const char *pl_ctrl_transport_name(uint8_t t);

#ifdef __cplusplus
}
#endif
