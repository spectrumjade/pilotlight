/* Web-server pure logic: IP literals, Host check, CSRF rule, login rate
 * limiter, sessions, log ring, generated passwords. */
#include <stdlib.h>
#include "pl_ipaddr.h"
#include "pl_logring.h"
#include "pl_password.h"
#include "pl_ratelimit.h"
#include "pl_session.h"
#include "pl_webcheck.h"
#include "pl_test.h"

static pl_ipaddr_t ip(const char *s) {
    pl_ipaddr_t a;
    if (!pl_ipaddr_parse(s, &a)) {
        fprintf(stderr, "bad test address %s\n", s);
        abort();
    }
    return a;
}

static void test_ipaddr(void) {
    pl_ipaddr_t a;
    PL_CHECK(pl_ipaddr_parse("192.168.7.140", &a) && a.family == 4 && a.a[3] == 140);
    PL_CHECK(pl_ipaddr_parse("0.0.0.0", &a));
    PL_CHECK(pl_ipaddr_parse("255.255.255.255", &a));
    PL_CHECK(!pl_ipaddr_parse("256.1.1.1", &a));
    PL_CHECK(!pl_ipaddr_parse("1.2.3", &a));
    PL_CHECK(!pl_ipaddr_parse("1.2.3.4.5", &a));
    PL_CHECK(!pl_ipaddr_parse("01.2.3.4", &a));          /* octal-looking */
    PL_CHECK(!pl_ipaddr_parse("1.2.3.4 ", &a));
    PL_CHECK(!pl_ipaddr_parse("", &a));
    PL_CHECK(!pl_ipaddr_parse("0x7f.0.0.1", &a));

    PL_CHECK(pl_ipaddr_parse("::", &a) && a.family == 6);
    PL_CHECK(pl_ipaddr_parse("::1", &a) && a.a[15] == 1 && pl_ipaddr_is_loopback(&a));
    PL_CHECK(pl_ipaddr_parse("fd7a:115c:a1e0::bb2e:5509", &a) && a.a[0] == 0xfd && a.a[15] == 0x09 &&
             a.a[14] == 0x55 && a.a[13] == 0x2e && a.a[6] == 0);
    PL_CHECK(pl_ipaddr_parse("1:2:3:4:5:6:7:8", &a) && a.a[15] == 8);
    PL_CHECK(pl_ipaddr_parse("1::", &a) && a.a[1] == 1);
    PL_CHECK(pl_ipaddr_parse("FE80::1", &a) && a.a[0] == 0xfe);
    PL_CHECK(pl_ipaddr_parse("::ffff:10.0.0.1", &a) && a.a[10] == 0xff && a.a[12] == 10);
    PL_CHECK(!pl_ipaddr_parse("1:2:3:4:5:6:7:8:9", &a));
    PL_CHECK(!pl_ipaddr_parse("1::2::3", &a));
    PL_CHECK(!pl_ipaddr_parse(":1", &a));
    PL_CHECK(!pl_ipaddr_parse("1:", &a));
    PL_CHECK(!pl_ipaddr_parse("1:2:3:4:5:6:7::8", &a));             /* "::" must stand for >= 1 group */
    PL_CHECK(pl_ipaddr_parse("1:2:3:4:5:6::8", &a) && a.a[13] == 0 && a.a[15] == 8);
    PL_CHECK(!pl_ipaddr_parse("12345::", &a));
    PL_CHECK(!pl_ipaddr_parse("g::", &a));
    PL_CHECK(!pl_ipaddr_parse("fe80::1%wlan0", &a));

    pl_ipaddr_t m = ip("::ffff:192.168.7.140"), v4 = ip("192.168.7.140");
    PL_CHECK(pl_ipaddr_equal(&m, &v4));
    PL_CHECK(pl_ipaddr_equal(&v4, &m));
    pl_ipaddr_t other = ip("192.168.7.141");
    PL_CHECK(!pl_ipaddr_equal(&m, &other));
    pl_ipaddr_t lo = ip("127.0.0.1"), lom = ip("::ffff:127.0.0.1");
    PL_CHECK(pl_ipaddr_is_loopback(&lo) && pl_ipaddr_is_loopback(&lom));
    PL_CHECK(!pl_ipaddr_is_loopback(&v4));
    pl_ipaddr_t h = pl_ipaddr_v4(0xc0a8078c);
    PL_CHECK(pl_ipaddr_equal(&h, &v4));
}

