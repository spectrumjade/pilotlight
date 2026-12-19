/*
 * Recovery (docs/DESIGN.md 8, 9.1, 9.6). The decisions are pl_ladder.c's;
 * this file keeps their state in NVS, feeds them once a second, and acts.
 *
 * NVS: pl_sys/boot_fail (u8, failed boots so far, this one included until
 * it proves healthy), pl_sys/no_count (u8, the next boot is deliberate),
 * pl_sys/kr (u16, K and R from the settings, for a boot that can't read
 * them), pl_sys/ap_psk, pl_sys/last_ev (what recovery last did, for the
 * UI); pl_cfg/pend (the pending change: what it waits for, seconds left).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "pl_captive_dns.h"
#include "pl_diag.h"
#include "pl_ota.h"
#include "pl_password.h"
#include "pl_recovery.h"
#include "pl_settings.h"
#include "pl_ts.h"
#include "pl_uplink.h"

static const char *TAG = "pl_recovery";

#define NS_SYS          "pl_sys"
#define NS_CFG          "pl_cfg"
#define AP_MANUAL_S            (30 * 60)
#define PEND_SAVE_EVERY_S      10

typedef struct {
    uint8_t ver;
    uint8_t need;
    uint16_t left_s;
} pend_rec_t;

static SemaphoreHandle_t s_mux;
static bool s_nvs_ok;
static uint8_t s_failed;
static const char *s_boot_settings = "normal";
static bool s_safe;
static bool s_ap_ladder;                 /* the boot decision wants the AP */
static pl_revert_t s_rev;
static uint32_t s_rev_saved_at;
static pl_ladder_t s_ladder;
static bool s_lkg_same, s_have_lkg, s_have_revfrom;
static char s_last_event[96];
static uint32_t s_ml_restarts;
static uint32_t s_reboot_in;
static pl_ap_reason_t s_ap_reason;
static bool s_ap_manual;
static uint32_t s_ap_manual_since;
static uint32_t s_ap_off_in;
static uint32_t s_ap_client_seen;         /* when a client was last joined to the AP */
static char s_ap_ssid[33];
static char s_ap_psk[13];
static TaskHandle_t s_task;

static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }
static void lock(void) { if (s_mux) xSemaphoreTake(s_mux, portMAX_DELAY); }
static void unlock(void) { if (s_mux) xSemaphoreGive(s_mux); }

const char *pl_ap_reason_name(pl_ap_reason_t r) {
    switch (r) {
    case PL_AP_PROVISIONING: return "setup";
    case PL_AP_LADDER:       return "recovery";
    case PL_AP_MANUAL:       return "manual";
    default:                 return "off";
    }
}

/* ---- small NVS helpers ---- */

static uint8_t sys_get_u8(const char *key, uint8_t dflt) {
    nvs_handle_t h;
    uint8_t v = dflt;
    if (s_nvs_ok && nvs_open(NS_SYS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, key, &v) != ESP_OK) v = dflt;
        nvs_close(h);
    }
    return v;
}

static void nvs_write(const char *ns, const char *key, const void *val, size_t len, char kind) {
    nvs_handle_t h;
    if (!s_nvs_ok || nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err;
    if (!val) err = nvs_erase_key(h, key);
    else if (kind == '1') err = nvs_set_u8(h, key, *(const uint8_t *)val);
    else if (kind == '2') err = nvs_set_u16(h, key, *(const uint16_t *)val);
    else if (kind == 's') err = nvs_set_str(h, key, (const char *)val);
    else err = nvs_set_blob(h, key, val, len);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) err = nvs_commit(h);
    if (err != ESP_OK) ESP_LOGW(TAG, "NVS %s/%s: %s", ns, key, esp_err_to_name(err));
    nvs_close(h);
}

static void set_boot_fail(uint8_t v) { nvs_write(NS_SYS, "boot_fail", &v, 1, '1'); }

