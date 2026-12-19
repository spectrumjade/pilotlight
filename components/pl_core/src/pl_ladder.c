#include "pl_ladder.h"
#include <string.h>
#include "pl_settings_schema.h"

/* ---- boot decision ---- */

pl_boot_out_t pl_boot_decide(const pl_boot_in_t *in) {
    pl_boot_out_t out = { PL_BOOT_NORMAL, false };
    if (!in->provisioned) {
        out.rescue_ap = true;           /* provisioning: the AP is how you set it up */
        return out;
    }
    unsigned k = in->lkg_after ? in->lkg_after : 1;
    unsigned r = in->rescue_after < k ? k : in->rescue_after;
    if (in->failed >= r + 2) {
        out.settings = PL_BOOT_SAFE;    /* even the fallbacks crash-loop */
        out.rescue_ap = true;
        return out;
    }
    if (in->failed < k) return out;
    /* At K, once: go back to the settings before a pending change, else
     * to last-known-good. With nothing (left) to fall back to, or from R
     * on, the rescue AP comes on. */
    if (in->failed == k && in->have_prev) out.settings = PL_BOOT_REVERT;
    else if (in->failed == k && in->lkg_differs) out.settings = PL_BOOT_USE_LKG;
    else if (!in->have_prev && !in->lkg_differs) out.rescue_ap = true;
    if (in->failed >= r) out.rescue_ap = true;
    return out;
}

/* ---- ladder ---- */

void pl_ladder_init(pl_ladder_t *l, const pl_ladder_cfg_t *cfg, uint8_t failed, uint32_t now) {
    memset(l, 0, sizeof(*l));
    l->cfg = *cfg;
    l->failed = failed;
    l->bad_since = now;
}

void pl_ladder_set_cfg(pl_ladder_t *l, const pl_ladder_cfg_t *cfg) {
    l->cfg = *cfg;
}

uint32_t pl_ladder_reboot_after(const pl_ladder_t *l) {
    uint64_t t = l->cfg.reboot_after_s;
    for (uint8_t i = 0; i < l->failed && t < l->cfg.reboot_after_max_s; i++) t <<= 1;
    if (t > l->cfg.reboot_after_max_s) t = l->cfg.reboot_after_max_s;
    if (t < l->cfg.reboot_after_s) t = l->cfg.reboot_after_s;
    return (uint32_t)t;
}

static bool ladder_paused(const pl_ladder_in_t *in) {
    return !in->provisioned || in->waiting_for_user || in->hold;
}

uint32_t pl_ladder_reboot_in(const pl_ladder_t *l, const pl_ladder_in_t *in, uint32_t now) {
    if (in->connected || ladder_paused(in)) return 0;
    uint32_t due = l->bad_since + pl_ladder_reboot_after(l);
    return due > now ? due - now : 1;
}

unsigned pl_ladder_step(pl_ladder_t *l, const pl_ladder_in_t *in, uint32_t now) {
    unsigned act = 0;
    if (in->connected) {
        if (!l->was_connected) {
            l->was_connected = true;
            l->connected_since = now;
            l->promoted = false;
        }
        uint32_t up = now - l->connected_since;
        if (!l->healthy && up >= l->cfg.healthy_after_s) {
            l->healthy = true;
            l->failed = 0;
            act |= PL_LADDER_HEALTHY;
        }
        if (!l->promoted && !in->hold && up >= l->cfg.lkg_promote_after_s) {
            l->promoted = true;
            if (!in->lkg_same) act |= PL_LADDER_PROMOTE_LKG;
        }
        return act;
    }
    if (l->was_connected) {
        l->was_connected = false;
        l->bad_since = now;
        l->last_restart = 0;
    }
    if (ladder_paused(in)) {
        /* the clock starts over once whatever paused it is resolved */
        l->bad_since = now;
        l->last_restart = 0;
        return 0;
    }
    uint32_t bad = now - l->bad_since;
    if (bad >= pl_ladder_reboot_after(l)) {
        if (!in->defer_reboot) act |= PL_LADDER_REBOOT;
        return act;
    }
    /* rung 1: only with an uplink, at most once per ml_restart_after_s */
    uint32_t since = l->last_restart ? now - l->last_restart : bad;
    if (in->uplink_up && l->cfg.ml_restart_after_s && since >= l->cfg.ml_restart_after_s) {
        l->last_restart = now;
        act |= PL_LADDER_ML_RESTART;
    }
    return act;
}

/* ---- auto-revert ---- */

unsigned pl_revert_need_for(unsigned changes) {
    unsigned need = 0;
    if (changes & (PL_CHANGE_TS | PL_CHANGE_UPLINK | PL_CHANGE_ETH)) need |= PL_REVERT_NEED_CONNECT;
    if (changes & PL_CHANGE_WEB) need |= PL_REVERT_NEED_CONFIRM;
    return need;
}

void pl_revert_start(pl_revert_t *r, unsigned need, uint32_t now, uint32_t window_s) {
    r->active = need != 0;
    r->need = need;
    r->started = now;
    r->deadline = now + window_s;
    r->spares_active = false;
}

bool pl_revert_active(const pl_revert_t *r) {
    return r->active;
}

uint32_t pl_revert_left(const pl_revert_t *r, uint32_t now) {
    return r->active && r->deadline > now ? r->deadline - now : 0;
}

pl_revert_result_t pl_revert_step(pl_revert_t *r, bool connected, uint32_t connected_since, uint32_t uplink_since,
                                  uint32_t now) {
    if (!r->active) return PL_REVERT_IDLE;
    /* a connection that predates the change proves nothing */
    bool fresh = connected_since > r->started ||
                 (uplink_since > r->started && now - uplink_since >= PL_REVERT_SETTLE_S) ||
                 (r->spares_active && uplink_since && uplink_since <= r->started &&
                  now - r->started >= PL_REVERT_SETTLE_S);
    if ((r->need & PL_REVERT_NEED_CONNECT) && connected && fresh) {
        r->need &= ~PL_REVERT_NEED_CONNECT;
    }
    if (!r->need) {
        r->active = false;
        return PL_REVERT_DONE;
    }
    if (now >= r->deadline) {
        r->active = false;
        r->need = 0;
        return PL_REVERT_TIMEOUT;
    }
    return PL_REVERT_WAITING;
}

void pl_revert_confirm(pl_revert_t *r) {
    r->need &= ~PL_REVERT_NEED_CONFIRM;
}

void pl_revert_clear(pl_revert_t *r) {
    memset(r, 0, sizeof(*r));
}

static uint32_t left_of(uint32_t elapsed) {
    return elapsed >= PL_RESCUE_AP_SETTLE_S ? 0 : PL_RESCUE_AP_SETTLE_S - elapsed;
}

uint32_t pl_rescue_ap_off_in(bool setup, uint32_t connected_for, uint32_t uplink_for, uint32_t quiet_for) {
    uint32_t left = connected_for ? left_of(connected_for) : PL_RESCUE_AP_KEEP;
    if (setup && uplink_for && quiet_for) {
        uint32_t a = left_of(uplink_for), b = left_of(quiet_for);
        uint32_t t = a > b ? a : b;
        if (t < left) left = t;
    }
    return left;
}

bool pl_setup_ap_wanted(bool provisioned, bool has_wifi, uint32_t no_uplink_for) {
    if (!provisioned) return true;
    return !has_wifi && no_uplink_for >= PL_SETUP_AP_GRACE_S;
}
