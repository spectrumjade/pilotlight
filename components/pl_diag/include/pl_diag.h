/*
 * Diagnostics: the log ring, ping, a TCP connect test and coredump access
 * (docs/DESIGN.md 6.3). All calls are blocking and meant for the web
 * server's task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_system.h"
#include "pl_logring.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Human-readable reset reason ("power-on", "panic", ...). */
const char *pl_diag_reset_reason_name(esp_reset_reason_t r);

/* ---- log ring ---- */

/* Start copying ESP_LOG output into a ring of ring_bytes (in PSRAM when
 * there is any). Call early: lines logged before are not captured. */
esp_err_t pl_diag_log_start(size_t ring_bytes);

/* Visit lines with seq > after (see pl_logring_read). The callback runs
 * with the ring locked: copy, don't log. Returns the number visited. */
int pl_diag_log_read(uint32_t after, pl_logring_cb_t cb, void *ctx);

/* Drop log lines from these tags, on the console and in the ring, for the
 * next ms milliseconds (a later call replaces the earlier one). For known,
 * harmless noise: ESP-IDF's per-tag log levels are off in this firmware
 * (CONFIG_LOG_TAG_LEVEL_IMPL_NONE), as each suppressed log call cost ~10 us
 * with them. tags must stay valid (a static array). */
void pl_diag_log_mute(const char *const *tags, size_t n, uint32_t ms);

/* ---- ping / TCP ---- */

#define PL_DIAG_PING_MAX 10

typedef struct {
    char addr[46];                      /* resolved target */
    int sent, received;
    int32_t rtt_ms[PL_DIAG_PING_MAX];   /* per probe, -1 = no reply */
    char error[64];                     /* set when the ping couldn't run */
} pl_diag_ping_t;

/* count 1..PL_DIAG_PING_MAX probes, 1 s timeout each. */
esp_err_t pl_diag_ping(const char *host, int count, pl_diag_ping_t *out);

typedef struct {
    char addr[46];
    bool ok;
    uint32_t ms;
    int err;                            /* errno on failure */
    char error[64];
} pl_diag_tcp_t;

/* Open (then close) a TCP connection. timeout_ms 100..10000. */
esp_err_t pl_diag_tcp(const char *host, uint16_t port, uint32_t timeout_ms, pl_diag_tcp_t *out);

/* GET /api/health on the device's own web server over loopback (3 s
 * timeouts): true on a complete 200 response. Exercises lwIP, httpd and
 * our handlers. Blocks the caller for up to ~6 s. */
bool pl_diag_web_self_check(void);

/* ---- coredump ---- */

typedef struct {
    bool present;
    size_t size;
    char task[16];
    uint32_t pc;
    uint32_t backtrace[16];
    int backtrace_depth;
    bool backtrace_corrupted;
    char app_sha256[65];                /* of the firmware that crashed */
    char reason[96];
} pl_diag_coredump_info_t;

esp_err_t pl_diag_coredump_info(pl_diag_coredump_info_t *out);

/* Read size bytes of the stored image at offset (raw format: what
 * espcoredump.py info_corefile --core-format raw expects). */
esp_err_t pl_diag_coredump_read(size_t offset, void *buf, size_t size);

esp_err_t pl_diag_coredump_erase(void);

#ifdef __cplusplus
}
#endif
