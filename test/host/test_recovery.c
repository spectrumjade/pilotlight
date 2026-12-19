/* Recovery state machines (DESIGN 8), LED/button (9.5), Improv (9.3). */
#include "pl_improv.h"
#include "pl_ladder.h"
#include "pl_led.h"
#include "pl_settings_schema.h"
#include "pl_test.h"

static pl_boot_out_t decide(uint8_t failed, bool prov, bool prev, bool lkg) {
    pl_boot_in_t in = { .failed = failed, .lkg_after = 3, .rescue_after = 4, .provisioned = prov,
                        .have_prev = prev, .lkg_differs = lkg };
    return pl_boot_decide(&in);
}

static void test_boot(void) {
    pl_boot_out_t o = decide(0, false, false, false);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_NORMAL);
    PL_CHECK(o.rescue_ap);                                     /* provisioning AP */
    o = decide(9, false, false, false);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_NORMAL);                 /* nothing to protect */
    for (uint8_t f = 0; f < 3; f++) {
        o = decide(f, true, true, true);
        PL_CHECK_EQ_U(o.settings, PL_BOOT_NORMAL);
        PL_CHECK(!o.rescue_ap);
    }
    o = decide(3, true, true, true);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_REVERT);                 /* pending change: back to before it */
    PL_CHECK(!o.rescue_ap);
    o = decide(3, true, false, true);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_USE_LKG);
    PL_CHECK(!o.rescue_ap);
    o = decide(3, true, false, false);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_NORMAL);                 /* nothing to fall back to */
    PL_CHECK(o.rescue_ap);
    o = decide(4, true, false, false);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_NORMAL);
    PL_CHECK(o.rescue_ap);
    o = decide(4, true, false, true);                          /* past K: no second swap */
    PL_CHECK_EQ_U(o.settings, PL_BOOT_NORMAL);
    PL_CHECK(o.rescue_ap);
    o = decide(5, true, true, true);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_NORMAL);
    PL_CHECK(o.rescue_ap);
    o = decide(6, true, true, true);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_SAFE);
    PL_CHECK(o.rescue_ap);
    o = decide(200, true, false, false);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_SAFE);
    /* rescue_after < lkg_after is treated as equal */
    pl_boot_in_t in = { .failed = 2, .lkg_after = 2, .rescue_after = 1, .provisioned = true, .lkg_differs = true };
    o = pl_boot_decide(&in);
    PL_CHECK_EQ_U(o.settings, PL_BOOT_USE_LKG);
    PL_CHECK(o.rescue_ap);
}

static const pl_ladder_cfg_t CFG = { .ml_restart_after_s = 300, .reboot_after_s = 900, .reboot_after_max_s = 3600,
                                     .healthy_after_s = 60, .lkg_promote_after_s = 600 };

/* run from..to (inclusive) with fixed inputs; returns the union of actions and the first time of each */
static unsigned run(pl_ladder_t *l, const pl_ladder_in_t *in, uint32_t from, uint32_t to, uint32_t first[4]) {
    unsigned all = 0;
    for (uint32_t t = from; t <= to; t++) {
        unsigned a = pl_ladder_step(l, in, t);
        for (int b = 0; b < 4; b++) {
            if ((a & (1u << b)) && first && !first[b]) first[b] = t;
        }
        all |= a;
    }
    return all;
}

