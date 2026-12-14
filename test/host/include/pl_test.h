/*
 * Minimal test helpers for the host tests: each test file is one executable
 * that returns non-zero if any check failed. Checks keep going after a
 * failure so one run shows every problem.
 */
#pragma once

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static int pl_test_failures;
static int pl_test_checks;

#define PL_CHECK(cond) do { \
    pl_test_checks++; \
    if (!(cond)) { \
        pl_test_failures++; \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

#define PL_CHECK_EQ_U(a, b) do { \
    uint64_t pl_a_ = (uint64_t)(a), pl_b_ = (uint64_t)(b); \
    pl_test_checks++; \
    if (pl_a_ != pl_b_) { \
        pl_test_failures++; \
        fprintf(stderr, "%s:%d: %s == %s failed: %" PRIu64 " != %" PRIu64 "\n", \
                __FILE__, __LINE__, #a, #b, pl_a_, pl_b_); \
    } \
} while (0)

#define PL_CHECK_STR(a, b) do { \
    const char *pl_a_ = (a), *pl_b_ = (b); \
    pl_test_checks++; \
    if (!pl_a_ || !pl_b_ || strcmp(pl_a_, pl_b_) != 0) { \
        pl_test_failures++; \
        fprintf(stderr, "%s:%d: %s == %s failed: \"%s\" != \"%s\"\n", __FILE__, __LINE__, \
                #a, #b, pl_a_ ? pl_a_ : "(null)", pl_b_ ? pl_b_ : "(null)"); \
    } \
} while (0)

#define PL_TEST_RUN(fn) do { fn(); } while (0)

#define PL_TEST_DONE() do { \
    printf("%d checks, %d failed\n", pl_test_checks, pl_test_failures); \
    return pl_test_failures ? 1 : 0; \
} while (0)
