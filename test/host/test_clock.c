#include "pl_clock.h"
#include "pl_test.h"

#define S 1000000LL

static void test_epoch(void) {
    PL_CHECK(pl_clock_epoch(1970, 1, 1, 0, 0, 0) == 0);
    PL_CHECK(pl_clock_epoch(2000, 2, 29, 12, 0, 0) == 951825600);
    PL_CHECK(pl_clock_epoch(2025, 1, 1, 0, 0, 0) == 1735689600);
    PL_CHECK(pl_clock_epoch(2026, 12, 31, 23, 59, 59) == 1798761599);
    PL_CHECK(pl_clock_epoch(2038, 1, 19, 3, 14, 8) == 2147483648LL);
}

static void test_floor(void) {
    int64_t fallback = pl_clock_epoch(2025, 1, 1, 0, 0, 0);
    PL_CHECK(pl_clock_floor("Dec 15 2026", "12:34:56") == pl_clock_epoch(2026, 12, 14, 12, 34, 56));
    PL_CHECK(pl_clock_floor("Mar  1 2028", "00:00:00") == pl_clock_epoch(2028, 2, 29, 0, 0, 0));
    PL_CHECK(pl_clock_floor("Jan  1 1970", "00:00:00") == fallback);    /* reproducible builds */
    PL_CHECK(pl_clock_floor("", "") == fallback);
    PL_CHECK(pl_clock_floor(NULL, NULL) == fallback);
    PL_CHECK(pl_clock_floor("anF 15 2026", "12:34:56") == fallback);
    PL_CHECK(pl_clock_floor("Dec 99 2026", "12:34:56") == fallback);
}

static void test_decide(void) {
    const int64_t f = 1800000000, now = f + 5000;
    PL_CHECK(pl_clock_decide(12 * S, now * S, f) == PL_CLOCK_STEP);             /* not set yet */
    PL_CHECK(pl_clock_decide(12 * S, (f - 1) * S, f) == PL_CLOCK_REJECT);
    PL_CHECK(pl_clock_decide(now * S, 0, f) == PL_CLOCK_REJECT);
    PL_CHECK(pl_clock_decide(now * S, now * S + 40000, f) == PL_CLOCK_SLEW);
    PL_CHECK(pl_clock_decide(now * S, now * S - 999999, f) == PL_CLOCK_SLEW);
    PL_CHECK(pl_clock_decide(now * S, now * S + S, f) == PL_CLOCK_STEP);
    PL_CHECK(pl_clock_decide(now * S, (now - 3600) * S, f) == PL_CLOCK_STEP);
}

int main(void) {
    PL_TEST_RUN(test_epoch);
    PL_TEST_RUN(test_floor);
    PL_TEST_RUN(test_decide);
    PL_TEST_DONE();
}