static void test_ladder(void) {
    pl_ladder_t l;
    uint32_t first[4] = { 0 };
    pl_ladder_in_t down = { .provisioned = true, .uplink_up = true };
    /* rung 1 at 300 and 600, reboot at 900 */
    pl_ladder_init(&l, &CFG, 0, 0);
    unsigned a = run(&l, &down, 1, 899, first);
    PL_CHECK_EQ_U(a, PL_LADDER_ML_RESTART);
    PL_CHECK_EQ_U(first[0], 300);
    PL_CHECK_EQ_U(pl_ladder_step(&l, &down, 900), PL_LADDER_REBOOT);
    PL_CHECK_EQ_U(pl_ladder_reboot_in(&l, &down, 100), 800);

    /* restarts counted: exactly two in 0..899 */
    pl_ladder_init(&l, &CFG, 0, 0);
    int restarts = 0;
    for (uint32_t t = 1; t < 900; t++) restarts += (pl_ladder_step(&l, &down, t) & PL_LADDER_ML_RESTART) != 0;
    PL_CHECK_EQ_U(restarts, 2);

    /* no uplink: no rung 1, reboot still */
    pl_ladder_in_t noup = { .provisioned = true };
    pl_ladder_init(&l, &CFG, 0, 0);
    PL_CHECK_EQ_U(run(&l, &noup, 1, 899, NULL), 0);
    PL_CHECK_EQ_U(pl_ladder_step(&l, &noup, 900), PL_LADDER_REBOOT);

    /* backoff: 900 << failed, capped at 3600 */
    pl_ladder_init(&l, &CFG, 1, 0);
    PL_CHECK_EQ_U(pl_ladder_reboot_after(&l), 1800);
    pl_ladder_init(&l, &CFG, 2, 0);
    PL_CHECK_EQ_U(pl_ladder_reboot_after(&l), 3600);
    pl_ladder_init(&l, &CFG, 40, 0);
    PL_CHECK_EQ_U(pl_ladder_reboot_after(&l), 3600);
    pl_ladder_init(&l, &CFG, 1, 0);
    PL_CHECK_EQ_U(run(&l, &noup, 1, 1799, NULL), 0);
    PL_CHECK_EQ_U(pl_ladder_step(&l, &noup, 1800), PL_LADDER_REBOOT);

    /* paused: unprovisioned, waiting for a login, a pending change */
    pl_ladder_in_t p1 = down, p2 = down, p3 = down;
    p1.provisioned = false;
    p2.waiting_for_user = true;
    p3.hold = true;
    pl_ladder_init(&l, &CFG, 0, 0);
    PL_CHECK_EQ_U(run(&l, &p1, 1, 5000, NULL), 0);
    PL_CHECK_EQ_U(run(&l, &p2, 5001, 10000, NULL), 0);
    PL_CHECK_EQ_U(run(&l, &p3, 10001, 15000, NULL), 0);
    PL_CHECK_EQ_U(pl_ladder_reboot_in(&l, &p3, 15000), 0);
    /* the clock restarts when the pause ends */
    PL_CHECK_EQ_U(run(&l, &down, 15001, 15299, NULL), 0);
    PL_CHECK_EQ_U(pl_ladder_step(&l, &down, 15300), PL_LADDER_ML_RESTART);

    /* deferred reboot: waits, then fires once the deferral ends */
    pl_ladder_in_t defer = noup;
    defer.defer_reboot = true;
    pl_ladder_init(&l, &CFG, 0, 0);
    PL_CHECK_EQ_U(run(&l, &defer, 1, 2000, NULL), 0);
    PL_CHECK_EQ_U(pl_ladder_step(&l, &noup, 2001), PL_LADDER_REBOOT);

    /* connected: healthy at 60 s (once), LKG at 600 s (once per stretch, not if same, not while held) */
    pl_ladder_in_t up = { .provisioned = true, .uplink_up = true, .connected = true };
    memset(first, 0, sizeof(first));
    pl_ladder_init(&l, &CFG, 2, 0);
    a = run(&l, &up, 10, 2000, first);
    PL_CHECK_EQ_U(a, PL_LADDER_HEALTHY | PL_LADDER_PROMOTE_LKG);
    PL_CHECK_EQ_U(first[2], 70);
    PL_CHECK_EQ_U(first[3], 610);
    PL_CHECK_EQ_U(l.failed, 0);
    PL_CHECK_EQ_U(pl_ladder_reboot_after(&l), 900);           /* backoff reset by healthy */
    /* lost, back: no second healthy, a new promotion */
    PL_CHECK_EQ_U(run(&l, &down, 2001, 2100, NULL), 0);
    memset(first, 0, sizeof(first));
    a = run(&l, &up, 2101, 3000, first);
    PL_CHECK_EQ_U(a, PL_LADDER_PROMOTE_LKG);
    PL_CHECK_EQ_U(first[3], 2701);
    /* not connected long enough to reboot after a loss: the clock started at the loss */
    PL_CHECK_EQ_U(run(&l, &down, 3001, 3299, NULL), 0);
    PL_CHECK_EQ_U(pl_ladder_step(&l, &down, 3301), PL_LADDER_ML_RESTART);

    pl_ladder_in_t same = up;
    same.lkg_same = true;
    pl_ladder_init(&l, &CFG, 0, 0);
    PL_CHECK_EQ_U(run(&l, &same, 1, 2000, NULL), PL_LADDER_HEALTHY);
    pl_ladder_in_t held = up;
    held.hold = true;
    pl_ladder_init(&l, &CFG, 0, 0);
    PL_CHECK_EQ_U(run(&l, &held, 1, 2000, NULL), PL_LADDER_HEALTHY);
    PL_CHECK_EQ_U(run(&l, &up, 2001, 2001, NULL), PL_LADDER_PROMOTE_LKG);   /* once released */
}

