#include "pl_uplink_pick.h"

int pl_uplink_pick(const pl_uplink_cand_t *c, int n, int active, uint32_t now_ms, uint32_t hold_ms,
                   uint32_t *recheck_ms) {
    if (recheck_ms) *recheck_ms = 0;
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (c[i].up) {
            best = i;
            break;
        }
    }
    if (best < 0) return -1;
    bool active_ok = active >= 0 && active < n && c[active].up;
    if (active_ok && best < active) {
        uint32_t up_for = now_ms - c[best].up_since_ms;
        if (up_for < hold_ms) {
            if (recheck_ms) *recheck_ms = hold_ms - up_for;
            return active;
        }
    }
    return best;
}