static void test_host_check(void) {
    const char *names[] = { "pilotlight-a03ba8", "pilotlight-a03ba8.local", "pl.tail1234.ts.net" };
    const size_t nn = 3;
    pl_ipaddr_t lan = ip("192.168.7.140"), lan_m = ip("::ffff:192.168.7.140");
    pl_ipaddr_t v6 = ip("fd7a:115c:a1e0::bb2e:5509");

    PL_CHECK(pl_host_check("192.168.7.140", &lan, names, nn));
    PL_CHECK(pl_host_check("192.168.7.140:80", &lan, names, nn));
    PL_CHECK(pl_host_check("192.168.7.140", &lan_m, names, nn));      /* dual-stack socket */
    PL_CHECK(!pl_host_check("192.168.7.141", &lan, names, nn));
    PL_CHECK(!pl_host_check("100.110.85.8", &lan, names, nn));       /* another of our addresses */
    PL_CHECK(!pl_host_check("192.168.7.140:", &lan, names, nn));
    PL_CHECK(!pl_host_check("192.168.7.140:0", &lan, names, nn));
    PL_CHECK(!pl_host_check("192.168.7.140:65536", &lan, names, nn));
    PL_CHECK(!pl_host_check("192.168.7.140:80x", &lan, names, nn));
    PL_CHECK(!pl_host_check("192.168.7.140.", &lan, names, nn));
    PL_CHECK(!pl_host_check("0192.168.7.140", &lan, names, nn));

    PL_CHECK(pl_host_check("[fd7a:115c:a1e0::bb2e:5509]", &v6, names, nn));
    PL_CHECK(pl_host_check("[FD7A:115C:A1E0:0:0:0:BB2E:5509]:80", &v6, names, nn));
    PL_CHECK(!pl_host_check("fd7a:115c:a1e0::bb2e:5509", &v6, names, nn));   /* no brackets */
    PL_CHECK(!pl_host_check("[fd7a:115c:a1e0::bb2e:5509%utun3]", &v6, names, nn));
    PL_CHECK(!pl_host_check("[fd7a:115c:a1e0::bb2e:5509", &v6, names, nn));
    PL_CHECK(!pl_host_check("[fd7a:115c:a1e0::bb2e:5509]x", &v6, names, nn));
    PL_CHECK(pl_host_check("[::ffff:192.168.7.140]", &lan, names, nn));      /* mapped literal = IPv4 */
    PL_CHECK(!pl_host_check("[192.168.7.140]", &lan, names, nn));

    PL_CHECK(pl_host_check("pilotlight-a03ba8", &lan, names, nn));
    PL_CHECK(pl_host_check("PilotLight-A03BA8:80", &lan, names, nn));
    PL_CHECK(pl_host_check("pilotlight-a03ba8.local.", &lan, names, nn));
    PL_CHECK(pl_host_check("pl.tail1234.ts.net", &v6, names, nn));
    PL_CHECK(!pl_host_check("pilotlight-a03ba8.evil.com", &lan, names, nn));
    PL_CHECK(!pl_host_check("deadbeef.cafe", &lan, names, nn));             /* rebinding-style */
    PL_CHECK(!pl_host_check("192.168.7.140.nip.io", &lan, names, nn));
    PL_CHECK(!pl_host_check("", &lan, names, nn));
    PL_CHECK(!pl_host_check(":80", &lan, names, nn));
    PL_CHECK(!pl_host_check(".", &lan, names, nn));
    PL_CHECK(!pl_host_check(NULL, &lan, names, nn));
    PL_CHECK(!pl_host_check("pilotlight-a03ba8", &lan, NULL, 0));
    char big[400];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    PL_CHECK(!pl_host_check(big, &lan, names, nn));
}

