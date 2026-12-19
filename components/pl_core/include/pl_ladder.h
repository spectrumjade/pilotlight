/*
 * The recovery state machines of docs/DESIGN.md 8.1 to 8.3, pure (no
 * ESP-IDF): what to do at boot after some failed boots, the runtime
 * ladder (restart MicroLink, reboot with backoff, mark healthy, promote
 * the settings to last-known-good), and the auto-revert window of a risky
 * settings change. The device shell (pl_recovery) feeds them inputs once a
 * second and carries out the actions. Times are seconds since boot.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- boot decision ---- */

typedef enum {
    PL_BOOT_NORMAL = 0,     /* load the current settings */
    PL_BOOT_REVERT,         /* a change was pending: go back to the settings before it */
    PL_BOOT_USE_LKG,        /* replace the current settings with last-known-good */
    PL_BOOT_SAFE,           /* defaults in RAM (NVS untouched) */
} pl_boot_settings_t;

typedef struct {
    uint8_t failed;         /* consecutive failed boots before this one */
    uint8_t lkg_after;      /* recovery.lkg_after_failed_boots (K) */
    uint8_t rescue_after;   /* recovery.rescue_after_failed_boots (R) */
    bool provisioned;       /* WiFi is configured */
    bool have_prev;         /* a change is pending and its "before" copy exists */
    bool lkg_differs;       /* a last-known-good copy exists and differs from the current one */
} pl_boot_in_t;

typedef struct {
    pl_boot_settings_t settings;
    bool rescue_ap;         /* start the rescue AP at boot */
} pl_boot_out_t;

/* K and R come from the settings, which a crash may be preventing us from
 * reading: the caller passes the stored values if it can, else defaults. */
pl_boot_out_t pl_boot_decide(const pl_boot_in_t *in);

/* ---- runtime ladder ---- */

typedef struct {
    uint32_t ml_restart_after_s;
    uint32_t reboot_after_s;
    uint32_t reboot_after_max_s;
    uint32_t healthy_after_s;
    uint32_t lkg_promote_after_s;
} pl_ladder_cfg_t;

typedef struct {
    bool provisioned;       /* nothing to recover on an unprovisioned device */
    bool uplink_up;
    bool connected;         /* MicroLink CONNECTED */
    bool waiting_for_user;  /* NEEDS_LOGIN / NEEDS_MACHINE_AUTH: rebooting can't help */
    bool hold;              /* a settings change is pending, or new firmware is on probation */
    bool defer_reboot;      /* firmware upload running, or someone is on the rescue AP */
    bool lkg_same;          /* the current settings already are the last-known-good */
} pl_ladder_in_t;

#define PL_LADDER_ML_RESTART   (1u << 0)
#define PL_LADDER_REBOOT       (1u << 1)
#define PL_LADDER_HEALTHY      (1u << 2)   /* clear the failed-boot count */
#define PL_LADDER_PROMOTE_LKG  (1u << 3)

typedef struct {
    pl_ladder_cfg_t cfg;
    uint8_t failed;          /* failed boots before this one (backoff exponent) */
    uint32_t bad_since;      /* start of the current not-connected stretch */
    uint32_t last_restart;   /* last rung-1 restart (0: none yet) */
    uint32_t connected_since;
    bool was_connected;
    bool healthy;            /* reported this boot */
    bool promoted;           /* in this connected stretch */
} pl_ladder_t;

void pl_ladder_init(pl_ladder_t *l, const pl_ladder_cfg_t *cfg, uint8_t failed, uint32_t now);

/* New settings (recovery.* changed): keeps the timers. */
void pl_ladder_set_cfg(pl_ladder_t *l, const pl_ladder_cfg_t *cfg);

/* One step; returns PL_LADDER_* bits to carry out. */
unsigned pl_ladder_step(pl_ladder_t *l, const pl_ladder_in_t *in, uint32_t now);

/* How long rung 2 waits on this boot: reboot_after_s << failed, capped. */
uint32_t pl_ladder_reboot_after(const pl_ladder_t *l);

