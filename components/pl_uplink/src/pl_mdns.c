/*
 * mDNS responder on the uplinks (WiFi station and Ethernet): <hostname>.local,
 * and the web UI as an _http._tcp service while LAN access to it is on.
 *
 * Only those interfaces are used (CONFIG_MDNS_PREDEF_NETIF_STA and _ETH); the
 * rescue AP has a fixed address and the tailnet has MagicDNS.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "mdns.h"

#include "pl_uplink.h"

static const char *TAG = "pl_mdns";
static bool s_on;
static bool s_http;
static char s_name[64];    /* the service's instance name: the hostname */

/* The web UI as "<hostname>" of type _http._tcp (unique per device, unlike
 * a fixed "Pilot Light" when there are several). */
static void set_http(bool on, const char *hostname) {
    bool renamed = on && s_http && strcmp(s_name, hostname) != 0;
    if (on == s_http && !renamed) return;
    if (s_http) {
        esp_err_t err = mdns_service_remove("_http", "_tcp");
        if (err != ESP_OK) ESP_LOGW(TAG, "mdns_service_remove: %s", esp_err_to_name(err));
        s_http = false;
    }
    if (!on) return;
    snprintf(s_name, sizeof(s_name), "%s", hostname);
    esp_err_t err = mdns_service_add(s_name, "_http", "_tcp", 80, NULL, 0);
    if (err == ESP_OK) s_http = true;
    else ESP_LOGW(TAG, "mdns_service_add: %s", esp_err_to_name(err));
}

esp_err_t pl_mdns_start(const char *hostname, bool advertise_web) {
    if (s_on) return pl_mdns_update(hostname, advertise_web);
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init: %s", esp_err_to_name(err));
        return err;
    }
    s_on = true;
    mdns_instance_name_set("Pilot Light");
    return pl_mdns_update(hostname, advertise_web);
}

esp_err_t pl_mdns_update(const char *hostname, bool advertise_web) {
    if (!s_on) return ESP_ERR_INVALID_STATE;
    esp_err_t err = mdns_hostname_set(hostname);
    if (err != ESP_OK) ESP_LOGW(TAG, "mdns_hostname_set: %s", esp_err_to_name(err));
    else ESP_LOGI(TAG, "Answering for %s.local", hostname);
    set_http(advertise_web, hostname);
    return err;
}
