#include "pl_settings_schema.h"
#include "pl_test.h"
#include <stdlib.h>

static pl_settings_t D;   /* defaults */

static cJSON *J(const char *text) {
    cJSON *j = cJSON_Parse(text);
    if (!j) {
        fprintf(stderr, "bad test JSON: %s\n", text);
        abort();
    }
    return j;
}

/* Apply a patch; returns ok, fills out and errs. */
static bool patch(const pl_settings_t *cur, const char *text, pl_settings_t *out, pl_errors_t *e) {
    cJSON *p = J(text);
    pl_errors_clear(e);
    bool ok = pl_settings_apply_patch(cur, &D, p, out, e);
    cJSON_Delete(p);
    return ok;
}

static bool has_error(const pl_errors_t *e, const char *path) {
    for (int i = 0; i < e->count; i++) {
        if (strcmp(e->items[i].path, path) == 0) return true;
    }
    return false;
}

static void dump(const pl_errors_t *e) {
    for (int i = 0; i < e->count; i++) fprintf(stderr, "  %s: %s\n", e->items[i].path, e->items[i].msg);
}

static void test_defaults(void) {
    pl_errors_t e;
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_validate(&D, &e));
    dump(&e);
    PL_CHECK_STR(D.device.hostname, "pilotlight-a1b2c3");
    pl_settings_t s;
    pl_settings_defaults(&s, "Bad Name");
    PL_CHECK_STR(s.device.hostname, "pilotlight");
    PL_CHECK_EQ_U(s.wifi.count, 0);
    PL_CHECK(s.web.lan && s.web.tailnet);
}

static void test_roundtrip_with_secrets(void) {
    pl_settings_t s, back;
    pl_errors_t e;
    PL_CHECK(patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":\"hunter2hunter2\"},"
                       "{\"ssid\":\"Guest\",\"password\":\"\",\"hidden\":true}]},"
                       "\"tailscale\":{\"auth_key\":\"tskey-auth-secret\"},"
                       "\"routing\":{\"subnet_routes\":[\"192.168.1.0/24\"],\"exit_node\":true}}", &s, &e));
    dump(&e);
    cJSON *j = pl_settings_to_json(&s, true);
    PL_CHECK(j != NULL);
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_from_json(j, &D, true, &back, &e));
    PL_CHECK(pl_settings_equal(&s, &back));
    PL_CHECK_STR(back.wifi.networks[0].password, "hunter2hunter2");
    PL_CHECK(back.wifi.networks[1].hidden);
    cJSON_Delete(j);
}

static void test_redaction(void) {
    pl_settings_t s;
    pl_errors_t e;
    PL_CHECK(patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":\"hunter2hunter2\"},"
                       "{\"ssid\":\"Open\"}]},\"tailscale\":{\"auth_key\":\"tskey-auth-secret\"}}", &s, &e));
    cJSON *j = pl_settings_to_json(&s, false);
    char *text = cJSON_PrintUnformatted(j);
    PL_CHECK(text && strstr(text, "hunter2") == NULL);
    PL_CHECK(text && strstr(text, "tskey") == NULL);
    PL_CHECK(text && strstr(text, "\"password\":{\"set\":true}") != NULL);
    PL_CHECK(text && strstr(text, "\"password\":{\"set\":false}") != NULL);
    PL_CHECK(text && strstr(text, "\"auth_key\":{\"set\":true}") != NULL);
    cJSON_free(text);

    /* A redacted document fed back as a patch keeps every secret. */
    pl_settings_t again;
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_apply_patch(&s, &D, j, &again, &e));
    dump(&e);
    PL_CHECK(pl_settings_equal(&s, &again));
    cJSON_Delete(j);
}