/* Seconds until the next reboot (0 if none is scheduled now). */
uint32_t pl_ladder_reboot_in(const pl_ladder_t *l, const pl_ladder_in_t *in, uint32_t now);

/* ---- auto-revert of a risky settings change ---- */

#define PL_REVERT_NEED_CONNECT  (1u << 0)   /* Tailscale must connect again after the change */
#define PL_REVERT_NEED_CONFIRM  (1u << 1)   /* a request must confirm it (web access changes) */

typedef enum {
    PL_REVERT_IDLE = 0,
    PL_REVERT_WAITING,
    PL_REVERT_DONE,          /* conditions met: keep the change */
    PL_REVERT_TIMEOUT,       /* go back */
} pl_revert_result_t;

typedef struct {
    bool active;
    unsigned need;           /* PL_REVERT_NEED_* still outstanding */
    uint32_t started, deadline;
    bool spares_active;      /* the change leaves the uplink in use alone (set after start) */
} pl_revert_t;

/* Which safety net a change (PL_CHANGE_* bits) needs: 0 for none. */
unsigned pl_revert_need_for(unsigned changes);

void pl_revert_start(pl_revert_t *r, unsigned need, uint32_t now, uint32_t window_s);
bool pl_revert_active(const pl_revert_t *r);
uint32_t pl_revert_left(const pl_revert_t *r, uint32_t now);

/* Tailscale counts as reconnected after the change if it is CONNECTED now
 * and either became so after the change started (connected_since), or the
 * uplink came back up, or another uplink took over, after the change
 * (uplink_since: when the uplink in use last changed) and it has been
 * PL_REVERT_SETTLE_S since: MicroLink can stay CONNECTED through a WiFi
 * reconnect or a switch of uplink. A change that spares the uplink in use
 * (spares_active: the WiFi settings while on Ethernet) needs only that
 * uplink to stay in use, connected, for PL_REVERT_SETTLE_S: reachability
 * never depended on it. Times of 0 mean "never". */
#define PL_REVERT_SETTLE_S 15
pl_revert_result_t pl_revert_step(pl_revert_t *r, bool connected, uint32_t connected_since, uint32_t uplink_since,
                                  uint32_t now);

/* A confirming request arrived. */
void pl_revert_confirm(pl_revert_t *r);

void pl_revert_clear(pl_revert_t *r);

/* ---- when a setup or recovery access point turns off ---- */

/* Any such AP goes once Tailscale has been connected for PL_RESCUE_AP_SETTLE_S
 * (time to read the result). The setup AP (`setup`) also goes once the uplink
 * has been up and nobody has been joined to the AP for that long each: WiFi
 * was set over Improv or the console, or whoever used the setup page has left.
 * The recovery AP doesn't: working WiFi says nothing about what failed.
 * connected_for / uplink_for: seconds, 0 = not connected / not up.
 * quiet_for: seconds since a client was last joined, 0 = one is joined now.
 * Returns the seconds left, 0 = off now, PL_RESCUE_AP_KEEP = no deadline. */
#define PL_RESCUE_AP_SETTLE_S 60
#define PL_RESCUE_AP_KEEP     UINT32_MAX
uint32_t pl_rescue_ap_off_in(bool setup, uint32_t connected_for, uint32_t uplink_for, uint32_t quiet_for);

/* ---- when the setup access point comes on ----
 * On a device with no way onto the network (no WiFi settings, and no
 * Ethernet or Ethernet turned off): at once. On one with Ethernet but no WiFi
 * settings: once no uplink has been up for PL_SETUP_AP_GRACE_S (the cable is
 * out; the grace covers DHCP at start). Devices with WiFi settings get only
 * the recovery and manual APs.
 * no_uplink_for: seconds without an uplink, 0 = one is up. */
#define PL_SETUP_AP_GRACE_S   20
bool pl_setup_ap_wanted(bool provisioned, bool has_wifi, uint32_t no_uplink_for);

#ifdef __cplusplus
}
#endif