static void test_revert(void) {
    PL_CHECK_EQ_U(pl_revert_need_for(PL_CHANGE_LIVE), 0);
    PL_CHECK_EQ_U(pl_revert_need_for(PL_CHANGE_TS | PL_CHANGE_HOSTNAME), PL_REVERT_NEED_CONNECT);
    PL_CHECK_EQ_U(pl_revert_need_for(PL_CHANGE_UPLINK), PL_REVERT_NEED_CONNECT);
    PL_CHECK_EQ_U(pl_revert_need_for(PL_CHANGE_ETH), PL_REVERT_NEED_CONNECT);
    PL_CHECK_EQ_U(pl_revert_need_for(PL_CHANGE_WEB), PL_REVERT_NEED_CONFIRM);
    PL_CHECK_EQ_U(pl_revert_need_for(PL_CHANGE_WEB | PL_CHANGE_TS), PL_REVERT_NEED_CONFIRM | PL_REVERT_NEED_CONNECT);

    pl_revert_t r;
    pl_revert_clear(&r);
    PL_CHECK(!pl_revert_active(&r));
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 1, 0, 5), PL_REVERT_IDLE);

    /* connect: an old connection doesn't count, a new one does */
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT, 100, 180);
    PL_CHECK(pl_revert_active(&r));
    PL_CHECK_EQ_U(pl_revert_left(&r, 130), 150);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 0, 101), PL_REVERT_WAITING);
    PL_CHECK_EQ_U(pl_revert_step(&r, false, 0, 0, 120), PL_REVERT_WAITING);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 140, 0, 141), PL_REVERT_DONE);
    PL_CHECK(!pl_revert_active(&r));

    /* MicroLink stayed CONNECTED through a WiFi reconnect: the uplink coming back counts, after settling */
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT, 100, 180);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 110, 124), PL_REVERT_WAITING);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 110, 125), PL_REVERT_DONE);
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT, 100, 180);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 90, 200), PL_REVERT_WAITING);   /* uplink up from before */
    PL_CHECK_EQ_U(pl_revert_step(&r, false, 0, 110, 200), PL_REVERT_WAITING);  /* not connected */

    /* a change that spares the uplink in use (WiFi settings while on Ethernet):
     * that uplink staying in use, connected, for the settling time is enough */
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT, 100, 180);
    PL_CHECK(!r.spares_active);
    r.spares_active = true;
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 90, 114), PL_REVERT_WAITING);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 90, 115), PL_REVERT_DONE);
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT, 100, 180);
    r.spares_active = true;
    PL_CHECK_EQ_U(pl_revert_step(&r, false, 0, 90, 130), PL_REVERT_WAITING);   /* not connected */
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 0, 130), PL_REVERT_WAITING);    /* no uplink */
    /* the uplink in use changed after all: settle on the new one */
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 120, 130), PL_REVERT_WAITING);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 120, 135), PL_REVERT_DONE);
    /* turning Ethernet off while WiFi stands by: the switch to WiFi counts */
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT, 100, 180);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 90, 110), PL_REVERT_WAITING);    /* still on Ethernet */
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 50, 101, 116), PL_REVERT_DONE);      /* on WiFi for 15 s */

    /* timeout */
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT, 100, 180);
    PL_CHECK_EQ_U(pl_revert_step(&r, false, 0, 0, 279), PL_REVERT_WAITING);
    PL_CHECK_EQ_U(pl_revert_step(&r, false, 0, 0, 280), PL_REVERT_TIMEOUT);
    PL_CHECK(!pl_revert_active(&r));
    PL_CHECK_EQ_U(pl_revert_left(&r, 280), 0);

    /* both: connect alone isn't enough */
    pl_revert_start(&r, PL_REVERT_NEED_CONNECT | PL_REVERT_NEED_CONFIRM, 0, 60);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 10, 0, 11), PL_REVERT_WAITING);
    pl_revert_confirm(&r);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 10, 0, 12), PL_REVERT_DONE);
    /* confirm only */
    pl_revert_start(&r, PL_REVERT_NEED_CONFIRM, 0, 60);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 10, 0, 30), PL_REVERT_WAITING);
    PL_CHECK_EQ_U(pl_revert_step(&r, true, 10, 0, 60), PL_REVERT_TIMEOUT);
}

