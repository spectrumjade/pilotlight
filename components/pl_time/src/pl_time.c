#include "pl_time.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "pl_clock.h"
#include "pl_settings_schema.h"
#include "pl_uplink.h"

static const char *TAG = "pl_time";

static const char *const SERVERS[] = { "time.cloudflare.com", "time.google.com" };
#define SERVER_COUNT (sizeof(SERVERS) / sizeof(SERVERS[0]))
_Static_assert(CONFIG_LWIP_SNTP_MAX_SERVERS >= SERVER_COUNT, "CONFIG_LWIP_SNTP_MAX_SERVERS is too small");

#define SYNC_MS   (60 * 60 * 1000)      /* the crystal drifts well under 0.1 s in an hour */
#define REJECT_MS (60 * 1000)           /* after an unbelievable answer */

static int64_t s_floor_s;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_synced_us;             /* esp_timer time of the last answer, 0 = none */
static bool s_rejecting;
static bool s_running;

static int64_t wall_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
}

/* Replaces ESP-IDF's weak function: lwIP's SNTP client calls it on lwIP's
 * thread with each answer, and reads the interval for the next request
 * right after. */
void sntp_sync_time(struct timeval *tv) {
    int64_t now = wall_us(), ntp = (int64_t)tv->tv_sec * 1000000 + tv->tv_usec;
    pl_clock_action_t act = pl_clock_decide(now, ntp, s_floor_s);
    if (act == PL_CLOCK_REJECT) {
        if (!s_rejecting) ESP_LOGW(TAG, "The NTP server's time is before this firmware was built; ignoring it");
        s_rejecting = true;
        esp_sntp_set_sync_interval(REJECT_MS);
        return;
    }
    s_rejecting = false;
    esp_sntp_set_sync_interval(SYNC_MS);
    int64_t off = ntp - now;
    if (act == PL_CLOCK_SLEW) {
        struct timeval d = { .tv_sec = off / 1000000, .tv_usec = off % 1000000 };
        if (adjtime(&d, NULL) != 0) act = PL_CLOCK_STEP;
    }
    if (act == PL_CLOCK_STEP) settimeofday(tv, NULL);

    portENTER_CRITICAL(&s_lock);
    bool first = s_synced_us == 0;
    s_synced_us = esp_timer_get_time();
    portEXIT_CRITICAL(&s_lock);

    if (first || act == PL_CLOCK_STEP) {
        char t[24];
        struct tm tm;
        time_t s = tv->tv_sec;
        gmtime_r(&s, &tm);
        strftime(t, sizeof(t), "%Y-%m-%d %H:%M:%S", &tm);
        ESP_LOGI(TAG, "Clock set over NTP: %s UTC", t);
    } else {
        ESP_LOGD(TAG, "NTP: clock was off by %" PRId64 " ms", off / 1000);
    }
}

/* lwIP keeps pointers to the names: alternate between two buffers, so the
 * one in use is never written to. */
static char s_names[2][PL_NTP_SERVER_MAX + 1];
static int s_cur;

static void use_server(const char *name) {
    int next = !s_cur;
    snprintf(s_names[next], sizeof(s_names[next]), "%s", name);
    s_cur = next;
    for (size_t i = 0; i < SERVER_COUNT; i++) {
        esp_sntp_setservername((u8_t)i, !name[0] ? SERVERS[i] : i == 0 ? s_names[next] : NULL);
    }
}

static void on_uplink(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (id != PL_UPLINK_EVT_UP) return;
    /* Also after an outage: don't wait for the hourly request or a long retry. */
    if (s_running) esp_sntp_stop();
    esp_sntp_init();
    s_running = true;
}

esp_err_t pl_time_start(const char *ntp_server) {
    const esp_app_desc_t *app = esp_app_get_description();
    s_floor_s = pl_clock_floor(app->date, app->time);
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_set_sync_interval(SYNC_MS);
    use_server(ntp_server);
    return esp_event_handler_register(PL_UPLINK_EVENT, PL_UPLINK_EVT_UP, on_uplink, NULL);
}

/* On the default event loop, as on_uplink(). */
void pl_time_set_server(const char *ntp_server) {
    if (strcmp(s_names[s_cur], ntp_server) == 0) return;
    if (s_running) esp_sntp_stop();
    use_server(ntp_server);
    if (s_running) esp_sntp_init();
}

void pl_time_get(pl_time_info_t *out) {
    memset(out, 0, sizeof(*out));
    int64_t now = wall_us(), up = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    int64_t synced = s_synced_us;
    portEXIT_CRITICAL(&s_lock);
    if (now >= s_floor_s * 1000000) {
        out->set = true;
        out->now_ms = now / 1000;
        out->boot_ms = (now - up) / 1000;
    }
    if (synced) {
        out->synced = true;
        out->synced_ago_s = (uint32_t)((up - synced) / 1000000);
    }
}
