#include "pl_uplink_pick.h"
#include "pl_test.h"

#define ETH 0
#define WIFI 1
#define HOLD 10000

static void test_none_up(void) {
    pl_uplink_cand_t c[2] = { 0 };
    uint32_t re = 99;
    PL_CHECK(pl_uplink_pick(c, 2, -1, 1000, HOLD, &re) == -1);
    PL_CHECK_EQ_U(re, 0);
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 1000, HOLD, &re) == -1);
}

static void test_first_up_is_used_at_once(void) {
    pl_uplink_cand_t c[2] = { { true, 5000 }, { false, 0 } };
    uint32_t re;
    /* nothing active: Ethernet straight away, however new */
    PL_CHECK(pl_uplink_pick(c, 2, -1, 5000, HOLD, &re) == ETH);
    PL_CHECK_EQ_U(re, 0);
    /* the active one went down: no hold either */
    c[WIFI] = (pl_uplink_cand_t){ false, 0 };
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 5000, HOLD, &re) == ETH);
}

static void test_failover_is_immediate(void) {
    pl_uplink_cand_t c[2] = { { false, 0 }, { true, 1000 } };
    uint32_t re;
    PL_CHECK(pl_uplink_pick(c, 2, ETH, 90000, HOLD, &re) == WIFI);
    PL_CHECK_EQ_U(re, 0);
}

static void test_failback_waits(void) {
    pl_uplink_cand_t c[2] = { { true, 50000 }, { true, 1000 } };
    uint32_t re;
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 50000, HOLD, &re) == WIFI);
    PL_CHECK_EQ_U(re, HOLD);
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 56000, HOLD, &re) == WIFI);
    PL_CHECK_EQ_U(re, 4000);
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 60000, HOLD, &re) == ETH);
    PL_CHECK_EQ_U(re, 0);
}

static void test_flapping_restarts_the_hold(void) {
    pl_uplink_cand_t c[2] = { { true, 50000 }, { true, 1000 } };
    uint32_t re;
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 58000, HOLD, &re) == WIFI);
    c[ETH] = (pl_uplink_cand_t){ true, 59000 };    /* bounced */
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 61000, HOLD, &re) == WIFI);
    PL_CHECK_EQ_U(re, 8000);
}

static void test_wifi_drops_during_hold(void) {
    pl_uplink_cand_t c[2] = { { true, 50000 }, { false, 0 } };
    uint32_t re;
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 52000, HOLD, &re) == ETH);
}

static void test_already_preferred(void) {
    pl_uplink_cand_t c[2] = { { true, 1000 }, { true, 2000 } };
    uint32_t re;
    PL_CHECK(pl_uplink_pick(c, 2, ETH, 2500, HOLD, &re) == ETH);
    PL_CHECK_EQ_U(re, 0);
}

static void test_wraparound(void) {
    pl_uplink_cand_t c[2] = { { true, UINT32_MAX - 1000 }, { true, 0 } };
    uint32_t re;
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 2000, HOLD, &re) == WIFI);
    PL_CHECK_EQ_U(re, HOLD - 3001);
    PL_CHECK(pl_uplink_pick(c, 2, WIFI, 9000, HOLD, &re) == ETH);
}

int main(void) {
    PL_TEST_RUN(test_none_up);
    PL_TEST_RUN(test_first_up_is_used_at_once);
    PL_TEST_RUN(test_failover_is_immediate);
    PL_TEST_RUN(test_failback_waits);
    PL_TEST_RUN(test_flapping_restarts_the_hold);
    PL_TEST_RUN(test_wifi_drops_during_hold);
    PL_TEST_RUN(test_already_preferred);
    PL_TEST_RUN(test_wraparound);
    PL_TEST_DONE();
}
