#include <stdlib.h>
#include "pl_netbrowse.h"
#include "pl_test.h"

static pl_netbrowse_t N;

static void test_merge(void) {
    pl_nb_clear(&N);
    pl_nb_host_t *h = pl_nb_host(&N, "NAS.local");
    PL_CHECK(h != NULL);
    PL_CHECK(pl_nb_host(&N, "nas") == h);
    PL_CHECK_STR(h->name, "NAS");
    PL_CHECK(pl_nb_host(&N, "") == NULL && pl_nb_host(&N, NULL) == NULL);
    pl_nb_add_service(&N, h, "_SMB._tcp", "Files", 445);
    pl_nb_add_service(&N, h, "_smb._tcp", "files", 445);       /* again, over IPv6 */
    pl_nb_add_service(&N, h, "_http._tcp", "Admin", 80);
    pl_nb_add_service(&N, h, "_http._tcp", "Admin", 8080);
    PL_CHECK_EQ_U(h->service_count, 3);
    pl_nb_host(&N, "apple-tv");
    pl_nb_sort(&N);
    PL_CHECK_EQ_U(N.count, 2);
    PL_CHECK_STR(N.hosts[0].name, "apple-tv");
    PL_CHECK_STR(N.hosts[1].services[0].type, "_http._tcp");
    PL_CHECK_EQ_U(N.hosts[1].services[0].port, 80);
    PL_CHECK_STR(N.hosts[1].services[2].type, "_smb._tcp");
    PL_CHECK(!N.truncated);
}

static void test_addresses(void) {
    static const uint8_t ll[16] = { 0xfe, 0x80, [15] = 1 }, ula[16] = { 0xfd, 1, [15] = 2 }, glob[16] = { 0x20, 1, [15] = 3 };
    pl_nb_clear(&N);
    pl_nb_host_t *h = pl_nb_host(&N, "a");
    PL_CHECK(!h->ipv4 && !h->has_ipv6);
    pl_nb_add_ipv4(h, 0xC0A80102);
    pl_nb_add_ipv4(h, 0x0A000001);
    PL_CHECK_EQ_U(h->ipv4, 0xC0A80102);
    pl_nb_add_ipv6(h, ll);
    pl_nb_add_ipv6(h, ula);
    pl_nb_add_ipv6(h, glob);
    pl_nb_add_ipv6(h, ll);
    PL_CHECK(h->has_ipv6 && memcmp(h->ipv6, ula, 16) == 0);
}

static void test_hostile_names(void) {
    pl_nb_clear(&N);
    PL_CHECK_STR(pl_nb_host(&N, "a\x1b[31m\nb")->name, "a?[31m?b");
    PL_CHECK_STR(pl_nb_host(&N, "caf\xc3\xa9")->name, "caf\xc3\xa9");
    PL_CHECK_STR(pl_nb_host(&N, "x\xff\xc3")->name, "x??");                   /* stray and cut off */
    PL_CHECK_STR(pl_nb_host(&N, "y\xc0\xaf")->name, "y??");                   /* overlong */
    PL_CHECK_STR(pl_nb_host(&N, "z\xed\xa0\x80")->name, "z???");              /* surrogate */
    PL_CHECK_STR(pl_nb_host(&N, "r\xe2\x80\xaetxt")->name, "r?txt");          /* right-to-left override */
    /* cut at a character boundary: 62 + a 2-byte character doesn't fit in 63 */
    char longname[80];
    memset(longname, 'n', sizeof(longname));
    memcpy(longname + 62, "\xc3\xa9", 3);
    PL_CHECK_EQ_U(strlen(pl_nb_host(&N, longname)->name), 62);
}

static void test_limits(void) {
    char n[32];
    pl_nb_clear(&N);
    for (int i = 0; i < PL_NB_MAX_HOSTS; i++) {
        snprintf(n, sizeof(n), "host-%d", i);
        PL_CHECK(pl_nb_host(&N, n) != NULL);
    }
    PL_CHECK(!N.truncated);
    PL_CHECK(pl_nb_host(&N, "host-5") != NULL && !N.truncated);
    PL_CHECK(pl_nb_host(&N, "one-more") == NULL && N.truncated);
    pl_nb_clear(&N);
    pl_nb_host_t *h = pl_nb_host(&N, "busy");
    PL_CHECK_EQ_U(h->service_count, 0);           /* reused slots start empty */
    for (int i = 0; i < PL_NB_MAX_SERVICES; i++) pl_nb_add_service(&N, h, "_http._tcp", "", (uint16_t)(i + 1));
    PL_CHECK(!N.truncated);
    pl_nb_add_service(&N, h, "_http._tcp", "", 999);
    PL_CHECK(N.truncated && h->service_count == PL_NB_MAX_SERVICES);
}

static void test_types(void) {
    static pl_nb_types_t t;
    PL_CHECK(pl_nb_add_type(&t, "_http", "_tcp"));
    PL_CHECK(pl_nb_add_type(&t, "_HTTP", "_TCP"));
    PL_CHECK_EQ_U(t.count, 1);
    PL_CHECK(pl_nb_add_type(&t, "_http", "_udp"));
    PL_CHECK_STR(t.types[1], "_http._udp");
    PL_CHECK(pl_nb_add_type(&t, "_fifteen-letters", "_tcp"));
    PL_CHECK_STR(t.types[2], "_fifteen-letters._tcp");
    PL_CHECK(!pl_nb_add_type(&t, "_sixteen--letters", "_tcp"));
    PL_CHECK(!pl_nb_add_type(&t, "http", "_tcp"));
    PL_CHECK(!pl_nb_add_type(&t, "_", "_tcp"));
    PL_CHECK(!pl_nb_add_type(&t, "_a.b", "_tcp"));
    PL_CHECK(!pl_nb_add_type(&t, "_http", "_sctp"));
    PL_CHECK(!pl_nb_add_type(&t, NULL, NULL));
    char n[16];
    for (int i = t.count; i < PL_NB_MAX_TYPES; i++) {
        snprintf(n, sizeof(n), "_t%d", i);
        PL_CHECK(pl_nb_add_type(&t, n, "_tcp"));
    }
    PL_CHECK(!pl_nb_add_type(&t, "_full", "_tcp"));
    PL_CHECK(pl_nb_add_type(&t, "_http", "_tcp"));
}

int main(void) {
    PL_TEST_RUN(test_merge);
    PL_TEST_RUN(test_addresses);
    PL_TEST_RUN(test_hostile_names);
    PL_TEST_RUN(test_limits);
    PL_TEST_RUN(test_types);
    PL_TEST_DONE();
}
