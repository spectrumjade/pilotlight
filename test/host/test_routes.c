#include "pl_routes.h"
#include "pl_test.h"

static bool check(const char *s, pl_route_family_t *fam, char *canon, char *err) {
    return pl_route_check(s, fam, canon, PL_ROUTE_STR_MAX, err, 128);
}

static void test_single(void) {
    pl_route_family_t f;
    char canon[PL_ROUTE_STR_MAX], err[128];
    PL_CHECK(check("192.168.1.0/24", &f, canon, err));
    PL_CHECK_EQ_U(f, PL_ROUTE_V4);
    PL_CHECK_STR(canon, "192.168.1.0/24");
    PL_CHECK(check("10.0.0.5/32", &f, canon, err));
    PL_CHECK(check("fd12:3456::/64", &f, canon, err));
    PL_CHECK_EQ_U(f, PL_ROUTE_V6);
    PL_CHECK_STR(canon, "fd12:3456::/64");
    PL_CHECK(check("FD12:3456:0:0::/64", &f, canon, err));
    PL_CHECK_STR(canon, "fd12:3456::/64");

    PL_CHECK(!check("192.168.1.5/24", &f, canon, err));
    PL_CHECK(strstr(err, "192.168.1.0/24") != NULL);       /* suggests the fix */
    PL_CHECK(!check("fd12:3456::1/64", &f, canon, err));
    PL_CHECK(strstr(err, "fd12:3456::/64") != NULL);
    PL_CHECK(!check("192.168.1.0", &f, canon, err));         /* no length */
    PL_CHECK(!check("0.0.0.0/0", &f, canon, err));
    PL_CHECK(strstr(err, "exit_node") != NULL);
    PL_CHECK(!check("::/0", &f, canon, err));
    PL_CHECK(!check("10.0.0.0/33", &f, canon, err));
    PL_CHECK(!check("10.0.0/8", &f, canon, err));
    PL_CHECK(!check("10.0.0.0/8,10.1.0.0/16", &f, canon, err));
    PL_CHECK(!check("10.0.0.0/8 ", &f, canon, err));
    PL_CHECK(!check("", &f, canon, err));
    PL_CHECK(!check("fd12::/129", &f, canon, err));
    PL_CHECK(!check("fd12:::/64", &f, canon, err));
    PL_CHECK(!check("hello/8", &f, canon, err));
}

static void test_list(void) {
    char r[PL_ROUTES_MAX][PL_ROUTE_STR_MAX] = { "192.168.1.0/24", "fd12::/64" };
    pl_errors_t e;
    pl_errors_clear(&e);
    pl_routes_check_list((const char (*)[PL_ROUTE_STR_MAX])r, 2, true, "routing.subnet_routes", &e);
    PL_CHECK_EQ_U(e.count, 0);

    /* duplicate (different spelling, same prefix) */
    char d[PL_ROUTES_MAX][PL_ROUTE_STR_MAX] = { "fd12::/64", "fd12:0::/64" };
    pl_errors_clear(&e);
    pl_routes_check_list((const char (*)[PL_ROUTE_STR_MAX])d, 2, false, "r", &e);
    PL_CHECK_EQ_U(e.count, 1);
    PL_CHECK_STR(e.items[0].path, "r[1]");

    /* 8 IPv4 is fine; 8 + exit node is too many */
    char m[PL_ROUTES_MAX][PL_ROUTE_STR_MAX];
    for (int i = 0; i < 8; i++) snprintf(m[i], sizeof(m[i]), "10.%d.0.0/16", i);
    pl_errors_clear(&e);
    pl_routes_check_list((const char (*)[PL_ROUTE_STR_MAX])m, 8, false, "r", &e);
    PL_CHECK_EQ_U(e.count, 0);
    pl_errors_clear(&e);
    pl_routes_check_list((const char (*)[PL_ROUTE_STR_MAX])m, 8, true, "r", &e);
    PL_CHECK_EQ_U(e.count, 1);
    PL_CHECK_STR(e.items[0].path, "r");
}

static void test_build(void) {
    char r[PL_ROUTES_MAX][PL_ROUTE_STR_MAX] = { "192.168.1.0/24", "fd12::/64" };
    char out[PL_ROUTES_ML_STR_MAX];
    PL_CHECK_EQ_U(pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])r, 2, false, out, sizeof(out)), 24);
    PL_CHECK_STR(out, "192.168.1.0/24,fd12::/64");
    PL_CHECK(pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])r, 2, true, out, sizeof(out)) > 0);
    PL_CHECK_STR(out, "192.168.1.0/24,fd12::/64,0.0.0.0/0");
    PL_CHECK(pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])r, 0, true, out, sizeof(out)) > 0);
    PL_CHECK_STR(out, "0.0.0.0/0");
    PL_CHECK_EQ_U(pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])r, 0, false, out, sizeof(out)), 0);
    PL_CHECK_STR(out, "");
    /* too small a buffer */
    char tiny[10];
    PL_CHECK(pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])r, 2, false, tiny, sizeof(tiny)) < 0);
    /* nine IPv4 routes: MicroLink would refuse, so build refuses */
    char m[PL_ROUTES_MAX][PL_ROUTE_STR_MAX];
    for (int i = 0; i < 9; i++) snprintf(m[i], sizeof(m[i]), "10.%d.0.0/16", i);
    PL_CHECK(pl_routes_build((const char (*)[PL_ROUTE_STR_MAX])m, 9, false, out, sizeof(out)) < 0);
}

int main(void) {
    PL_TEST_RUN(test_single);
    PL_TEST_RUN(test_list);
    PL_TEST_RUN(test_build);
    PL_TEST_DONE();
}