static void test_led(void) {
    pl_led_in_t in = { .led_enabled = true, .provisioned = true, .connected = true };
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_CONNECTED);
    in.led_enabled = false;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_OFF);
    in.connected = false;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_OFF);
    in.no_uplink_s = in.no_tailscale_s = PL_LED_PROBLEM_S;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_OFF);
    in.needs_login = true;                                   /* needs someone: shown even if off */
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_NEEDS_LOGIN);
    in.auth_failed = true;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_AUTH_FAILED);
    in.led_enabled = true;                                   /* without WiFi nobody can log in */
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_NO_UPLINK);
    in.provisioned = false;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_SETUP);
    in.provisioned = true;
    in.rescue_ap = true;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_SETUP);
    in.safe_mode = true;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_SAFE_MODE);
    in.updating = true;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_UPDATING);
    in.hold = 2;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_HOLD_RESCUE);
    in = (pl_led_in_t){ .led_enabled = true, .provisioned = true };
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_CONNECTING);
    in.no_uplink_s = PL_LED_PROBLEM_S - 1;                   /* a short dropout is no problem */
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_CONNECTING);
    in.no_uplink_s = 0;
    in.no_tailscale_s = PL_LED_PROBLEM_S;
    PL_CHECK_EQ_U(pl_led_pick(&in), PL_LED_NO_TAILSCALE);

    /* pattern duty: count "on" 100 ms samples over a period */
    const struct { pl_led_pattern_t p; unsigned n; } counts[] = {
        { PL_LED_NO_UPLINK, 1 }, { PL_LED_NO_TAILSCALE, 2 }, { PL_LED_NEEDS_LOGIN, 3 },
        { PL_LED_AUTH_FAILED, 3 }, { PL_LED_SAFE_MODE, 4 },
    };
    unsigned on;
    for (int i = 0; i < 5; i++) {
        on = 0;
        for (uint32_t ms = 0; ms < 2000; ms += 100) on += pl_led_on(counts[i].p, ms);
        PL_CHECK_EQ_U(on, counts[i].n);
    }
    on = 0;
    for (uint32_t ms = 0; ms < 5000; ms += 100) on += pl_led_on(PL_LED_CONNECTED, ms);
    PL_CHECK_EQ_U(on, 1);
    PL_CHECK(pl_led_on(PL_LED_CONNECTING, 0) && !pl_led_on(PL_LED_CONNECTING, 500));
    PL_CHECK(!pl_led_on(PL_LED_OFF, 0) && pl_led_on(PL_LED_HOLD, 12345));
    for (int p = PL_LED_OFF; p <= PL_LED_HOLD_RESET; p++) PL_CHECK((pl_led_color(p) != 0) == (p != PL_LED_OFF));
    PL_CHECK_STR(pl_led_name(PL_LED_SETUP), "setup");

    pl_button_t b;
    pl_button_init(&b);
    /* held since boot: ignored until released once */
    PL_CHECK_EQ_U(pl_button_step(&b, true, 0), PL_BUTTON_NONE);
    PL_CHECK_EQ_U(pl_button_step(&b, true, 20000), PL_BUTTON_NONE);
    PL_CHECK_EQ_U(pl_button_hold_level(&b, 20000), 0);
    PL_CHECK_EQ_U(pl_button_step(&b, false, 20100), PL_BUTTON_NONE);
    /* short press: nothing */
    pl_button_step(&b, true, 30000);
    PL_CHECK_EQ_U(pl_button_hold_level(&b, 31000), 1);
    PL_CHECK_EQ_U(pl_button_step(&b, false, 34900), PL_BUTTON_NONE);
    /* 5 s: rescue */
    pl_button_step(&b, true, 40000);
    PL_CHECK_EQ_U(pl_button_hold_level(&b, 45000), 2);
    PL_CHECK_EQ_U(pl_button_step(&b, false, 45000), PL_BUTTON_RESCUE);
    /* 15 s: factory reset */
    pl_button_step(&b, true, 50000);
    PL_CHECK_EQ_U(pl_button_hold_level(&b, 65000), 3);
    PL_CHECK_EQ_U(pl_button_step(&b, false, 65100), PL_BUTTON_FACTORY_RESET);
    PL_CHECK_EQ_U(pl_button_hold_level(&b, 65200), 0);
}