static void test_csrf(void) {
    PL_CHECK(pl_csrf_check("GET", NULL, NULL, 0, PL_BODY_NONE) == NULL);
    PL_CHECK(pl_csrf_check("HEAD", NULL, NULL, 0, PL_BODY_JSON) == NULL);
    PL_CHECK(pl_csrf_check("POST", NULL, "application/json", 2, PL_BODY_JSON) != NULL);
    PL_CHECK(pl_csrf_check("POST", "0", "application/json", 2, PL_BODY_JSON) != NULL);
    PL_CHECK(pl_csrf_check("POST", "1", "application/json", 2, PL_BODY_JSON) == NULL);
    PL_CHECK(pl_csrf_check("PATCH", "1", "Application/JSON; charset=utf-8", 2, PL_BODY_JSON) == NULL);
    PL_CHECK(pl_csrf_check("POST", "1", "text/plain", 2, PL_BODY_JSON) != NULL);
    PL_CHECK(pl_csrf_check("POST", "1", "application/x-www-form-urlencoded", 2, PL_BODY_JSON) != NULL);
    PL_CHECK(pl_csrf_check("POST", "1", "application/jsonx", 2, PL_BODY_JSON) != NULL);
    PL_CHECK(pl_csrf_check("POST", "1", NULL, 2, PL_BODY_JSON) != NULL);
    PL_CHECK(pl_csrf_check("POST", "1", NULL, 0, PL_BODY_JSON) == NULL);           /* no body = {} */
    PL_CHECK(pl_csrf_check("POST", "1", NULL, 0, PL_BODY_NONE) == NULL);
    PL_CHECK(pl_csrf_check("DELETE", "1", "application/json", 5, PL_BODY_NONE) != NULL);
    PL_CHECK(pl_csrf_check("POST", "1", "application/octet-stream", 1000, PL_BODY_BINARY) == NULL);
    PL_CHECK(pl_csrf_check("POST", "1", "application/octet-stream", 0, PL_BODY_BINARY) != NULL);
    PL_CHECK(pl_csrf_check("POST", "1", "application/json", 1000, PL_BODY_BINARY) != NULL);
    PL_CHECK(pl_csrf_check("POST", NULL, "application/octet-stream", 1000, PL_BODY_BINARY) != NULL);
}

static void test_ratelimit(void) {
    pl_ratelimit_t *rl = malloc(sizeof(*rl));
    pl_rl_init(rl);
    pl_ipaddr_t a = ip("192.168.7.20"), b = ip("192.168.7.21");
    uint32_t t = 1000;
    for (int i = 0; i < PL_RL_FREE; i++) {
        PL_CHECK_EQ_U(pl_rl_check(rl, &a, t), 0);
        PL_CHECK_EQ_U(pl_rl_failure(rl, &a, t), 0);
    }
    PL_CHECK_EQ_U(pl_rl_check(rl, &a, t), 0);
    PL_CHECK_EQ_U(pl_rl_failure(rl, &a, t), 2);       /* 6th failure: 2 s */
    PL_CHECK_EQ_U(pl_rl_check(rl, &a, t), 2);
    PL_CHECK_EQ_U(pl_rl_check(rl, &a, t + 1), 1);
    PL_CHECK_EQ_U(pl_rl_check(rl, &a, t + 2), 0);
    PL_CHECK_EQ_U(pl_rl_check(rl, &b, t), 0);          /* other source unaffected */
    PL_CHECK_EQ_U(pl_rl_failure(rl, &a, t + 2), 4);
    PL_CHECK_EQ_U(pl_rl_failure(rl, &a, t + 6), 8);
    uint32_t last = 0;
    for (int i = 0; i < 10; i++) last = pl_rl_failure(rl, &a, t + 20 + (uint32_t)i * 400);
    PL_CHECK_EQ_U(last, PL_RL_MAX_LOCK_S);
    pl_rl_success(rl, &a);
    PL_CHECK_EQ_U(pl_rl_check(rl, &a, t + 4000), 0);
    PL_CHECK_EQ_U(pl_rl_failure(rl, &a, t + 4000), 0);  /* counting starts over */

    /* forgotten after PL_RL_FORGET_S of quiet */
    pl_rl_init(rl);
    for (int i = 0; i < PL_RL_FREE; i++) pl_rl_failure(rl, &a, 100);
    PL_CHECK_EQ_U(pl_rl_failure(rl, &a, 100 + PL_RL_FORGET_S), 0);

    /* IPv6 sources share a /64; IPv4-mapped = IPv4 */
    pl_rl_init(rl);
    pl_ipaddr_t x1 = ip("2001:db8:1:200::1"), x2 = ip("2001:db8:1:200:abcd::2");
    pl_ipaddr_t y = ip("2001:db8:1:201::1");
    for (int i = 0; i < PL_RL_FREE; i++) pl_rl_failure(rl, &x1, 50);
    PL_CHECK(pl_rl_failure(rl, &x2, 50) > 0);
    PL_CHECK(pl_rl_check(rl, &x1, 50) > 0);
    PL_CHECK_EQ_U(pl_rl_check(rl, &y, 50), 0);
    pl_ipaddr_t am = ip("::ffff:192.168.7.20");
    for (int i = 0; i < PL_RL_FREE; i++) pl_rl_failure(rl, &a, 60);
    PL_CHECK(pl_rl_failure(rl, &am, 60) > 0);

    /* global: PL_RL_GLOBAL failures from many sources within a minute */
    pl_rl_init(rl);
    uint32_t w = 0;
    for (int i = 0; i < PL_RL_GLOBAL; i++) {
        pl_ipaddr_t s = pl_ipaddr_v4(0x0a000001u + (uint32_t)i);
        w = pl_rl_failure(rl, &s, 500 + (uint32_t)i);
    }
    PL_CHECK_EQ_U(w, PL_RL_GLOBAL_LOCK_S);
    PL_CHECK(pl_rl_check(rl, &b, 530) > 0);
    PL_CHECK_EQ_U(pl_rl_check(rl, &b, 529 + PL_RL_GLOBAL_LOCK_S + 1), 0);

    /* a full table evicts unlocked slots before locked ones */
    pl_rl_init(rl);
    for (int i = 0; i < PL_RL_FREE + 1; i++) pl_rl_failure(rl, &a, 10);    /* a locked */
    for (int i = 0; i < 40; i++) {
        pl_ipaddr_t s = pl_ipaddr_v4(0xc0a80001u + (uint32_t)i);
        pl_rl_failure(rl, &s, 11);
    }
    PL_CHECK(pl_rl_check(rl, &a, 11) > 0);

    /* clock wrap */
    pl_rl_init(rl);
    for (int i = 0; i < PL_RL_FREE; i++) pl_rl_failure(rl, &a, 0xFFFFFFFFu);
    PL_CHECK_EQ_U(pl_rl_failure(rl, &a, 0xFFFFFFFFu), 2);
    PL_CHECK_EQ_U(pl_rl_check(rl, &a, 0), 1);
    PL_CHECK_EQ_U(pl_rl_check(rl, &a, 1), 0);
    free(rl);
}

