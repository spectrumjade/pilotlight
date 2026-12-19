/*
 * pl_uplink_pick: which uplink is active (docs/DESIGN.md 3.2).
 *
 * Uplinks are in priority order (Ethernet before WiFi). The first one that
 * is up wins, except that a higher-priority uplink that has just come up
 * waits hold_ms before it replaces a working one: a cable plugged in or a
 * switch restarting then costs one change of uplink, not several. With
 * nothing else up it is used at once.
 *
 * Pure C (host-tested); times are milliseconds since start.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool up;                 /* link up and an IPv4 address */
    uint32_t up_since_ms;    /* when it last came up (only read when up) */
} pl_uplink_cand_t;

/* Index of the uplink to use, or -1 if none is up. active is the current
 * one (-1 for none). *recheck_ms gets the time after which the answer
 * changes without any event (a hold running out), or 0. */
int pl_uplink_pick(const pl_uplink_cand_t *c, int n, int active, uint32_t now_ms, uint32_t hold_ms,
                   uint32_t *recheck_ms);

#ifdef __cplusplus
}
#endif