static pl_improv_result_t feed_all(pl_improv_parser_t *p, const uint8_t *buf, size_t len, pl_improv_frame_t *f,
                                   char *passed, size_t *npassed) {
    pl_improv_result_t last = PL_IMPROV_HOLD;
    for (size_t i = 0; i < len; i++) {
        uint8_t spill[8];
        size_t sl = 0;
        pl_improv_result_t r = pl_improv_feed(p, buf[i], f, spill, &sl);
        if (r == PL_IMPROV_PASS) {
            memcpy(passed + *npassed, spill, sl);
            *npassed += sl;
        }
        if (r != PL_IMPROV_HOLD) last = r;
    }
    passed[*npassed] = '\0';
    return last;
}

static void test_improv(void) {
    uint8_t buf[PL_IMPROV_FRAME_MAX];
    /* a state frame, checked byte by byte */
    size_t n = pl_improv_build_state(PL_IMPROV_STATE_PROVISIONED, buf);
    PL_CHECK_EQ_U(n, 11);
    PL_CHECK(memcmp(buf, "IMPROV\x01\x01\x01\x04", 10) == 0);
    uint8_t sum = 0;
    for (size_t i = 0; i < 10; i++) sum = (uint8_t)(sum + buf[i]);
    PL_CHECK_EQ_U(buf[10], sum);

    /* an RPC wifi command, as a client sends it, wrapped in console noise */
    uint8_t rpc[64];
    const char *ssid = "Home Net", *pw = "s3cret pw";
    size_t sl = strlen(ssid), pl = strlen(pw), k = 0;
    rpc[k++] = PL_IMPROV_CMD_WIFI;
    rpc[k++] = (uint8_t)(1 + sl + 1 + pl);
    rpc[k++] = (uint8_t)sl;
    memcpy(rpc + k, ssid, sl);
    k += sl;
    rpc[k++] = (uint8_t)pl;
    memcpy(rpc + k, pw, pl);
    k += pl;
    uint8_t frame[PL_IMPROV_FRAME_MAX];
    size_t fl = pl_improv_build(PL_IMPROV_TYPE_RPC, rpc, k, frame);

    uint8_t stream[256];
    size_t m = 0;
    memcpy(stream, "hIMPelp", 7);            /* a broken header inside typed text */
    m = 7;
    memcpy(stream + m, frame, fl);
    m += fl;
    memcpy(stream + m, "IIx", 3);
    m += 3;
    pl_improv_parser_t p;
    pl_improv_init(&p);
    pl_improv_frame_t f;
    char passed[64];
    size_t np = 0;
    pl_improv_result_t r = PL_IMPROV_HOLD;
    bool got = false;
    for (size_t i = 0; i < m; i++) {
        uint8_t spill[8];
        size_t s = 0;
        r = pl_improv_feed(&p, stream[i], &f, spill, &s);
        if (r == PL_IMPROV_PASS) {
            memcpy(passed + np, spill, s);
            np += s;
        }
        if (r == PL_IMPROV_FRAME) got = true;
    }
    passed[np] = '\0';
    PL_CHECK(got);
    PL_CHECK_STR(passed, "hIMPelpIIx");       /* everything that wasn't the frame */
    pl_improv_rpc_t cmd;
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&f, &cmd), PL_IMPROV_ERR_NONE);
    PL_CHECK_EQ_U(cmd.cmd, PL_IMPROV_CMD_WIFI);
    PL_CHECK_STR(cmd.ssid, "Home Net");
    PL_CHECK_STR(cmd.password, "s3cret pw");

    /* bad checksum and bad version are dropped, not passed */
    frame[fl - 1] ^= 1;
    np = 0;
    pl_improv_init(&p);
    PL_CHECK_EQ_U(feed_all(&p, frame, fl, &f, passed, &np), PL_IMPROV_BAD);
    PL_CHECK_EQ_U(np, 0);
    frame[fl - 1] ^= 1;
    frame[6] = 2;
    PL_CHECK_EQ_U(feed_all(&p, frame, fl, &f, passed, &np), PL_IMPROV_BAD);

    /* RPC validation */
    pl_improv_frame_t g = { .type = PL_IMPROV_TYPE_RPC, .len = 2, .data = { PL_IMPROV_CMD_GET_INFO, 0 } };
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&g, &cmd), PL_IMPROV_ERR_NONE);
    PL_CHECK_EQ_U(cmd.cmd, PL_IMPROV_CMD_GET_INFO);
    g.data[0] = 0x42;
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&g, &cmd), PL_IMPROV_ERR_UNKNOWN_RPC);
    g.data[0] = PL_IMPROV_CMD_NETWORK_STATE;
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&g, &cmd), PL_IMPROV_ERR_NONE);
    g.data[0] = PL_IMPROV_CMD_GET_STATE;
    g.data[1] = 3;                            /* length disagrees */
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&g, &cmd), PL_IMPROV_ERR_INVALID_RPC);
    pl_improv_frame_t w = { .type = PL_IMPROV_TYPE_RPC, .len = 5, .data = { PL_IMPROV_CMD_WIFI, 3, 0, 0, 0 } };
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&w, &cmd), PL_IMPROV_ERR_INVALID_RPC);   /* empty SSID */
    pl_improv_frame_t w2 = { .type = PL_IMPROV_TYPE_RPC, .len = 6, .data = { PL_IMPROV_CMD_WIFI, 4, 1, 'a', 5, 'x' } };
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&w2, &cmd), PL_IMPROV_ERR_INVALID_RPC);  /* password runs past the end */
    pl_improv_frame_t w3 = { .type = PL_IMPROV_TYPE_RPC, .len = 5, .data = { PL_IMPROV_CMD_WIFI, 3, 1, 'a', 0 } };
    PL_CHECK_EQ_U(pl_improv_parse_rpc(&w3, &cmd), PL_IMPROV_ERR_NONE);         /* open network */
    PL_CHECK_STR(cmd.ssid, "a");
    PL_CHECK_STR(cmd.password, "");

    /* result with strings */
    const char *strs[] = { "Pilot Light", "1.0", "ESP32-S3", "pilotlight-a03ba8" };
    n = pl_improv_build_result(PL_IMPROV_CMD_GET_INFO, strs, 4, buf);
    PL_CHECK(n > 0);
    PL_CHECK_EQ_U(buf[7], PL_IMPROV_TYPE_RESULT);
    PL_CHECK_EQ_U(buf[9], PL_IMPROV_CMD_GET_INFO);
    PL_CHECK_EQ_U(buf[10], buf[8] - 2);
    PL_CHECK_EQ_U(buf[11], 11);
    PL_CHECK(memcmp(buf + 12, "Pilot Light", 11) == 0);
    n = pl_improv_build_result(PL_IMPROV_CMD_GET_NETWORKS, NULL, 0, buf);     /* end of list */
    PL_CHECK_EQ_U(buf[8], 2);
    PL_CHECK_EQ_U(buf[10], 0);
    char big[300];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    const char *bs[] = { big };
    PL_CHECK_EQ_U(pl_improv_build_result(1, bs, 1, buf), 0);
}

