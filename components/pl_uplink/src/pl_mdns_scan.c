/*
 * Network browser: one mDNS scan at a time, on a task that exists only while
 * it runs (docs/DESIGN.md 4.9). First asks which service types there are,
 * then for each type, then for whatever the answers left out. Results show up
 * as they arrive.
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
#define TYPES_MS      2500          /* the library asks again every second */
#define SERVICES_MS   2000
#define FOLLOWUP_MS   1000
#define GAP_MS        200           /* between queries: access points drop multicast that comes in bursts */
#define IN_FLIGHT     10
#define MAX_RESULTS   255           /* per type; the library counts in a uint8_t */
#define MAX_FOLLOWUPS 32            /* of each kind */
#define MAX_PER_TYPE  8             /* of those: some homes have over 100 Matter entries */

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

static void add_addresses(pl_nb_host_t *h, const mdns_ip_addr_t *a) {
    for (; a; a = a->next) {
        if (a->addr.type == ESP_IPADDR_TYPE_V4) pl_nb_add_ipv4(h, ntohl(a->addr.u_addr.ip4.addr));
        else if (a->addr.type == ESP_IPADDR_TYPE_V6) pl_nb_add_ipv6(h, (const uint8_t *)a->addr.u_addr.ip6.addr);
    }
}

static void add_result(const mdns_result_t *r, const char *type, missing_t *missing) {
    if (!r->hostname || !r->hostname[0]) {
        if (!missing || !r->instance_name || !r->instance_name[0] || !r->service_type || !r->proto) return;
        int same = 0;
        for (int i = 0; i < missing->count; i++) {
            if (strcmp(missing->items[i].service, r->service_type) != 0) continue;
            if (strcmp(missing->items[i].instance, r->instance_name) == 0) return;
            same++;
        }
        if (same == MAX_PER_TYPE || missing->count == MAX_FOLLOWUPS) return;
        snprintf(missing->items[missing->count].instance, sizeof(missing->items[0].instance), "%s", r->instance_name);
        snprintf(missing->items[missing->count].service, sizeof(missing->items[0].service), "%s", r->service_type);
        snprintf(missing->items[missing->count].proto, sizeof(missing->items[0].proto), "%s", r->proto);
        missing->count++;
        return;
    }
    pl_nb_host_t *h = pl_nb_host(s_nb, r->hostname);
    if (!h) return;
    add_addresses(h, r->addr);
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

/* Run count queries, starting one every GAP_MS with up to IN_FLIGHT waiting. */
static void run(int count, mdns_search_once_t *(*start)(void *ctx, int i),
                void (*done)(void *ctx, int i, const mdns_result_t *res), uint32_t timeout_ms, void *ctx) {
    mdns_search_once_t *q[IN_FLIGHT];
    for (int started = 0, finished = 0; finished < count;) {
        if (started < count && started - finished < IN_FLIGHT) {
            q[started % IN_FLIGHT] = start(ctx, started);
            if (q[started % IN_FLIGHT]) vTaskDelay(pdMS_TO_TICKS(GAP_MS));
            started++;
            continue;
        }
        mdns_search_once_t *oldest = q[finished % IN_FLIGHT];
        mdns_result_t *res = oldest ? collect(oldest, timeout_ms) : NULL;
        lock();
        done(ctx, finished, res);
        unlock();
        mdns_query_results_free(res);
        finished++;
    }
}

/* ---- the services of each type ---- */

typedef struct {
    const pl_nb_types_t *types;
    missing_t *missing;
} services_ctx_t;

static mdns_search_once_t *services_start(void *ctx, int i) {
    char service[PL_NB_TYPE_MAX + 1];
    snprintf(service, sizeof(service), "%s", ((services_ctx_t *)ctx)->types->types[i]);
    char *dot = strchr(service, '.');
    *dot = '\0';
    return mdns_query_async_new(NULL, service, dot + 1, MDNS_TYPE_PTR, SERVICES_MS, MAX_RESULTS, NULL);
}

static void services_done(void *ctx, int i, const mdns_result_t *res) {
    const services_ctx_t *c = ctx;
    int count = 0;
    for (const mdns_result_t *r = res; r; r = r->next, count++) add_result(r, c->types->types[i], c->missing);
    if (count == MAX_RESULTS) s_nb->truncated = true;
    s_info.done++;
    ESP_LOGD(TAG, "%s: %d answers, %d without a host so far", c->types->types[i], count, c->missing->count);
}

/* ---- the hosts of services whose answers didn't name one ---- */

static mdns_search_once_t *hosts_start(void *ctx, int i) {
    const missing_t *m = ctx;
    return mdns_query_async_new(m->items[i].instance, m->items[i].service, m->items[i].proto, MDNS_TYPE_SRV,
                                FOLLOWUP_MS, 1, NULL);
}

static void hosts_done(void *ctx, int i, const mdns_result_t *res) {
    const missing_t *m = ctx;
    char type[PL_NB_TYPE_MAX + 8];
    snprintf(type, sizeof(type), "%s.%s", m->items[i].service, m->items[i].proto);
    for (const mdns_result_t *r = res; r; r = r->next) add_result(r, type, NULL);
}

/* ---- the address of hosts without any ---- */

typedef struct {
    int count;
    int host[MAX_FOLLOWUPS];        /* only this task adds or sorts: positions stay valid */
} addresses_ctx_t;

static mdns_search_once_t *address_start(void *ctx, int i) {
    return mdns_query_async_new(s_nb->hosts[((addresses_ctx_t *)ctx)->host[i]].name, NULL, NULL, MDNS_TYPE_A,
                                FOLLOWUP_MS, 1, NULL);
}

static void address_done(void *ctx, int i, const mdns_result_t *res) {
    if (res) add_addresses(&s_nb->hosts[((addresses_ctx_t *)ctx)->host[i]], res->addr);
}

static void scan_task(void *arg) {
    pl_nb_types_t *types = calloc(1, sizeof(*types));
    missing_t *missing = calloc(1, sizeof(*missing));
    if (types && missing) {
        find_types(types);
        lock();
        s_info.total = types->count;
        unlock();
        services_ctx_t sc = { .types = types, .missing = missing };
        run(types->count, services_start, services_done, SERVICES_MS, &sc);
        run(missing->count, hosts_start, hosts_done, FOLLOWUP_MS, missing);
        addresses_ctx_t ac = { 0 };
        for (int i = 0; i < s_nb->count && ac.count < MAX_FOLLOWUPS; i++) {
            if (!s_nb->hosts[i].ipv4 && !s_nb->hosts[i].has_ipv6) ac.host[ac.count++] = i;
        }
        run(ac.count, address_start, address_done, FOLLOWUP_MS, &ac);
        ESP_LOGD(TAG, "%d services without a host, %d hosts without an address", missing->count, ac.count);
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
