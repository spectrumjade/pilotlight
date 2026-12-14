/* Coredump access: the image ESP-IDF stores in the "coredump" partition. */
#include <stdio.h>
#include <string.h>
#include "esp_core_dump.h"
#include "esp_partition.h"
#include "pl_diag.h"

static const esp_partition_t *part(void) {
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
}

esp_err_t pl_diag_coredump_info(pl_diag_coredump_info_t *out) {
    memset(out, 0, sizeof(*out));
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_check() != ESP_OK || esp_core_dump_image_get(&addr, &size) != ESP_OK) {
        return ESP_OK;                    /* none (or an unreadable one): present = false */
    }
    out->present = true;
    out->size = size;
    esp_core_dump_summary_t *sum = calloc(1, sizeof(*sum));
    if (sum && esp_core_dump_get_summary(sum) == ESP_OK) {
        snprintf(out->task, sizeof(out->task), "%s", sum->exc_task);
        out->pc = sum->exc_pc;
        int depth = (int)sum->exc_bt_info.depth;
        if (depth > 16) depth = 16;
        memcpy(out->backtrace, sum->exc_bt_info.bt, (size_t)depth * sizeof(uint32_t));
        out->backtrace_depth = depth;
        out->backtrace_corrupted = sum->exc_bt_info.corrupted;
        snprintf(out->app_sha256, sizeof(out->app_sha256), "%s", (const char *)sum->app_elf_sha256);
    }
    free(sum);
    esp_core_dump_get_panic_reason(out->reason, sizeof(out->reason));
    return ESP_OK;
}

esp_err_t pl_diag_coredump_read(size_t offset, void *buf, size_t size) {
    size_t addr = 0, total = 0;
    const esp_partition_t *p = part();
    if (!p || esp_core_dump_image_get(&addr, &total) != ESP_OK) return ESP_ERR_NOT_FOUND;
    if (offset > total || size > total - offset) return ESP_ERR_INVALID_SIZE;
    return esp_partition_read(p, addr - p->address + offset, buf, size);
}

esp_err_t pl_diag_coredump_erase(void) {
    return esp_core_dump_image_erase();
}