static void test_sessions(void) {
    pl_sessions_t t;
    pl_sessions_init(&t);
    uint8_t tok[PL_SESSION_MAX + 1][PL_SESSION_TOKEN_LEN];
    char hex[PL_SESSION_MAX + 1][PL_SESSION_HEX_LEN + 1];
    for (int i = 0; i <= PL_SESSION_MAX; i++) memset(tok[i], 0x10 * (i + 1) + 1, PL_SESSION_TOKEN_LEN);

    pl_sessions_create(&t, tok[0], 100, hex[0]);
    PL_CHECK_STR(hex[0], "11111111111111111111111111111111");
    PL_CHECK_EQ_U(pl_sessions_check(&t, hex[0], 101), 0);
    PL_CHECK(pl_sessions_check(&t, "11111111111111111111111111111112", 101) < 0);
    PL_CHECK(pl_sessions_check(&t, "1111111111111111111111111111111", 101) < 0);
    PL_CHECK(pl_sessions_check(&t, "1111111111111111111111111111111G", 101) < 0);
    PL_CHECK(pl_sessions_check(&t, "", 101) < 0);
    PL_CHECK(pl_sessions_check(&t, NULL, 101) < 0);

    /* idle expiry, refreshed by use */
    PL_CHECK(pl_sessions_check(&t, hex[0], 101 + PL_SESSION_IDLE_S - 1) >= 0);
    PL_CHECK(pl_sessions_check(&t, hex[0], 101 + 2 * PL_SESSION_IDLE_S - 2) >= 0);
    PL_CHECK(pl_sessions_check(&t, hex[0], 101 + 3 * PL_SESSION_IDLE_S) < 0);

    /* absolute expiry despite activity */
    pl_sessions_init(&t);
    pl_sessions_create(&t, tok[0], 0, hex[0]);
    uint32_t now = 0;
    while (now + 1000 < PL_SESSION_ABS_S) {
        now += 1000;
        PL_CHECK(pl_sessions_check(&t, hex[0], now) >= 0);
    }
    PL_CHECK(pl_sessions_check(&t, hex[0], PL_SESSION_ABS_S) < 0);

    /* full table: the least recently used session ends */
    pl_sessions_init(&t);
    for (int i = 0; i < PL_SESSION_MAX; i++) pl_sessions_create(&t, tok[i], 10 + (uint32_t)i, hex[i]);
    pl_sessions_check(&t, hex[0], 20);            /* 0 is fresh again; 1 is now LRU */
    pl_sessions_create(&t, tok[PL_SESSION_MAX], 21, hex[PL_SESSION_MAX]);
    PL_CHECK(pl_sessions_check(&t, hex[0], 22) >= 0);
    PL_CHECK(pl_sessions_check(&t, hex[1], 22) < 0);
    PL_CHECK(pl_sessions_check(&t, hex[PL_SESSION_MAX], 22) >= 0);

    /* logout, and ending all others (password change) */
    PL_CHECK(pl_sessions_end(&t, hex[2]));
    PL_CHECK(!pl_sessions_end(&t, hex[2]));
    PL_CHECK(pl_sessions_check(&t, hex[2], 23) < 0);
    int keep = pl_sessions_check(&t, hex[3], 23);
    pl_sessions_end_all_except(&t, keep);
    PL_CHECK(pl_sessions_check(&t, hex[3], 24) >= 0);
    PL_CHECK(pl_sessions_check(&t, hex[0], 24) < 0);
    PL_CHECK(pl_sessions_check(&t, hex[PL_SESSION_MAX], 24) < 0);

    char b[PL_SESSION_HEX_LEN + 1];
    PL_CHECK(pl_session_bearer("Bearer 0123456789abcdef0123456789abcdef", b));
    PL_CHECK_STR(b, "0123456789abcdef0123456789abcdef");
    PL_CHECK(pl_session_bearer("bearer  0123456789abcdef0123456789abcdef ", b));
    PL_CHECK(!pl_session_bearer("Basic 0123456789abcdef0123456789abcdef", b));
    PL_CHECK(!pl_session_bearer("Bearer 0123", b));
    PL_CHECK(!pl_session_bearer("Bearer", b));
    PL_CHECK(!pl_session_bearer(NULL, b));
}

