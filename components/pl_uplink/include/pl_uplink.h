/*
 * pl_uplink: how the device reaches the network (docs/DESIGN.md 3.2).
 *
 * An uplink is a small interface (start/stop, is_up, netif, info, event
 * callback). The uplink manager keeps a priority-ordered list, makes the
 * best one that is up the default netif, and posts PL_UPLINK_EVENT events
 * on the default event loop:
 *   UP            an uplink became active (the first, or after DOWN);
 *   ADDR_CHANGED  the active uplink changed, or its IPv4 address did;
 *   DOWN          no uplink is up.
 *
 * Today there is one implementation, WiFi station (pl_uplink_wifi.c).
 * TODO(ethernet): pl_uplink_eth.c (esp_eth: internal EMAC or W5500), with
 * the default "ETH_DEF" ifkey MicroLink looks for, registered ahead of WiFi
 * in pl_uplink_mgr_start(). Nothing else needs to change.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "pl_netbrowse.h"
#include "pl_settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(PL_UPLINK_EVENT);

typedef enum {
    PL_UPLINK_EVT_UP = 0,
    PL_UPLINK_EVT_DOWN,
    PL_UPLINK_EVT_ADDR_CHANGED,
} pl_uplink_evt_id_t;

typedef struct {
    char name[8];          /* "wifi" */
    uint32_t ipv4;         /* host byte order, 0 for DOWN */
} pl_uplink_evt_t;

#define PL_UPLINK_MAX_IP6 4

typedef struct {
    const char *name;      /* "wifi" */
    bool up;
    char ssid[33];         /* WiFi only */
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t channel;
    uint32_t ipv4, netmask, gateway;   /* host byte order */
    int ipv6_count;
    esp_ip6_addr_t ipv6[PL_UPLINK_MAX_IP6];
} pl_uplink_info_t;

typedef enum { PL_UPLINK_CB_UP, PL_UPLINK_CB_DOWN, PL_UPLINK_CB_ADDR } pl_uplink_cb_evt_t;

struct pl_uplink;
typedef void (*pl_uplink_cb_t)(struct pl_uplink *u, pl_uplink_cb_evt_t evt, void *arg);

typedef struct pl_uplink {
    const char *name;
    esp_err_t (*start)(struct pl_uplink *u, const pl_settings_t *s);
    esp_err_t (*stop)(struct pl_uplink *u);
    bool (*is_up)(const struct pl_uplink *u);              /* link up AND an IPv4 address */
    esp_netif_t *(*get_netif)(const struct pl_uplink *u);
    void (*get_info)(const struct pl_uplink *u, pl_uplink_info_t *out);
    void (*set_event_cb)(struct pl_uplink *u, pl_uplink_cb_t cb, void *arg);
    void *priv;
} pl_uplink_t;

/* Create and start every uplink the board has, from the given settings.
 * Needs esp_netif_init() and the default event loop. */
esp_err_t pl_uplink_mgr_start(const pl_settings_t *s);

/* The active uplink, or NULL when none is up. */
pl_uplink_t *pl_uplink_active(void);

/* Info about the active uplink (or the first one, if none is up). */
bool pl_uplink_get_info(pl_uplink_info_t *out);

/* The WiFi station uplink (pl_uplink_wifi.c). */
pl_uplink_t *pl_uplink_wifi_get(void);

/* Runtime settings change: take the new network list/hostname and
 * reconnect from the highest-priority network. */
void pl_uplink_wifi_reconfigure(const pl_settings_t *s);

typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t channel;
    const char *auth;      /* "open", "wpa2", "wpa2/wpa3", ... */
} pl_wifi_scan_entry_t;

/* Scan for networks (blocks a few seconds). One entry per SSID, strongest
 * first as the driver sorts them. Returns the count, or -1 if the radio
 * couldn't scan (e.g. busy connecting). */
int pl_uplink_wifi_scan(pl_wifi_scan_entry_t *out, int max);

/* Rescue / provisioning access point (docs/DESIGN.md 9.1), alongside the
 * station: WPA2, 192.168.4.1/24, DHCP offers the device as router and DNS
 * (so phones show their captive-portal page; the forwarding guard keeps AP
 * clients from reaching anything but the device). The AP follows the
 * station's channel, and station scans briefly interrupt it. */
esp_err_t pl_uplink_wifi_ap_start(const char *ssid, const char *psk);
esp_err_t pl_uplink_wifi_ap_stop(void);
bool pl_uplink_wifi_ap_on(void);
int pl_uplink_wifi_ap_clients(void);
uint32_t pl_uplink_wifi_ap_ip(void);     /* host byte order; 0 when off */

/* Hostname for DHCP, taken from the next lease renewal on. */
void pl_uplink_wifi_set_hostname(const char *hostname);

/* mDNS on the WiFi station: answers for <hostname>.local and, with
 * advertise_web, announces the web UI (_http._tcp, port 80). Start once;
 * pl_mdns_update() follows hostname / web access changes. */
esp_err_t pl_mdns_start(const char *hostname, bool advertise_web);
esp_err_t pl_mdns_update(const char *hostname, bool advertise_web);

/* Network browser (pl_mdns_scan.c): find the devices that announce services
 * over mDNS. Takes about 10 s in the background. Starting while one runs
 * leaves it running; ESP_ERR_INVALID_STATE without an uplink. */
esp_err_t pl_mdns_scan_start(void);

typedef struct {
    bool running;
    bool finished;             /* results are complete */
    int done, total;           /* service types asked for; total 0 = not known yet */
    uint32_t age_s;            /* since it finished */
} pl_mdns_scan_info_t;

/* Calls cb with the latest results (so far, while running; NULL before the
 * first scan), locked: copy, don't block. */
typedef void (*pl_mdns_scan_cb_t)(void *ctx, const pl_mdns_scan_info_t *info, const pl_netbrowse_t *nb);
void pl_mdns_scan_read(pl_mdns_scan_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
