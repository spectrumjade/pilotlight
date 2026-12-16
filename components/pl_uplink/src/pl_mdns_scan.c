/*
 * Network browser: one mDNS scan at a time, on a task that exists only while
 * it runs (docs/DESIGN.md 4.9). First asks which service types there are,
 * then for each type, a few at a time, then for whatever the answers left
 * out. Results show up as they arrive.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "mdns.h"
#include "pl_uplink.h"

static const char *TAG = "pl_mdns_scan";

#define STACK_BYTES   6144          /* PSRAM: nothing here touches flash */
#define TYPES_MS      1500          /* the library asks again every second */
#define SERVICES_MS   1500
#define FOLLOWUP_MS   700
#define PARALLEL      6
#define MAX_RESULTS   255           /* per type; the library counts in a uint8_t */
#define MAX_FOLLOWUPS 16            /* of each kind */

/* Asked for even if no one lists them: not every device answers the question
 * for its service types. */
static const char *const COMMON[] = { "_http", "_https", "_ssh", "_smb", "_ipp", "_airplay", "_googlecast", "_hap" };

static SemaphoreHandle_t s_lock;    /* guards what follows */
static pl_netbrowse_t *s_nb;
static pl_mdns_scan_info_t s_info;
static int64_t s_done_us;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

/* Wait for a query and free it. The caller frees the results. */
static mdns_result_t *collect(mdns_search_once_t *q, uint32_t timeout_ms) {
    mdns_result_t *res = NULL;
    /* The library ends every query after its timeout; the margin is for its
     * task being busy. */
    if (!mdns_query_async_get_results(q, timeout_ms + 5000, &res, NULL)) {
        ESP_LOGW(TAG, "An mDNS query didn't finish");
        return NULL;                /* still in use by the library: can't be freed */
    }
    mdns_query_async_delete(q);
    return res;
}

/* The unanswered parts of a result: asked for one by one at the end. */
typedef struct {
    int count;
    struct {
        char instance[PL_NB_NAME_MAX + 1];
        char service[20], proto[8];
    } items[MAX_FOLLOWUPS];
} missing_t;

static void add_result(const mdns_result_t *r, const char *type, missing_t *missing) {
    if (!r->hostname || !r->hostname[0]) {
        if (!missing || !r->instance_name || !r->instance_name[0] || !r->service_type || !r->proto) return;
        for (int i = 0; i < missing->count; i++) {
            if (strcmp(missing->items[i].instance, r->instance_name) == 0 &&
                strcmp(missing->items[i].service, r->service_type) == 0) return;
        }
        if (missing->count == MAX_FOLLOWUPS) return;
        snprintf(missing->items[missing->count].instance, sizeof(missing->items[0].instance), "%s", r->instance_name);
        snprintf(missing->items[missing->count].service, sizeof(missing->items[0].service), "%s", r->service_type);
        snprintf(missing->items[missing->count].proto, sizeof(missing->items[0].proto), "%s", r->proto);
        missing->count++;
        return;
    }
    pl_nb_host_t *h = pl_nb_host(s_nb, r->hostname);
    if (!h) return;
    for (const mdns_ip_addr_t *a = r->addr; a; a = a->next) {
        if (a->addr.type == ESP_IPADDR_TYPE_V4) pl_nb_add_ipv4(h, ntohl(a->addr.u_addr.ip4.addr));
        else if (a->addr.type == ESP_IPADDR_TYPE_V6) pl_nb_add_ipv6(h, (const uint8_t *)a->addr.u_addr.ip6.addr);
    }
    pl_nb_add_service(s_nb, h, type, r->instance_name, r->port);
}

static void find_types(pl_nb_types_t *types) {
    for (size_t i = 0; i < sizeof(COMMON) / sizeof(COMMON[0]); i++) pl_nb_add_type(types, COMMON[i], "_tcp");
    /* No limit on the results: the library doesn't drop repeated answers to
     * this question, so a limit would be used up by a few devices. */
    mdns_search_once_t *q = mdns_query_async_new(NULL, "_services._dns-sd", "_udp", MDNS_TYPE_PTR, TYPES_MS, 0, NULL);
    if (!q) return;
    mdns_result_t *res = collect(q, TYPES_MS);
    for (const mdns_result_t *r = res; r; r = r->next) pl_nb_add_type(types, r->service_type, r->proto);
    mdns_query_results_free(res);
}