static void test_secret_rules(void) {
    pl_settings_t s, t;
    pl_errors_t e;
    PL_CHECK(patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":\"hunter2hunter2\"}]},"
                       "\"tailscale\":{\"auth_key\":\"tskey-1\"}}", &s, &e));

    /* Reordering/adding networks: password kept by SSID, new network gets none. */
    PL_CHECK(patch(&s, "{\"wifi\":{\"networks\":[{\"ssid\":\"Cafe\"},{\"ssid\":\"Home\",\"hidden\":true}]}}", &t, &e));
    dump(&e);
    PL_CHECK_STR(t.wifi.networks[0].ssid, "Cafe");
    PL_CHECK_STR(t.wifi.networks[0].password, "");
    PL_CHECK_STR(t.wifi.networks[1].password, "hunter2hunter2");
    PL_CHECK(t.wifi.networks[1].hidden);

    /* {"set":true} keeps; "" clears; a new value replaces. */
    PL_CHECK(patch(&s, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":{\"set\":true}}]}}", &t, &e));
    PL_CHECK_STR(t.wifi.networks[0].password, "hunter2hunter2");
    PL_CHECK(patch(&s, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":\"\"}]}}", &t, &e));
    PL_CHECK_STR(t.wifi.networks[0].password, "");
    PL_CHECK(patch(&s, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":\"newpassword\"}]}}", &t, &e));
    PL_CHECK_STR(t.wifi.networks[0].password, "newpassword");

    /* Renaming an SSID does not carry the old password over. */
    PL_CHECK(patch(&s, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home2\"}]}}", &t, &e));
    PL_CHECK_STR(t.wifi.networks[0].password, "");

    /* auth key: absent keeps, redacted keeps, "" clears, null clears. */
    PL_CHECK(patch(&s, "{\"device\":{\"led\":false}}", &t, &e));
    PL_CHECK_STR(t.tailscale.auth_key, "tskey-1");
    PL_CHECK(!t.device.led);
    PL_CHECK(patch(&s, "{\"tailscale\":{\"auth_key\":{\"set\":true}}}", &t, &e));
    PL_CHECK_STR(t.tailscale.auth_key, "tskey-1");
    PL_CHECK(patch(&s, "{\"tailscale\":{\"auth_key\":\"\"}}", &t, &e));
    PL_CHECK_STR(t.tailscale.auth_key, "");
    PL_CHECK(patch(&s, "{\"tailscale\":{\"auth_key\":null}}", &t, &e));
    PL_CHECK_STR(t.tailscale.auth_key, "");
}

static void test_merge_patch_semantics(void) {
    pl_settings_t s, t;
    pl_errors_t e;
    PL_CHECK(patch(&D, "{\"routing\":{\"subnet_routes\":[\"10.0.0.0/8\",\"192.168.0.0/16\"]}}", &s, &e));
    /* arrays are replaced, not merged */
    PL_CHECK(patch(&s, "{\"routing\":{\"subnet_routes\":[\"172.16.0.0/12\"]}}", &t, &e));
    PL_CHECK_EQ_U(t.routing.count, 1);
    PL_CHECK_STR(t.routing.subnet_routes[0], "172.16.0.0/12");
    /* null resets a field to its default */
    PL_CHECK(patch(&s, "{\"routing\":{\"subnet_routes\":null}}", &t, &e));
    PL_CHECK_EQ_U(t.routing.count, 0);
    PL_CHECK(patch(&s, "{\"tailscale\":{\"max_peers\":8}}", &t, &e));
    PL_CHECK(patch(&t, "{\"tailscale\":{\"max_peers\":null}}", &t, &e));
    PL_CHECK_EQ_U(t.tailscale.max_peers, D.tailscale.max_peers);
    /* other sections are untouched */
    PL_CHECK_EQ_U(t.routing.count, 2);
    /* empty patch is a no-op */
    PL_CHECK(patch(&s, "{}", &t, &e));
    PL_CHECK(pl_settings_equal(&s, &t));
}

