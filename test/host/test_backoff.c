#include "pl_backoff.h"
#include "pl_test.h"

static void test_doubles_then_caps(void) {
    pl_backoff_t b;
    pl_backoff_init(&b, 2000, 60000, 0);
    const uint32_t want[] = { 2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000 };
    for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
        PL_CHECK_EQ_U(pl_backoff_next(&b, 12345), want[i]);
    }
}

static void test_reset(void) {
    pl_backoff_t b;
    pl_backoff_init(&b, 100, 1000, 0);
    pl_backoff_next(&b, 0);
    pl_backoff_next(&b, 0);
    pl_backoff_reset(&b);
    PL_CHECK_EQ_U(pl_backoff_next(&b, 0), 100);
}

static void test_no_overflow_after_many_attempts(void) {
    pl_backoff_t b;
    pl_backoff_init(&b, 1000, UINT32_MAX, 0);
    uint32_t d = 0;
    for (int i = 0; i < 200; i++) d = pl_backoff_next(&b, 0);
    PL_CHECK_EQ_U(d, UINT32_MAX);
}

static void test_jitter_bounds(void) {
    pl_backoff_t b;
    pl_backoff_init(&b, 10000, 10000, 20);   /* always 10 s +/- 2 s */
    uint32_t lo = UINT32_MAX, hi = 0;
    uint32_t r = 1;
    for (int i = 0; i < 10000; i++) {
        r = r * 1103515245u + 12345u;         /* LCG: deterministic spread */
        uint32_t d = pl_backoff_next(&b, r);
        if (d < lo) lo = d;
        if (d > hi) hi = d;
    }
    PL_CHECK(lo >= 8000);
    PL_CHECK(hi <= 12000);
    PL_CHECK(lo < 8200);                       /* both ends are actually reached */
    PL_CHECK(hi > 11800);
    /* extremes of rand32 map to the ends of the range */
    pl_backoff_reset(&b);
    PL_CHECK_EQ_U(pl_backoff_next(&b, 0), 8000);
    PL_CHECK_EQ_U(pl_backoff_next(&b, 4000), 12000);
}

static void test_never_zero(void) {
    pl_backoff_t b;
    pl_backoff_init(&b, 1, 1, 100);            /* 1 ms +/- 1 ms could hit 0 */
    for (uint32_t r = 0; r < 10; r++) PL_CHECK(pl_backoff_next(&b, r) >= 1);
}

static void test_fixups(void) {
    pl_backoff_t b;
    pl_backoff_init(&b, 0, 0, 250);
    PL_CHECK_EQ_U(b.base_ms, 1);
    PL_CHECK_EQ_U(b.max_ms, 1);
    PL_CHECK_EQ_U(b.jitter_pct, 100);
    pl_backoff_init(&b, 5000, 1000, 0);
    PL_CHECK_EQ_U(b.max_ms, 5000);
    PL_CHECK_EQ_U(pl_backoff_next(&b, 0), 5000);
}

int main(void) {
    PL_TEST_RUN(test_doubles_then_caps);
    PL_TEST_RUN(test_reset);
    PL_TEST_RUN(test_no_overflow_after_many_attempts);
    PL_TEST_RUN(test_jitter_bounds);
    PL_TEST_RUN(test_never_zero);
    PL_TEST_RUN(test_fixups);
    PL_TEST_DONE();
}
