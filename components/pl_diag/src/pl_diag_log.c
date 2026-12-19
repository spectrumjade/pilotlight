/*
 * Log capture: ESP_LOG output still goes to the console, and a copy lands
 * in the ring. The hook runs in whichever task logs, so it keeps its stack
 * use small (one shared line buffer under the ring's lock) and gives up
 * rather than wait: lines logged from an ISR, before the scheduler runs,
 * or while another task holds the lock for more than a few ms are only
 * printed, not kept.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "pl_diag.h"

static pl_logring_t s_ring;
static SemaphoreHandle_t s_lock;
static vprintf_like_t s_prev;
static char s_line[PL_LOGRING_LINE_MAX + 2];
static const char *const *volatile s_mute_tags;
static volatile size_t s_mute_n;
static volatile int64_t s_mute_until;     /* esp_timer us */

void pl_diag_log_mute(const char *const *tags, size_t n, uint32_t ms) {
    s_mute_n = 0;
    s_mute_tags = tags;
    s_mute_until = esp_timer_get_time() + (int64_t)ms * 1000;
    s_mute_n = n;
}

/* Only while a mute is on: format the start of the line (enough for the
 * tag) and look at its tag. */
static bool muted(const char *fmt, va_list ap) {
    size_t n = s_mute_n;
    if (!n || esp_timer_get_time() >= s_mute_until) return false;
    char head[64];
    va_list copy;
    va_copy(copy, ap);
    int len = vsnprintf(head, sizeof(head), fmt, copy);
    va_end(copy);
    if (len <= 0) return false;
    size_t l = (size_t)len < sizeof(head) ? (size_t)len : sizeof(head) - 1;
    const char *const *tags = s_mute_tags;
    for (size_t i = 0; i < n; i++)
        if (pl_log_line_has_tag(head, l, tags[i])) return true;
    return false;
}

static int log_hook(const char *fmt, va_list ap) {
    if (muted(fmt, ap)) return 0;
    va_list copy;
    va_copy(copy, ap);
    int ret = s_prev ? s_prev(fmt, ap) : vprintf(fmt, ap);
    if (!xPortInIsrContext() && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING &&
        xSemaphoreTake(s_lock, pdMS_TO_TICKS(5)) == pdTRUE) {
        int n = vsnprintf(s_line, sizeof(s_line), fmt, copy);
        if (n > 0) {
            size_t len = (size_t)n < sizeof(s_line) ? (size_t)n : sizeof(s_line) - 1;
            uint64_t up_ms = (uint64_t)(esp_timer_get_time() / 1000);
            const char *p = s_line, *end = s_line + len;
            while (p < end) {                 /* one ring line per text line */
                const char *nl = memchr(p, '\n', (size_t)(end - p));
                size_t l = nl ? (size_t)(nl - p) : (size_t)(end - p);
                pl_logring_push(&s_ring, up_ms, p, l);
                p += l + 1;
            }
        }
        xSemaphoreGive(s_lock);
    }
    va_end(copy);
    return ret;
}

esp_err_t pl_diag_log_start(size_t ring_bytes) {
    if (s_lock) return ESP_ERR_INVALID_STATE;
    void *mem = heap_caps_malloc(ring_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) {                 /* no PSRAM: a smaller ring in internal RAM */
        ring_bytes /= 4;
        mem = malloc(ring_bytes);
    }
    if (!mem) return ESP_ERR_NO_MEM;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        free(mem);
        return ESP_ERR_NO_MEM;
    }
    pl_logring_init(&s_ring, mem, ring_bytes);
    s_prev = esp_log_set_vprintf(log_hook);
    return ESP_OK;
}

int pl_diag_log_read(uint32_t after, pl_logring_cb_t cb, void *ctx) {
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int n = pl_logring_read(&s_ring, after, cb, ctx);
    xSemaphoreGive(s_lock);
    return n;
}
