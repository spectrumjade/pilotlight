/*
 * pl_time: the wall clock (docs/DESIGN.md 3.4). Set over SNTP when the
 * network comes up, then every hour. It survives a restart but not a power
 * cut; until it is set, only the time since start is known. Nothing here may
 * be used for timeouts: those use esp_timer, which never jumps.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call once, after the default event loop exists and before the uplink
 * starts. ntp_server: "" = the built-in public servers. */
esp_err_t pl_time_start(const char *ntp_server);

/* Follow a settings change: asks the new server at once. */
void pl_time_set_server(const char *ntp_server);

typedef struct {
    bool set;                   /* the two times below are valid */
    int64_t now_ms;             /* since 1970, UTC */
    int64_t boot_ms;            /* when this start happened, by the same clock */
    bool synced;                /* an NTP server answered since start */
    uint32_t synced_ago_s;
} pl_time_info_t;

void pl_time_get(pl_time_info_t *out);

#ifdef __cplusplus
}
#endif