static void test_setup_ap_wanted(void) {
    /* no way onto the network: at once, uplink or not */
    PL_CHECK(pl_setup_ap_wanted(false, false, 0));
    PL_CHECK(pl_setup_ap_wanted(false, false, 1));
    /* WiFi settings: never the setup AP */
    PL_CHECK(!pl_setup_ap_wanted(true, true, 0));
    PL_CHECK(!pl_setup_ap_wanted(true, true, 3600));
    /* Ethernet only: after the grace without an uplink */
    PL_CHECK(!pl_setup_ap_wanted(true, false, 0));
    PL_CHECK(!pl_setup_ap_wanted(true, false, PL_SETUP_AP_GRACE_S - 1));
    PL_CHECK(pl_setup_ap_wanted(true, false, PL_SETUP_AP_GRACE_S));
}

static void test_rescue_ap_off(void) {
    const uint32_t K = PL_RESCUE_AP_KEEP;
    /* nothing working yet: no deadline */
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 0, 0, 500), K);
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(false, 0, 0, 500), K);
    /* Tailscale connected: any AP goes after a minute */
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(false, 1, 100, 500), 59);
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(false, 60, 100, 0), 0);
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 60, 100, 0), 0);
    /* recovery AP: working WiFi alone isn't enough */
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(false, 0, 1000, 1000), K);
    /* setup AP, WiFi set over Improv: nobody joined, off a minute after WiFi is up */
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 0, 1, 300), 59);
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 0, 60, 300), 0);
    /* setup AP with someone joined: stays (waiting for Tailscale) */
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 0, 1000, 0), K);
    /* ... until a minute after they leave */
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 0, 1000, 10), 50);
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 0, 1000, 60), 0);
    /* the sooner of the two rules wins */
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 50, 30, 400), 10);
    PL_CHECK_EQ_U(pl_rescue_ap_off_in(true, 10, 55, 400), 5);
}

int main(void) {
    PL_TEST_RUN(test_boot);
    PL_TEST_RUN(test_ladder);
    PL_TEST_RUN(test_revert);
    PL_TEST_RUN(test_rescue_ap_off);
    PL_TEST_RUN(test_setup_ap_wanted);
    PL_TEST_RUN(test_led);
    PL_TEST_RUN(test_improv);
    PL_TEST_DONE();
}