static void find_services(const pl_nb_types_t *types, missing_t *missing) {
    for (int first = 0; first < types->count; first += PARALLEL) {
        int n = types->count - first < PARALLEL ? types->count - first : PARALLEL;
        mdns_search_once_t *q[PARALLEL];
        for (int i = 0; i < n; i++) {
            char service[PL_NB_TYPE_MAX + 1];
            snprintf(service, sizeof(service), "%s", types->types[first + i]);
            char *dot = strchr(service, '.');
            *dot = '\0';
            q[i] = mdns_query_async_new(NULL, service, dot + 1, MDNS_TYPE_PTR, SERVICES_MS, MAX_RESULTS, NULL);
        }
        for (int i = 0; i < n; i++) {
            mdns_result_t *res = q[i] ? collect(q[i], SERVICES_MS) : NULL;
            lock();
            for (const mdns_result_t *r = res; r; r = r->next) add_result(r, types->types[first + i], missing);
            s_info.done++;
            unlock();
            mdns_query_results_free(res);
        }
    }
}

static void follow_up(const missing_t *missing) {
    for (int i = 0; i < missing->count; i++) {
        mdns_result_t *res = NULL;
        char type[PL_NB_TYPE_MAX + 8];
        snprintf(type, sizeof(type), "%s.%s", missing->items[i].service, missing->items[i].proto);
        if (mdns_query_srv(missing->items[i].instance, missing->items[i].service, missing->items[i].proto,
                           FOLLOWUP_MS, &res) != ESP_OK) continue;
        lock();
        for (const mdns_result_t *r = res; r; r = r->next) add_result(r, type, NULL);
        unlock();
        mdns_query_results_free(res);
    }
    int asked = 0;
    for (int i = 0; asked < MAX_FOLLOWUPS; i++) {
        char name[PL_NB_NAME_MAX + 1];
        lock();
        bool more = i < s_nb->count, ask = more && !s_nb->hosts[i].ipv4;
        if (ask) memcpy(name, s_nb->hosts[i].name, sizeof(name));
        unlock();
        if (!more) break;
        if (!ask) continue;
        asked++;
        esp_ip4_addr_t ip;
        if (mdns_query_a(name, FOLLOWUP_MS, &ip) != ESP_OK) continue;
        lock();
        pl_nb_add_ipv4(&s_nb->hosts[i], ntohl(ip.addr));    /* only this task adds or sorts */
        unlock();
    }
}

static void scan_task(void *arg) {
    pl_nb_types_t *types = calloc(1, sizeof(*types));
    missing_t *missing = calloc(1, sizeof(*missing));
    if (types && missing) {
        find_types(types);
        lock();
        s_info.total = types->count;
        unlock();
        find_services(types, missing);
        follow_up(missing);
    } else {
        ESP_LOGW(TAG, "Out of memory");
    }
    free(types);
    free(missing);
    lock();
    pl_nb_sort(s_nb);
    s_done_us = esp_timer_get_time();
    int count = s_nb->count;
    s_info.running = false;
    s_info.finished = true;
    unlock();
    ESP_LOGI(TAG, "Network scan: %d device%s", count, count == 1 ? "" : "s");
    vTaskDeleteWithCaps(NULL);
}

/* Called from one task at a time (the web server's). */
esp_err_t pl_mdns_scan_start(void) {
    pl_uplink_info_t up;
    if (!pl_uplink_get_info(&up) || !up.up) return ESP_ERR_INVALID_STATE;
    if (!s_lock && !(s_lock = xSemaphoreCreateMutex())) return ESP_ERR_NO_MEM;
    if (!s_nb && !(s_nb = heap_caps_malloc(sizeof(*s_nb), MALLOC_CAP_SPIRAM))) return ESP_ERR_NO_MEM;
    lock();
    bool running = s_info.running;
    if (!running) {
        pl_nb_clear(s_nb);
        s_info = (pl_mdns_scan_info_t){ .running = true };
    }
    unlock();
    if (running) return ESP_OK;
    if (xTaskCreateWithCaps(scan_task, "pl_mdns_scan", STACK_BYTES, NULL, 2, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        lock();
        s_info.running = false;
        unlock();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void pl_mdns_scan_read(pl_mdns_scan_cb_t cb, void *ctx) {
    static const pl_mdns_scan_info_t none;
    if (!s_lock || !s_nb) {
        cb(ctx, &none, NULL);
        return;
    }
    lock();
    pl_mdns_scan_info_t info = s_info;
    if (info.finished) info.age_s = (uint32_t)((esp_timer_get_time() - s_done_us) / 1000000);
    cb(ctx, &info, s_nb);
    unlock();
}
