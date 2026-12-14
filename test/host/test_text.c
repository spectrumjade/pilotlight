#include "pl_text.h"
#include "pl_test.h"

static void test_hostname(void) {
    PL_CHECK(pl_text_hostname_ok("pilotlight-a1b2c3"));
    PL_CHECK(pl_text_hostname_ok("a"));
    PL_CHECK(pl_text_hostname_ok("0abc"));
    PL_CHECK(!pl_text_hostname_ok(""));
    PL_CHECK(!pl_text_hostname_ok("-abc"));
    PL_CHECK(!pl_text_hostname_ok("abc-"));
    PL_CHECK(!pl_text_hostname_ok("Abc"));        /* lowercase only */
    PL_CHECK(!pl_text_hostname_ok("a.b"));
    PL_CHECK(!pl_text_hostname_ok("a_b"));
    PL_CHECK(!pl_text_hostname_ok(NULL));
    char l63[64], l64[65];
    memset(l63, 'a', 63); l63[63] = 0;
    memset(l64, 'a', 64); l64[64] = 0;
    PL_CHECK(pl_text_hostname_ok(l63));
    PL_CHECK(!pl_text_hostname_ok(l64));
}

static void test_dns_name(void) {
    PL_CHECK(pl_text_dns_name_ok("headscale.example.com", 63));
    PL_CHECK(pl_text_dns_name_ok("Pilot-1.tail1234.ts.net", 63));
    PL_CHECK(pl_text_dns_name_ok("localhost", 63));
    PL_CHECK(!pl_text_dns_name_ok("", 63));
    PL_CHECK(!pl_text_dns_name_ok("a..b", 63));
    PL_CHECK(!pl_text_dns_name_ok(".a", 63));
    PL_CHECK(!pl_text_dns_name_ok("a.", 63));
    PL_CHECK(!pl_text_dns_name_ok("a.-b", 63));
    PL_CHECK(!pl_text_dns_name_ok("a b", 63));
    PL_CHECK(!pl_text_dns_name_ok("host:80", 63));
    PL_CHECK(!pl_text_dns_name_ok("abcdef", 5));
}

static void test_printable(void) {
    PL_CHECK(pl_text_printable("tskey-auth-k123", false));
    PL_CHECK(pl_text_printable("", false));
    PL_CHECK(!pl_text_printable("a b", false));
    PL_CHECK(pl_text_printable("a b", true));
    PL_CHECK(!pl_text_printable("a\tb", true));
    PL_CHECK(!pl_text_printable("caf\xc3\xa9", true));
}

static void test_hex(void) {
    uint8_t out[2];
    PL_CHECK(pl_text_hex_decode("a0Ff", out, 2));
    PL_CHECK_EQ_U(out[0], 0xa0);
    PL_CHECK_EQ_U(out[1], 0xff);
    PL_CHECK(!pl_text_hex_decode("a0f", out, 2));
    PL_CHECK(!pl_text_hex_decode("a0fg", out, 2));
    PL_CHECK(!pl_text_hex_decode("a0ff00", out, 2));
    PL_CHECK(pl_text_hex_decode("0011", NULL, 2));
}

static void test_ipv4(void) {
    uint32_t ip;
    PL_CHECK(pl_text_ipv4_parse("100.64.0.1", &ip));
    PL_CHECK_EQ_U(ip, 0x64400001u);
    PL_CHECK(pl_text_ipv4_parse("0.0.0.0", &ip));
    PL_CHECK(pl_text_ipv4_parse("255.255.255.255", &ip));
    PL_CHECK(!pl_text_ipv4_parse("256.0.0.1", &ip));
    PL_CHECK(!pl_text_ipv4_parse("1.2.3", &ip));
    PL_CHECK(!pl_text_ipv4_parse("1.2.3.4.5", &ip));
    PL_CHECK(!pl_text_ipv4_parse("1.2.3.4 ", &ip));
    PL_CHECK(!pl_text_ipv4_parse("1.2.3.1234", &ip));
    PL_CHECK(!pl_text_ipv4_parse("+1.2.3.4", &ip));
    PL_CHECK(!pl_text_ipv4_parse("", &ip));
    char buf[16];
    PL_CHECK_STR(pl_text_ipv4_format(0x64400001u, buf), "100.64.0.1");
    PL_CHECK_STR(pl_text_ipv4_format(0xffffffffu, buf), "255.255.255.255");
    PL_CHECK_STR(pl_text_ipv4_format(0, buf), "0.0.0.0");
}

static void test_lower(void) {
    char s[] = "AbC-9z";
    pl_text_lower(s);
    PL_CHECK_STR(s, "abc-9z");
}

int main(void) {
    PL_TEST_RUN(test_hostname);
    PL_TEST_RUN(test_dns_name);
    PL_TEST_RUN(test_printable);
    PL_TEST_RUN(test_hex);
    PL_TEST_RUN(test_ipv4);
    PL_TEST_RUN(test_lower);
    PL_TEST_DONE();
}