typedef struct {
    int n;
    uint32_t first, last;
    char last_text[300];
    int stop_after;
    uint64_t last_ms;
} collect_t;

static bool collect(void *ctx, uint32_t seq, uint64_t up_ms, const char *text) {
    collect_t *c = ctx;
    if (c->n == 0) c->first = seq;
    c->last = seq;
    c->last_ms = up_ms;
    snprintf(c->last_text, sizeof(c->last_text), "%s", text);
    c->n++;
    return c->stop_after == 0 || c->n < c->stop_after;
}

static void test_log_line_tag(void) {
    const char *l = "W (1234) w5500.mac: IPv6 multicast";
    PL_CHECK(pl_log_line_has_tag(l, strlen(l), "w5500.mac"));
    PL_CHECK(!pl_log_line_has_tag(l, strlen(l), "w5500"));          /* whole tag only */
    PL_CHECK(!pl_log_line_has_tag(l, strlen(l), "esp_eth"));
    PL_CHECK(pl_log_line_has_tag(l, 20, "w5500.mac"));                  /* cut after the colon */
    PL_CHECK(!pl_log_line_has_tag(l, 15, "w5500.mac"));                 /* cut inside the tag */
    const char *c = "\x1b[0;31mE (99) esp_eth: stop\x1b[0m\n";
    PL_CHECK(pl_log_line_has_tag(c, strlen(c), "esp_eth"));
    const char *t = "E (12:00:01.123) esp_netif_lwip: x";                /* clock timestamps */
    PL_CHECK(pl_log_line_has_tag(t, strlen(t), "esp_netif_lwip"));
    const char *o = "plain text: w5500.mac: (x) ";                       /* not a log line */
    PL_CHECK(!pl_log_line_has_tag(o, strlen(o), "w5500.mac"));
    PL_CHECK(!pl_log_line_has_tag("", 0, "x"));
}