static void test_patch_rejects(void) {
    pl_settings_t t;
    pl_errors_t e;
    PL_CHECK(!patch(&D, "{\"wifi\":{\"netwrks\":[]}}", &t, &e));
    PL_CHECK(has_error(&e, "wifi.netwrks"));
    PL_CHECK(!patch(&D, "{\"bogus\":1}", &t, &e));
    PL_CHECK(has_error(&e, "bogus"));
    PL_CHECK(!patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\",\"pass\":\"x\"}]}}", &t, &e));
    PL_CHECK(has_error(&e, "wifi.networks[0].pass"));
    PL_CHECK(D.tailscale.port_mapping);      /* on unless turned off */
    PL_CHECK(patch(&D, "{\"tailscale\":{\"port_mapping\":false}}", &t, &e) && !t.tailscale.port_mapping);
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"port_mapping\":1}}", &t, &e) && has_error(&e, "tailscale.port_mapping"));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"max_peers\":\"8\"}}", &t, &e));
    PL_CHECK(has_error(&e, "tailscale.max_peers"));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"max_peers\":8.5}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"max_peers\":300}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"device\":{\"led\":1}}", &t, &e));
    PL_CHECK(has_error(&e, "device.led"));
    PL_CHECK(!patch(&D, "{\"device\":{\"log_level\":\"loud\"}}", &t, &e));
    PL_CHECK(has_error(&e, "device.log_level"));
    PL_CHECK(!patch(&D, "{\"device\":[]}", &t, &e));
    PL_CHECK(has_error(&e, "device"));
    PL_CHECK(!patch(&D, "{\"v\":2}", &t, &e));
    PL_CHECK(has_error(&e, "v"));
    PL_CHECK(patch(&D, "{\"v\":1}", &t, &e));
    PL_CHECK(!patch(&D, "[]", &t, &e));
    /* too-long strings are errors, not truncations */
    PL_CHECK(!patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"123456789012345678901234567890123\"}]}}", &t, &e));
    PL_CHECK(has_error(&e, "wifi.networks[0].ssid"));
}