static void save_kr(const pl_settings_t *s) {
    uint16_t kr = (uint16_t)(s->recovery.lkg_after_failed_boots << 8 | s->recovery.rescue_after_failed_boots);
    nvs_handle_t h;
    uint16_t old = 0;
    if (s_nvs_ok && nvs_open(NS_SYS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u16(h, "kr", &old);
        nvs_close(h);
    }
    if (old != kr) nvs_write(NS_SYS, "kr", &kr, 2, '2');
}

static void set_last_event(const char *msg) {
    snprintf(s_last_event, sizeof(s_last_event), "%s", msg);
    nvs_write(NS_SYS, "last_ev", s_last_event, 0, 's');
}

static bool pend_load(pend_rec_t *p) {
    nvs_handle_t h;
    if (!s_nvs_ok || nvs_open(NS_CFG, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = sizeof(*p);
    bool ok = nvs_get_blob(h, "pend", p, &n) == ESP_OK && n == sizeof(*p) && p->ver == 1;
    nvs_close(h);
    return ok;
}

static void pend_save(unsigned need, uint32_t left) {
    pend_rec_t p = { .ver = 1, .need = (uint8_t)need, .left_s = (uint16_t)(left > 65535 ? 65535 : left) };
    nvs_write(NS_CFG, "pend", &p, sizeof(p), 'b');
}

static void pend_clear(void) {
    nvs_write(NS_CFG, "pend", NULL, 0, 'b');
    pl_settings_erase(PL_SETTINGS_KEY_PREV);
}

static void refresh_lkg_state(void) {
    s_have_lkg = pl_settings_exists(PL_SETTINGS_KEY_LKG);
    s_lkg_same = s_have_lkg && pl_settings_same(PL_SETTINGS_KEY_CUR, PL_SETTINGS_KEY_LKG);
    s_have_revfrom = pl_settings_exists(PL_SETTINGS_KEY_REVFROM);
}

/* ---- restarts ---- */

void pl_recovery_mark_deliberate(void) {
    uint8_t one = 1;
    nvs_write(NS_SYS, "no_count", &one, 1, '1');
}

static void restart_cb(void *arg) {
    (void)arg;
    esp_restart();
}

static void restart_later(uint32_t delay_ms) {
    static esp_timer_handle_t t;
    const esp_timer_create_args_t args = { .callback = restart_cb, .name = "pl_restart" };
    if (!t && esp_timer_create(&args, &t) != ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
        esp_restart();
    }
    esp_timer_stop(t);
    esp_timer_start_once(t, (uint64_t)delay_ms * 1000);
}

void pl_recovery_restart(const char *why, uint32_t delay_ms) {
    ESP_LOGW(TAG, "Restarting: %s", why);
    pl_recovery_mark_deliberate();
    restart_later(delay_ms);
}

void pl_recovery_factory_reset(const char *why) {
    ESP_LOGW(TAG, "Factory reset (%s)", why);
    esp_err_t err = pl_settings_factory_reset();
    if (err != ESP_OK) ESP_LOGE(TAG, "Factory reset partly failed: %s", esp_err_to_name(err));
    pl_diag_coredump_erase();
    restart_later(500);
}

/* ---- boot ---- */

/* Make another stored copy current, keeping the old current as revfrom. */
static bool switch_to(pl_settings_key_t key, const char *what) {
    pl_settings_t *x = malloc(sizeof(*x)), *cur = malloc(sizeof(*cur));
    bool ok = x && cur && pl_settings_load(key, x) == ESP_OK;
    if (ok) {
        pl_settings_get(cur);
        pl_settings_store(PL_SETTINGS_KEY_REVFROM, cur);
        ok = pl_settings_set_ex(x, false, NULL) == ESP_OK;
    }
    if (ok) {
        char msg[96];
        snprintf(msg, sizeof(msg), "After %u failed starts, went back to %s.", s_failed, what);
        ESP_LOGE(TAG, "%s", msg);
        set_last_event(msg);
    } else {
        ESP_LOGE(TAG, "Couldn't switch to %s", what);
    }
    if (x) memset(x, 0, sizeof(*x));
    if (cur) memset(cur, 0, sizeof(*cur));
    free(x);
    free(cur);
    return ok;
}

static void ap_identity(void) {
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(s_ap_ssid, sizeof(s_ap_ssid), "PilotLight-%02X%02X", mac[4], mac[5]);
    nvs_handle_t h;
    size_t n = sizeof(s_ap_psk);
    bool have = false;
    if (s_nvs_ok && nvs_open(NS_SYS, NVS_READONLY, &h) == ESP_OK) {
        have = nvs_get_str(h, "ap_psk", s_ap_psk, &n) == ESP_OK && strlen(s_ap_psk) == 12;
        nvs_close(h);
    }
    if (!have) {
        pl_password_generate(s_ap_psk, 12, esp_fill_random);
        nvs_write(NS_SYS, "ap_psk", s_ap_psk, 0, 's');
    }
}

void pl_recovery_boot(bool nvs_ok) {
    s_mux = xSemaphoreCreateMutex();
    s_nvs_ok = nvs_ok;

    /* 1. count this boot, before anything that might crash */
    s_failed = sys_get_u8("boot_fail", 0);
    bool deliberate = sys_get_u8("no_count", 0) != 0;
    if (deliberate) nvs_write(NS_SYS, "no_count", NULL, 0, '1');
    /* A reset from the USB port (flashing, a serial monitor) means someone is
     * at the bench: the boot it ended didn't fail. */
    bool usb = esp_reset_reason() == ESP_RST_USB;
    if (deliberate || usb || pl_ota_rolled_back_this_boot()) {
        ESP_LOGI(TAG, "Previous restart was %s: not counted (%u failed start%s before it)",
                 usb ? "from the USB port" : "deliberate", s_failed, s_failed == 1 ? "" : "s");
    } else {
        set_boot_fail(s_failed < 250 ? s_failed + 1 : 250);
        if (s_failed) ESP_LOGW(TAG, "%u failed start%s in a row before this one", s_failed, s_failed == 1 ? "" : "s");
    }
    nvs_handle_t h;
    size_t n = sizeof(s_last_event);
    if (nvs_ok && nvs_open(NS_SYS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_str(h, "last_ev", s_last_event, &n) != ESP_OK) s_last_event[0] = '\0';
        nvs_close(h);
    }

    /* 2. safe mode is decided before parsing anything */
    uint16_t kr = 3 << 8 | 4;
    if (nvs_ok && nvs_open(NS_SYS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u16(h, "kr", &kr);
        nvs_close(h);
    }
    pl_boot_in_t in = { .failed = s_failed, .lkg_after = (uint8_t)(kr >> 8), .rescue_after = (uint8_t)kr,
                        .provisioned = true };
    pl_boot_out_t out = pl_boot_decide(&in);
    if (out.settings == PL_BOOT_SAFE) {
        pl_settings_init_safe(nvs_ok);
    } else {
        pl_settings_init(nvs_ok);
        pl_settings_t *s = malloc(sizeof(*s));
        if (s) {
            pl_settings_get(s);
            in.lkg_after = s->recovery.lkg_after_failed_boots;
            in.rescue_after = s->recovery.rescue_after_failed_boots;
            in.provisioned = pl_settings_provisioned_by(s);
            save_kr(s);
            memset(s, 0, sizeof(*s));
            free(s);
        }
        pend_rec_t pend;
        in.have_prev = pend_load(&pend) && pl_settings_exists(PL_SETTINGS_KEY_PREV);
        in.lkg_differs = pl_settings_exists(PL_SETTINGS_KEY_LKG) && !pl_settings_same(PL_SETTINGS_KEY_CUR, PL_SETTINGS_KEY_LKG);
        out = pl_boot_decide(&in);
    }
    switch (out.settings) {
    case PL_BOOT_SAFE:
        if (pl_settings_source() != PL_SETTINGS_SRC_SAFE) pl_settings_use_defaults();
        s_safe = true;
        s_boot_settings = "safe";
        set_last_event("Kept failing to start, even with older settings: safe mode (stored settings untouched).");
        ESP_LOGE(TAG, "%u failed starts: safe mode", s_failed);
        break;
    case PL_BOOT_REVERT:
        if (switch_to(PL_SETTINGS_KEY_PREV, "the settings from before the last change")) s_boot_settings = "reverted";
        pend_clear();
        break;
    case PL_BOOT_USE_LKG:
        if (switch_to(PL_SETTINGS_KEY_LKG, "the last-known-good settings")) s_boot_settings = "last-known-good";
        pend_clear();
        break;
    default:
        break;
    }
    s_ap_ladder = out.rescue_ap && in.provisioned;
    if (s_ap_ladder) ESP_LOGW(TAG, "%u failed starts: the rescue access point comes on", s_failed);

    /* 3. a change was pending when we went down: its window goes on */
    pend_rec_t pend;
    if (!s_safe && pend_load(&pend)) {
        if (pl_settings_exists(PL_SETTINGS_KEY_PREV) && pend.need) {
            pl_revert_start(&s_rev, pend.need, now_s(), pend.left_s ? pend.left_s : 30);
            ESP_LOGW(TAG, "A settings change is still on trial: %u s left", pend.left_s);
        } else {
            pend_clear();
        }
    }
    refresh_lkg_state();
    ap_identity();
    ESP_LOGI(TAG, "Rescue WiFi: \"%s\", password %s (only on when needed)", s_ap_ssid, s_ap_psk);
}

/* ---- settings changes ---- */

/* Revert the pending change (lock held) and restart. */
static void do_revert(const char *why) {
    char msg[96];
    snprintf(msg, sizeof(msg), "A settings change was undone: %s.", why);
    ESP_LOGE(TAG, "%s", msg);
    pl_settings_t *x = malloc(sizeof(*x)), *cur = malloc(sizeof(*cur));
    if (x && cur && pl_settings_load(PL_SETTINGS_KEY_PREV, x) == ESP_OK) {
        pl_settings_get(cur);
        pl_settings_store(PL_SETTINGS_KEY_REVFROM, cur);
        pl_settings_set_ex(x, false, NULL);
    } else {
        ESP_LOGE(TAG, "The previous settings are gone; keeping the current ones");
    }
    if (x) memset(x, 0, sizeof(*x));
    if (cur) memset(cur, 0, sizeof(*cur));
    free(x);
    free(cur);
    pend_clear();
    pl_revert_clear(&s_rev);
    set_last_event(msg);
    pl_recovery_restart("settings reverted", 500);
}

/* Lock held. next is validated; bits its changes. */
static esp_err_t apply_next(const pl_settings_t *next, unsigned bits, pl_apply_source_t src, pl_apply_result_t *res) {
    pl_settings_t *cur = malloc(sizeof(*cur));
    if (!cur) return ESP_ERR_NO_MEM;
    pl_settings_get(cur);
    unsigned need = 0;
    if (src == PL_APPLY_REMOTE && !s_safe && pl_settings_provisioned_by(cur)) need = pl_revert_need_for(bits);
    if (need && pl_revert_active(&s_rev)) {
        free(cur);
        return ESP_ERR_INVALID_STATE;
    }
    if (src == PL_APPLY_LOCAL && pl_revert_active(&s_rev)) {
        /* someone at the device is fixing things: don't undo their work later */
        ESP_LOGI(TAG, "Local change: the pending change is kept as is");
        pl_revert_clear(&s_rev);
        pend_clear();
    }
    uint32_t window = next->recovery.revert_window_s;
    /* Before applying: does the change leave the uplink in use alone? (The
     * WiFi settings while on Ethernet, or Ethernet while on WiFi.) */
    pl_uplink_t *act = pl_uplink_active();
    bool on_eth = act && strcmp(act->name, "ethernet") == 0;
    bool spares = act && !(bits & (PL_CHANGE_TS | PL_CHANGE_WEB)) &&
                  !((bits & PL_CHANGE_UPLINK) && !on_eth) && !((bits & PL_CHANGE_ETH) && on_eth);
    esp_err_t err = ESP_OK;
    if (need) {
        /* order matters: a crash at any point leaves something recoverable */
        err = pl_settings_store(PL_SETTINGS_KEY_PREV, cur);
        if (err == ESP_OK) pend_save(need, window);
    }
    if (err == ESP_OK) err = pl_settings_set_ex(next, true, &res->changes);
    if (err != ESP_OK && need) pend_clear();
    if (err == ESP_OK && need) {
        pl_revert_start(&s_rev, need, now_s(), window);
        s_rev.spares_active = spares;
        s_rev_saved_at = now_s();
        res->revert_in_s = window;
        res->needs_confirm = (need & PL_REVERT_NEED_CONFIRM) != 0;
        ESP_LOGW(TAG, "Settings change on trial: %s within %lu s, or it is undone",
                 (need & PL_REVERT_NEED_CONFIRM) ? "confirm it" : "Tailscale must reconnect", (unsigned long)window);
    }
    if (err == ESP_OK) {
        if (s_safe) {
            s_safe = false;                  /* the user is fixing things: these are real settings now */
            s_boot_settings = "normal";
        }
        save_kr(next);
        pl_ladder_cfg_t cfg = { next->recovery.ml_restart_after_s, next->recovery.reboot_after_s,
                                next->recovery.reboot_after_max_s, next->recovery.healthy_after_s,
                                next->recovery.lkg_promote_after_s };
        pl_ladder_set_cfg(&s_ladder, &cfg);
        refresh_lkg_state();
    }
    memset(cur, 0, sizeof(*cur));
    free(cur);
    return err;
}

esp_err_t pl_recovery_apply(const cJSON *doc, bool import, pl_apply_source_t src, pl_errors_t *errs,
                            pl_apply_result_t *res) {
    memset(res, 0, sizeof(*res));
    pl_settings_t *next = malloc(sizeof(*next));
    if (!next) return ESP_ERR_NO_MEM;
    lock();
    unsigned bits = 0;
    esp_err_t err = pl_settings_preview(doc, import, errs, next, &bits);
    if (err == ESP_OK && bits) err = apply_next(next, bits, src, res);
    unlock();
    memset(next, 0, sizeof(*next));
    free(next);
    return err;
}

esp_err_t pl_recovery_confirm(void) {
    lock();
    bool waiting = pl_revert_active(&s_rev) && (s_rev.need & PL_REVERT_NEED_CONFIRM);
    if (waiting) {
        pl_revert_confirm(&s_rev);
        ESP_LOGI(TAG, "Settings change confirmed");
    }
    unlock();
    return waiting ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t pl_recovery_revert_now(void) {
    lock();
    bool active = pl_revert_active(&s_rev);
    if (active) do_revert("undone on request");
    unlock();
    return active ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t pl_recovery_restore_reverted(pl_errors_t *errs, pl_apply_result_t *res) {
    memset(res, 0, sizeof(*res));
    pl_settings_t *x = malloc(sizeof(*x)), *cur = malloc(sizeof(*cur));
    if (!x || !cur) {
        free(x);
        free(cur);
        return ESP_ERR_NO_MEM;
    }
    lock();
    esp_err_t err = pl_settings_load(PL_SETTINGS_KEY_REVFROM, x);
    if (err == ESP_OK) {
        pl_settings_get(cur);
        unsigned bits = pl_settings_diff(cur, x);
        if (bits) err = apply_next(x, bits, PL_APPLY_REMOTE, res);
        if (err == ESP_OK) {
            pl_settings_erase(PL_SETTINGS_KEY_REVFROM);
            refresh_lkg_state();
        }
    } else if (err == ESP_ERR_INVALID_STATE) {
        pl_errors_add(errs, "", "the reverted settings are no longer valid");
        err = ESP_ERR_INVALID_ARG;
    }
    unlock();
    memset(x, 0, sizeof(*x));
    memset(cur, 0, sizeof(*cur));
    free(x);
    free(cur);
    return err;
}

esp_err_t pl_recovery_restore(const char *which) {
    pl_settings_key_t key;
    if (strcmp(which, "cur") == 0) key = PL_SETTINGS_KEY_CUR;
    else if (strcmp(which, "lkg") == 0) key = PL_SETTINGS_KEY_LKG;
    else if (strcmp(which, "revfrom") == 0) key = PL_SETTINGS_KEY_REVFROM;
    else return ESP_ERR_INVALID_ARG;
    pl_settings_t *x = malloc(sizeof(*x));
    if (!x) return ESP_ERR_NO_MEM;
    lock();
    esp_err_t err = pl_settings_load(key, x);
    if (err == ESP_OK) err = pl_settings_set_ex(x, false, NULL);
    if (err == ESP_OK) {
        set_boot_fail(0);
        char msg[96];
        snprintf(msg, sizeof(msg), "Settings restored from %s.", which);
        set_last_event(msg);
        pl_recovery_restart(msg, 500);
    }
    unlock();
    memset(x, 0, sizeof(*x));
    free(x);
    return err;
}

/* ---- rescue AP ---- */

static void ap_set(pl_ap_reason_t want) {
    if (want == s_ap_reason) return;
    if (want == PL_AP_OFF) {
        pl_uplink_wifi_ap_stop();
    } else if (s_ap_reason == PL_AP_OFF) {
        esp_err_t err = pl_uplink_wifi_ap_start(s_ap_ssid, s_ap_psk);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Rescue access point failed to start: %s", esp_err_to_name(err));
            return;
        }
        pl_captive_dns_start(pl_uplink_wifi_ap_ip());
        ESP_LOGW(TAG, "Rescue access point on (%s): join \"%s\" and open http://192.168.4.1/", pl_ap_reason_name(want),
                 s_ap_ssid);
    }
    s_ap_reason = want;
}

esp_err_t pl_recovery_rescue_ap(bool on) {
    lock();
    s_ap_manual = on;
    s_ap_manual_since = now_s();
    if (!on && s_ap_reason == PL_AP_LADDER) s_ap_ladder = false;   /* the user has seen it */
    unlock();
    if (s_task) xTaskNotifyGive(s_task);
    return ESP_OK;
}

/* Lock held. */
static void ap_step(bool provisioned, bool has_wifi, uint32_t connected_for, uint32_t uplink_for,
                    uint32_t no_uplink_for, uint32_t now) {
    pl_ap_reason_t want = PL_AP_OFF;
    s_ap_off_in = 0;
    if (s_safe) {
        want = PL_AP_LADDER;
    } else if (pl_setup_ap_wanted(provisioned, has_wifi, no_uplink_for)) {
        want = PL_AP_PROVISIONING;
    } else if (s_ap_ladder || s_ap_reason == PL_AP_PROVISIONING) {
        bool setup = s_ap_reason == PL_AP_PROVISIONING;
        if (pl_uplink_wifi_ap_clients() > 0) s_ap_client_seen = now;
        uint32_t left = pl_rescue_ap_off_in(setup, connected_for, uplink_for, now - s_ap_client_seen);
        if (left == 0) {
            s_ap_ladder = false;
            ESP_LOGI(TAG, "%s access point no longer needed", setup ? "Setup" : "Rescue");
        } else {
            want = setup ? PL_AP_PROVISIONING : PL_AP_LADDER;
            if (left != PL_RESCUE_AP_KEEP) s_ap_off_in = left;
        }
    }
    if (s_ap_manual) {
        uint32_t on_for = now - s_ap_manual_since;
        if (on_for >= AP_MANUAL_S && pl_uplink_wifi_ap_clients() == 0) {
            s_ap_manual = false;
            ESP_LOGI(TAG, "Rescue access point: nobody joined in %d min", AP_MANUAL_S / 60);
        } else if (want == PL_AP_OFF) {
            want = PL_AP_MANUAL;
            s_ap_off_in = on_for < AP_MANUAL_S ? AP_MANUAL_S - on_for : 0;
        }
    }
    ap_set(want);
}

/* ---- the 1 Hz loop ---- */

/* httpd runs in IDF's own task, blocked in select(), so the task watchdog
 * can't watch it: ask it for /api/health over loopback instead. Firmware
 * uploads hold httpd for seconds, so skip those; three failures in a row,
 * a minute apart, mean it's stuck: restart (counted as a failed start). */
#define WEB_CHECK_EVERY_S 60
#define WEB_CHECK_FAILS 3
static volatile bool s_web_check;
static uint32_t s_web_checked_at;
static int s_web_fails;

void pl_recovery_watch_web(bool on) {
    s_web_check = on;
}

static void web_check(uint32_t now) {
    if (!s_web_check || pl_ota_busy() || now - s_web_checked_at < WEB_CHECK_EVERY_S) return;
    s_web_checked_at = now;
    if (pl_diag_web_self_check()) {
        if (s_web_fails) ESP_LOGI(TAG, "The web server answers again");
        s_web_fails = 0;
        return;
    }
    s_web_fails++;
    ESP_LOGW(TAG, "The web server didn't answer a self-check (%d of %d)", s_web_fails, WEB_CHECK_FAILS);
    if (s_web_fails < WEB_CHECK_FAILS) return;
    lock();
    set_last_event("The web server stopped answering, so the device restarted.");
    unlock();
    ESP_LOGE(TAG, "The web server stopped answering: restarting the device");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static void recovery_task(void *arg) {
    (void)arg;
    pl_settings_t *s = malloc(sizeof(*s));
    pl_ts_status_t *ts = malloc(sizeof(*ts));
    if (!s || !ts) {
        ESP_LOGE(TAG, "Out of memory: no recovery ladder");
        vTaskDelete(NULL);
        return;
    }
    uint32_t uplink_since = 0, down_since = now_s();
    bool was_up = false;
    const pl_uplink_t *was_active = NULL;
    s_web_checked_at = now_s();
    /* Deadlock backstop: this loop passes here every second (30 s watchdog). */
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        uint32_t now = now_s();
        pl_settings_get(s);
        pl_ts_get_status(ts);
        bool provisioned = pl_settings_provisioned_by(s);
        bool has_wifi = s->wifi.count > 0;
        const pl_uplink_t *active = pl_uplink_active();
        bool up = active != NULL;
        if (up && active != was_active) uplink_since = now;   /* came up, or another uplink took over */
        if (!up && was_up) down_since = now;
        was_active = active;
        was_up = up;
        bool connected = ts->running && ts->state == ML_STATE_CONNECTED;
        uint32_t connected_since = connected ? now - ts->connected_for_s : 0;
        if (connected && connected_since == 0) connected_since = 1;
        memset(s->wifi.networks, 0, sizeof(s->wifi.networks));   /* not needed here */
        memset(s->tailscale.auth_key, 0, sizeof(s->tailscale.auth_key));

        lock();
        /* auto-revert */
        pl_revert_result_t rr = pl_revert_step(&s_rev, connected, connected_since, uplink_since, now);
        if (rr == PL_REVERT_DONE) {
            ESP_LOGI(TAG, "Settings change kept");
            pend_clear();
        } else if (rr == PL_REVERT_TIMEOUT) {
            do_revert(connected ? "it was not confirmed in time" : "Tailscale didn't reconnect in time");
        } else if (rr == PL_REVERT_WAITING && now - s_rev_saved_at >= PEND_SAVE_EVERY_S) {
            pend_save(s_rev.need, pl_revert_left(&s_rev, now));
            s_rev_saved_at = now;
        }

        /* ladder */
        int clients = pl_uplink_wifi_ap_clients();
        pl_ladder_in_t in = {
            .provisioned = provisioned && !s_safe,
            .uplink_up = up,
            .connected = connected,
            .waiting_for_user = ts->running && (ts->state == ML_STATE_NEEDS_LOGIN || ts->state == ML_STATE_AUTH_FAILED),
            .hold = pl_revert_active(&s_rev) || pl_ota_pending(),
            .defer_reboot = pl_ota_busy() || clients > 0,
            .lkg_same = s_lkg_same,
        };
        unsigned act = pl_ladder_step(&s_ladder, &in, now);
        s_reboot_in = pl_ladder_reboot_in(&s_ladder, &in, now);
        if (act & PL_LADDER_HEALTHY) {
            if (s_failed) ESP_LOGI(TAG, "Healthy: the failed-start count is cleared");
            s_failed = 0;
            set_boot_fail(0);
        }
        if (act & PL_LADDER_PROMOTE_LKG) {
            pl_settings_t *full = malloc(sizeof(*full));
            if (full) {
                pl_settings_get(full);
                if (pl_settings_store(PL_SETTINGS_KEY_LKG, full) == ESP_OK) {
                    ESP_LOGI(TAG, "These settings are now the last-known-good ones");
                }
                memset(full, 0, sizeof(*full));
                free(full);
            }
            refresh_lkg_state();
        }
        uint32_t connected_for = connected ? (ts->connected_for_s ? ts->connected_for_s : 1) : 0;
        ap_step(provisioned, has_wifi, connected_for, up ? now - uplink_since + 1 : 0, up ? 0 : now - down_since,
                now);
        unlock();

        if (act & PL_LADDER_ML_RESTART) {
            s_ml_restarts++;
            ESP_LOGW(TAG, "Tailscale not connected for %lu s: restarting it",
                     (unsigned long)s->recovery.ml_restart_after_s);
            pl_ts_restart();
        }
        if (act & PL_LADDER_REBOOT) {
            /* not deliberate: this boot counts as failed */
            ESP_LOGE(TAG, "Tailscale not connected for %lu s: restarting the device",
                     (unsigned long)pl_ladder_reboot_after(&s_ladder));
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
        web_check(now);
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    }
}

esp_err_t pl_recovery_start(void) {
    pl_settings_t *s = malloc(sizeof(*s));
    if (!s) return ESP_ERR_NO_MEM;
    pl_settings_get(s);
    pl_ladder_cfg_t cfg = { s->recovery.ml_restart_after_s, s->recovery.reboot_after_s, s->recovery.reboot_after_max_s,
                            s->recovery.healthy_after_s, s->recovery.lkg_promote_after_s };
    memset(s, 0, sizeof(*s));
    free(s);
    pl_ladder_init(&s_ladder, &cfg, s_failed, now_s());
    return xTaskCreate(recovery_task, "pl_recovery", 5120, NULL, 4, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ---- state ---- */

void pl_recovery_get_info(pl_recovery_info_t *out) {
    memset(out, 0, sizeof(*out));
    uint32_t now = now_s();
    lock();
    out->failed_boots = s_failed;
    out->boot_settings = s_boot_settings;
    out->safe_mode = s_safe;
    out->pending = pl_revert_active(&s_rev);
    out->pending_left_s = pl_revert_left(&s_rev, now);
    out->pending_needs_connect = (s_rev.need & PL_REVERT_NEED_CONNECT) != 0;
    out->pending_needs_confirm = (s_rev.need & PL_REVERT_NEED_CONFIRM) != 0;
    out->have_lkg = s_have_lkg;
    out->lkg_same = s_lkg_same;
    out->have_revfrom = s_have_revfrom;
    snprintf(out->last_event, sizeof(out->last_event), "%s", s_last_event);
    out->reboot_in_s = s_reboot_in;
    out->ml_restarts = s_ml_restarts;
    out->ap_on = s_ap_reason != PL_AP_OFF;
    out->ap_reason = s_ap_reason;
    snprintf(out->ap_ssid, sizeof(out->ap_ssid), "%s", s_ap_ssid);
    snprintf(out->ap_psk, sizeof(out->ap_psk), "%s", s_ap_psk);
    out->ap_off_in_s = s_ap_off_in;
    unlock();
    out->ap_clients = pl_uplink_wifi_ap_clients();
}