static void test_logring(void) {
    static uint8_t mem[1024];
    pl_logring_t r;
    pl_logring_init(&r, mem, sizeof(mem));
    collect_t c = { 0 };
    PL_CHECK_EQ_U(pl_logring_read(&r, 0, collect, &c), 0);

    pl_logring_push(&r, 100, "I (100) pl_ts: hello\n", 21);
    pl_logring_push(&r, 100, "\n", 1);                                   /* skipped */
    pl_logring_push(&r, 0x1234567890, "\x1b[0;32mI (101) x: green\x1b[0m\r\n", 29);
    memset(&c, 0, sizeof(c));
    PL_CHECK_EQ_U(pl_logring_read(&r, 0, collect, &c), 2);
    PL_CHECK_EQ_U(c.first, 1);
    PL_CHECK_EQ_U(c.last, 2);
    PL_CHECK_STR(c.last_text, "I (101) x: green");
    PL_CHECK_EQ_U(c.last_ms, 0x1234567890);
    memset(&c, 0, sizeof(c));
    PL_CHECK_EQ_U(pl_logring_read(&r, 1, collect, &c), 1);
    PL_CHECK_EQ_U(c.first, 2);
    memset(&c, 0, sizeof(c));
    PL_CHECK_EQ_U(pl_logring_read(&r, 2, collect, &c), 0);

    /* overflow: old lines drop, sequence numbers keep counting, wrap-around reads intact */
    char line[300];
    for (int i = 0; i < 500; i++) {
        int n = snprintf(line, sizeof(line), "line %d %.*s", i, i % 60, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
        pl_logring_push(&r, (uint64_t)i * 1000, line, (size_t)n);
    }
    memset(&c, 0, sizeof(c));
    int n = pl_logring_read(&r, 0, collect, &c);
    PL_CHECK(n > 10 && n < 500);
    PL_CHECK_EQ_U(c.last, 502);
    PL_CHECK_EQ_U(c.first, r.first_seq);
    PL_CHECK_EQ_U(c.last_ms, 499000);
    PL_CHECK(strncmp(c.last_text, "line 499 ", 9) == 0);
    PL_CHECK(r.used <= r.size);

    /* stop early */
    memset(&c, 0, sizeof(c));
    c.stop_after = 3;
    PL_CHECK_EQ_U(pl_logring_read(&r, 0, collect, &c), 3);

    /* long lines are cut */
    memset(line, 'y', sizeof(line));
    pl_logring_push(&r, 7, line, sizeof(line));
    memset(&c, 0, sizeof(c));
    pl_logring_read(&r, 502, collect, &c);
    PL_CHECK_EQ_U(c.n, 1);
    PL_CHECK_EQ_U(strlen(c.last_text), PL_LOGRING_LINE_MAX);
}

static unsigned s_rnd_state = 1;
static void fake_random(void *buf, size_t len) {
    uint8_t *b = buf;
    for (size_t i = 0; i < len; i++) {
        s_rnd_state = s_rnd_state * 1103515245u + 12345u;
        b[i] = (uint8_t)(s_rnd_state >> 16);
    }
}
static void all_ff(void *buf, size_t len) {
    static int calls;
    memset(buf, ++calls < 3 ? 0xff : 0x00, len);     /* rejected twice, then 'a's */
}

static void test_password(void) {
    char pw[17];
    pl_password_generate(pw, 16, fake_random);
    PL_CHECK_EQ_U(strlen(pw), 16);
    for (int i = 0; i < 16; i++) PL_CHECK(strchr(PL_PASSWORD_ALPHABET, pw[i]) != NULL);
    pl_password_generate(pw, 12, all_ff);
    PL_CHECK_STR(pw, "aaaaaaaaaaaa");
    PL_CHECK(strpbrk(PL_PASSWORD_ALPHABET, "01lIOoS5Z2B8") == NULL);

    PL_CHECK(pl_const_time_streq("abc", "abc"));
    PL_CHECK(!pl_const_time_streq("abc", "abd"));
    PL_CHECK(!pl_const_time_streq("abc", "abcd"));
    PL_CHECK(!pl_const_time_streq("", "a"));
    PL_CHECK(pl_const_time_streq("", ""));
}

int main(void) {
    PL_TEST_RUN(test_ipaddr);
    PL_TEST_RUN(test_host_check);
    PL_TEST_RUN(test_csrf);
    PL_TEST_RUN(test_ratelimit);
    PL_TEST_RUN(test_sessions);
    PL_TEST_RUN(test_logring);
    PL_TEST_RUN(test_log_line_tag);
    PL_TEST_RUN(test_password);
    PL_TEST_DONE();
}