static void test_validation(void) {
    pl_settings_t t;
    pl_errors_t e;
    /* hostname is lowercased; invalid characters rejected */
    PL_CHECK(patch(&D, "{\"device\":{\"hostname\":\"Grandmas-Router\"}}", &t, &e));
    PL_CHECK_STR(t.device.hostname, "grandmas-router");
    PL_CHECK(!patch(&D, "{\"device\":{\"hostname\":\"grandma's\"}}", &t, &e));
    PL_CHECK(has_error(&e, "device.hostname"));

    /* WiFi passwords */
    PL_CHECK(!patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\",\"password\":\"short\"}]}}", &t, &e));
    PL_CHECK(has_error(&e, "wifi.networks[0].password"));
    PL_CHECK(patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\",\"password\":"
                       "\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}]}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\",\"password\":"
                        "\"g0112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}]}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"\"}]}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\"},{\"ssid\":\"A\"}]}}", &t, &e));
    PL_CHECK(has_error(&e, "wifi.networks[1].ssid"));
    PL_CHECK(!patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"1\"},{\"ssid\":\"2\"},{\"ssid\":\"3\"},{\"ssid\":\"4\"},"
                        "{\"ssid\":\"5\"},{\"ssid\":\"6\"},{\"ssid\":\"7\"},{\"ssid\":\"8\"},{\"ssid\":\"9\"}]}}", &t, &e));
    PL_CHECK(has_error(&e, "wifi.networks"));
    PL_CHECK(!patch(&D, "{\"wifi\":{\"country\":\"us\"}}", &t, &e));
    PL_CHECK(patch(&D, "{\"wifi\":{\"country\":\"US\"}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"wifi\":{\"tx_power_dbm\":1}}", &t, &e));
    PL_CHECK(patch(&D, "{\"wifi\":{\"tx_power_dbm\":15}}", &t, &e));

    /* control server */
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"ctrl_host\":\"hs.example.com\"}}", &t, &e));
    PL_CHECK(has_error(&e, "tailscale.ctrl_noise_key"));
    PL_CHECK(patch(&D, "{\"tailscale\":{\"ctrl_host\":\"hs.example.com\",\"ctrl_noise_key\":"
                       "\"mkey:00112233445566778899AABBCCDDEEFF00112233445566778899aabbccddeeff\"}}", &t, &e));
    dump(&e);
    PL_CHECK_STR(t.tailscale.ctrl_noise_key, "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"ctrl_noise_key\":"
                        "\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"ctrl_host\":\"hs.example.com:443\",\"ctrl_noise_key\":"
                        "\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}}", &t, &e));
    PL_CHECK(has_error(&e, "tailscale.ctrl_host"));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"auth_key\":\"has space\"}}", &t, &e));
    PL_CHECK(patch(&D, "{\"tailscale\":{\"ctrl_transport\":\"tls\"}}", &t, &e));
    PL_CHECK_EQ_U(t.tailscale.ctrl_transport, PL_CTRL_TRANSPORT_TLS);

    /* peers */
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"max_peers\":0}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"max_peers\":65}}", &t, &e));
    PL_CHECK(patch(&D, "{\"tailscale\":{\"max_peers\":64,\"priority_peer\":\"100.101.102.103\"}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"priority_peer\":\"192.168.1.1\"}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"priority_peer\":\"100.128.0.1\"}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"tailscale\":{\"derp_region\":1000}}", &t, &e));

    /* routing */
    PL_CHECK(!patch(&D, "{\"routing\":{\"subnet_routes\":[\"192.168.1.1/24\"]}}", &t, &e));
    PL_CHECK(has_error(&e, "routing.subnet_routes[0]"));
    PL_CHECK(!patch(&D, "{\"routing\":{\"subnet_routes\":[\"0.0.0.0/0\"]}}", &t, &e));

    /* web */
    PL_CHECK(!patch(&D, "{\"web\":{\"lan\":false,\"tailnet\":false}}", &t, &e));
    PL_CHECK(has_error(&e, "web"));
    PL_CHECK(patch(&D, "{\"web\":{\"lan\":false}}", &t, &e));
    PL_CHECK(patch(&D, "{\"web\":{\"extra_hosts\":[\"pilot.tail1234.ts.net\"]}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"web\":{\"extra_hosts\":[\"evil.com:80\"]}}", &t, &e));

    /* recovery cross-field rules */
    PL_CHECK(!patch(&D, "{\"recovery\":{\"ml_restart_after_s\":900,\"reboot_after_s\":900}}", &t, &e));
    PL_CHECK(has_error(&e, "recovery.reboot_after_s"));
    PL_CHECK(!patch(&D, "{\"recovery\":{\"lkg_after_failed_boots\":5,\"rescue_after_failed_boots\":4}}", &t, &e));
    PL_CHECK(has_error(&e, "recovery.rescue_after_failed_boots"));
    PL_CHECK(!patch(&D, "{\"recovery\":{\"revert_window_s\":30}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"ota\":{\"confirm_timeout_s\":10}}", &t, &e));

    /* time */
    PL_CHECK_STR(D.time.ntp_server, "");
    PL_CHECK(patch(&D, "{\"time\":{\"ntp_server\":\"ntp.example.com\"}}", &t, &e));
    PL_CHECK_STR(t.time.ntp_server, "ntp.example.com");
    PL_CHECK(patch(&t, "{\"time\":{\"ntp_server\":\"\"}}", &t, &e) && !t.time.ntp_server[0]);
    PL_CHECK(patch(&D, "{\"time\":{\"ntp_server\":\"192.168.1.1\"}}", &t, &e));
    PL_CHECK(!patch(&D, "{\"time\":{\"ntp_server\":\"ntp.example.com:123\"}}", &t, &e));
    PL_CHECK(has_error(&e, "time.ntp_server"));
    PL_CHECK(!patch(&D, "{\"time\":{\"server\":\"x\"}}", &t, &e) && has_error(&e, "time.server"));

    /* ethernet */
    PL_CHECK(D.ethernet.enabled);
    PL_CHECK(patch(&D, "{\"ethernet\":{\"enabled\":false}}", &t, &e) && !t.ethernet.enabled);
    PL_CHECK(!patch(&D, "{\"ethernet\":{\"enabled\":1}}", &t, &e) && has_error(&e, "ethernet.enabled"));
    PL_CHECK(!patch(&D, "{\"ethernet\":{\"dhcp\":true}}", &t, &e) && has_error(&e, "ethernet.dhcp"));

    /* provisioned: WiFi networks, or Ethernet where the board has it */
    PL_CHECK(!pl_settings_has_uplink(&D, false));
    PL_CHECK(pl_settings_has_uplink(&D, true));
    PL_CHECK(patch(&D, "{\"ethernet\":{\"enabled\":false}}", &t, &e));
    PL_CHECK(!pl_settings_has_uplink(&t, true));
    PL_CHECK(patch(&t, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\"}]}}", &t, &e));
    PL_CHECK(pl_settings_has_uplink(&t, false) && pl_settings_has_uplink(&t, true));
}

static void test_error_list_truncates(void) {
    pl_settings_t t;
    pl_errors_t e;
    PL_CHECK(!patch(&D, "{\"a\":1,\"b\":1,\"c\":1,\"d\":1,\"e\":1,\"f\":1,\"g\":1,\"h\":1,\"i\":1,"
                        "\"j\":1,\"k\":1,\"l\":1,\"m\":1,\"n\":1,\"o\":1,\"p\":1,\"q\":1,\"r\":1}", &t, &e));
    PL_CHECK_EQ_U(e.count, PL_ERRORS_MAX);
    PL_CHECK(e.truncated);
}

