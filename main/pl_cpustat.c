/*
 * CPU load in the log, for measuring performance: every 5 s while a core is
 * more than 25% busy, the load of each core and the busiest tasks, as a
 * share of one core ("tcpip/0 70%": pinned to core 0, 70% of it). Built only
 * with FreeRTOS run-time statistics, which normal builds leave off (they
 * cost internal RAM); docs/BUILDING.md says how to turn them on.
 */
#include "pl_cpustat.h"
#include "sdkconfig.h"
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "cpu";

#define MAX_TASKS 48
#define PERIOD_MS 5000
#define TOP 8

typedef struct { TaskHandle_t h; configRUN_TIME_COUNTER_TYPE t; } prev_t;

static void cpustat_task(void *arg) {
    TaskStatus_t *st = heap_caps_malloc(MAX_TASKS * sizeof(*st), MALLOC_CAP_SPIRAM);
    prev_t *prev = heap_caps_calloc(MAX_TASKS, sizeof(*prev), MALLOC_CAP_SPIRAM);
    int nprev = 0;
    int64_t last = esp_timer_get_time();
    if (!st || !prev) vTaskDelete(NULL);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
        int n = uxTaskGetSystemState(st, MAX_TASKS, NULL);
        int64_t now = esp_timer_get_time();
        uint32_t wall = (uint32_t)(now - last);
        last = now;
        uint32_t d[MAX_TASKS];
        uint32_t idle[2] = { 0, 0 };
        for (int i = 0; i < n; i++) {
            d[i] = 0;
            for (int j = 0; j < nprev; j++)
                if (prev[j].h == st[i].xHandle) { d[i] = st[i].ulRunTimeCounter - prev[j].t; break; }
            if (!strncmp(st[i].pcTaskName, "IDLE", 4)) idle[st[i].pcTaskName[4] == '1'] = d[i];
        }
        for (int i = 0; i < n; i++) prev[i] = (prev_t){ st[i].xHandle, st[i].ulRunTimeCounter };
        bool first = nprev == 0;
        nprev = n;
        if (first || !wall) continue;
        int busy0 = 100 - (int)((uint64_t)idle[0] * 100 / wall);
        int busy1 = 100 - (int)((uint64_t)idle[1] * 100 / wall);
        if (busy0 < 25 && busy1 < 25) continue;
        char line[256];
        int len = snprintf(line, sizeof line, "core0 %d%% core1 %d%% |", busy0, busy1);
        for (int k = 0; k < TOP; k++) {
            int best = -1;
            for (int i = 0; i < n; i++)
                if (strncmp(st[i].pcTaskName, "IDLE", 4) && d[i] && (best < 0 || d[i] > d[best])) best = i;
            if (best < 0) break;
            int pct = (int)((uint64_t)d[best] * 100 / wall);
            if (pct < 1) break;
            BaseType_t core = xTaskGetCoreID(st[best].xHandle);
            len += snprintf(line + len, sizeof line - len, " %s%s %d%%", st[best].pcTaskName,
                            core == 0 ? "/0" : core == 1 ? "/1" : "", pct);
            d[best] = 0;
            if (len >= (int)sizeof line - 1) break;
        }
        ESP_LOGI(TAG, "%s", line);
    }
}

void pl_cpustat_start(void) {
    xTaskCreatePinnedToCore(cpustat_task, "pl_cpustat", 3072, NULL, 1, NULL, 1);
}
#else
void pl_cpustat_start(void) {}
#endif