static void test_migrate(void) {
    pl_errors_t e;
    cJSON *j;
    pl_errors_clear(&e);
    j = J("{\"v\":1}");
    PL_CHECK_EQ_U(pl_settings_migrate(j, &e), 1);
    cJSON_Delete(j);
    j = J("{\"device\":{}}");
    PL_CHECK(pl_settings_migrate(j, &e) < 0);
    cJSON_Delete(j);
    j = J("{\"v\":2}");
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_migrate(j, &e) < 0);
    PL_CHECK(has_error(&e, "v"));
    PL_CHECK(strstr(e.items[0].msg, "newer") != NULL);
    cJSON_Delete(j);
    j = J("{\"v\":0}");
    PL_CHECK(pl_settings_migrate(j, &e) < 0);
    cJSON_Delete(j);
    j = J("{\"v\":1.5}");
    PL_CHECK(pl_settings_migrate(j, &e) < 0);
    cJSON_Delete(j);
    j = J("[1]");
    PL_CHECK(pl_settings_migrate(j, &e) < 0);
    cJSON_Delete(j);
}

static void test_import(void) {
    pl_settings_t cur, out;
    pl_errors_t e;
    PL_CHECK(patch(&D, "{\"wifi\":{\"networks\":[{\"ssid\":\"Home\",\"password\":\"hunter2hunter2\"}]},"
                       "\"tailscale\":{\"auth_key\":\"tskey-1\",\"max_peers\":10},"
                       "\"routing\":{\"exit_node\":true}}", &cur, &e));
    /* An export without secrets imports back, keeping the secrets. */
    cJSON *exp = pl_settings_to_json(&cur, false);
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_import(&cur, &D, exp, &out, &e));
    dump(&e);
    PL_CHECK(pl_settings_equal(&cur, &out));
    cJSON_Delete(exp);

    /* A minimal document: absent fields take defaults (not cur's). */
    cJSON *doc = J("{\"v\":1,\"wifi\":{\"networks\":[{\"ssid\":\"Home\"}]}}");
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_import(&cur, &D, doc, &out, &e));
    PL_CHECK_EQ_U(out.tailscale.max_peers, D.tailscale.max_peers);
    PL_CHECK(!out.routing.exit_node);
    PL_CHECK_STR(out.wifi.networks[0].password, "hunter2hunter2");   /* kept by SSID */
    PL_CHECK_STR(out.tailscale.auth_key, "tskey-1");                  /* absent secret kept */
    cJSON_Delete(doc);

    /* Newer, unversioned, or invalid documents are refused. */
    doc = J("{\"v\":9}");
    pl_errors_clear(&e);
    PL_CHECK(!pl_settings_import(&cur, &D, doc, &out, &e));
    cJSON_Delete(doc);
    doc = J("{\"wifi\":{}}");
    PL_CHECK(!pl_settings_import(&cur, &D, doc, &out, &e));
    cJSON_Delete(doc);
    doc = J("{\"v\":1,\"tailscale\":{\"max_peers\":0}}");
    PL_CHECK(!pl_settings_import(&cur, &D, doc, &out, &e));
    cJSON_Delete(doc);
}

static void test_stored_documents_are_lenient(void) {
    /* Stored (non-strict) parsing ignores unknown fields. */
    cJSON *doc = J("{\"v\":1,\"future\":true,\"device\":{\"hostname\":\"x\",\"color\":\"red\"}}");
    pl_settings_t out;
    pl_errors_t e;
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_from_json(doc, &D, false, &out, &e));
    PL_CHECK_STR(out.device.hostname, "x");
    pl_errors_clear(&e);
    PL_CHECK(!pl_settings_from_json(doc, &D, true, &out, &e));
    PL_CHECK(has_error(&e, "future"));
    PL_CHECK(has_error(&e, "device.color"));
    cJSON_Delete(doc);

    /* A document stored before the ethernet section existed: enabled. */
    doc = J("{\"v\":1,\"device\":{\"hostname\":\"x\"}}");
    pl_errors_clear(&e);
    PL_CHECK(pl_settings_from_json(doc, &D, false, &out, &e));
    PL_CHECK(out.ethernet.enabled);
    cJSON_Delete(doc);
}

static void test_equal(void) {
    pl_settings_t a = D, b = D;
    PL_CHECK(pl_settings_equal(&a, &b));
    /* garbage after the terminator doesn't matter */
    b.device.hostname[60] = 'z';
    PL_CHECK(pl_settings_equal(&a, &b));
    b.device.led = !b.device.led;
    PL_CHECK(!pl_settings_equal(&a, &b));
}

static void test_diff(void) {
    pl_settings_t a = D, b;
    pl_errors_t e;
    PL_CHECK_EQ_U(pl_settings_diff(&a, &a), 0);
#define DIFF(patchtext, want)                                   \
    do {                                                        \
        PL_CHECK(patch(&a, patchtext, &b, &e));                 \
        PL_CHECK_EQ_U(pl_settings_diff(&a, &b), (want));        \
    } while (0)
    DIFF("{\"device\":{\"led\":false}}", PL_CHANGE_LIVE);
    DIFF("{\"device\":{\"log_level\":\"debug\"}}", PL_CHANGE_LIVE);
    DIFF("{\"device\":{\"hostname\":\"other\"}}", PL_CHANGE_TS | PL_CHANGE_HOSTNAME);
    DIFF("{\"wifi\":{\"networks\":[{\"ssid\":\"A\"}]}}", PL_CHANGE_UPLINK);
    DIFF("{\"wifi\":{\"country\":\"US\"}}", PL_CHANGE_UPLINK);
    DIFF("{\"ethernet\":{\"enabled\":false}}", PL_CHANGE_ETH);
    DIFF("{\"tailscale\":{\"auth_key\":\"tskey-x\"}}", PL_CHANGE_TS);
    DIFF("{\"tailscale\":{\"derp_region\":4}}", PL_CHANGE_TS);
    DIFF("{\"routing\":{\"exit_node\":true}}", PL_CHANGE_TS);
    DIFF("{\"routing\":{\"subnet_routes\":[\"10.0.0.0/8\"]}}", PL_CHANGE_TS);
    DIFF("{\"tailscale\":{\"ctrl_host\":\"hs.example.com\",\"ctrl_noise_key\":"
         "\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\"}}",
         PL_CHANGE_TS | PL_CHANGE_TS_CTRL);
    DIFF("{\"web\":{\"lan\":false}}", PL_CHANGE_WEB);
    DIFF("{\"recovery\":{\"healthy_after_s\":120}}", PL_CHANGE_LIVE);
    DIFF("{\"ota\":{\"confirm_timeout_s\":600}}", PL_CHANGE_LIVE);
    DIFF("{\"time\":{\"ntp_server\":\"192.168.1.1\"}}", PL_CHANGE_LIVE);
    DIFF("{\"device\":{\"led\":false},\"wifi\":{\"country\":\"US\"},\"routing\":{\"exit_node\":true}}",
         PL_CHANGE_LIVE | PL_CHANGE_UPLINK | PL_CHANGE_TS);
    /* a secret-only change is still a change */
    PL_CHECK(patch(&a, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\",\"password\":\"password1\"}]}}", &b, &e));
    pl_settings_t c;
    PL_CHECK(patch(&b, "{\"wifi\":{\"networks\":[{\"ssid\":\"A\",\"password\":\"password2\"}]}}", &c, &e));
    PL_CHECK_EQ_U(pl_settings_diff(&b, &c), PL_CHANGE_UPLINK);
#undef DIFF
}

int main(void) {
    pl_settings_defaults(&D, "pilotlight-a1b2c3");
    PL_TEST_RUN(test_defaults);
    PL_TEST_RUN(test_roundtrip_with_secrets);
    PL_TEST_RUN(test_redaction);
    PL_TEST_RUN(test_secret_rules);
    PL_TEST_RUN(test_merge_patch_semantics);
    PL_TEST_RUN(test_patch_rejects);
    PL_TEST_RUN(test_validation);
    PL_TEST_RUN(test_error_list_truncates);
    PL_TEST_RUN(test_migrate);
    PL_TEST_RUN(test_import);
    PL_TEST_RUN(test_stored_documents_are_lenient);
    PL_TEST_RUN(test_equal);
    PL_TEST_RUN(test_diff);
    PL_TEST_DONE();
}
