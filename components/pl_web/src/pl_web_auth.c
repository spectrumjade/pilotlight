/*
 * Admin password, sessions and the login rate limiter (docs/DESIGN.md 6.2).
 *
 * The password is stored as PBKDF2-HMAC-SHA256 (random 16-byte salt) in NVS
 * pl_sys/auth. A first boot generates one and prints it on the serial
 * console with printf, never ESP_LOG, so it doesn't reach the log ring that
 * the API serves. Until someone has chosen a password, pl_web_setup_token()
 * gives out a one-time token with which the web UI may set the first one; it
 * is only ever sent over USB (Improv). Sessions, token and limiter state
 * live in RAM only.
 */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "pl_password.h"
#include "pl_pbkdf2.h"
#include "pl_settings.h"
#include "pl_ratelimit.h"
#include "pl_web.h"
#include "pl_web_internal.h"
#include "sha/sha_core.h"

static const char *TAG = "pl_web";

#define NS          "pl_sys"
#define KEY         "auth"
#define ITERATIONS  10000          /* ~90 ms on the ESP32-S3 (pl_pbkdf2) */
#define PW_MIN      10
#define PW_MAX      64
#define SETUP_TTL_S 3600           /* since the token was last given out */

typedef struct {
    uint8_t version;               /* 1 */
    uint8_t generated;             /* 1: made by the device, nobody has chosen one yet */
    uint8_t reserved[2];
    uint32_t iterations;
    uint8_t salt[16];
    uint8_t hash[32];
} auth_rec_t;

static SemaphoreHandle_t s_lock;
static auth_rec_t s_rec;
static bool s_have_rec;
static bool s_nvs_ok;
static pl_sessions_t s_sessions;
static pl_ratelimit_t s_rl;
static char s_setup[PL_SESSION_HEX_LEN + 1];   /* "" = none given out */
static uint32_t s_setup_until;

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

static void fill_random(void *buf, size_t len) { esp_fill_random(buf, len); }

/* The SHA peripheral. The lock is the one TLS takes for SHA and AES. */
static void sha_acquire(void) {
    esp_sha_acquire_hardware();
    esp_sha_set_mode(SHA2_256);
}

static void sha_block(uint8_t *state, const uint8_t *data, bool first) {
    if (!first) esp_sha_write_digest_state(SHA2_256, state);
    esp_sha_block(SHA2_256, data, first);
    esp_sha_read_digest_state(SHA2_256, state);
}

static void derive(const char *pw, const uint8_t salt[16], uint32_t iters, uint8_t out[32]) {
    static const pl_sha256_hw_t hw = { sha_acquire, esp_sha_release_hardware, sha_block };
    int64_t t0 = esp_timer_get_time();
    pl_pbkdf2_sha256(&hw, pw, strlen(pw), salt, 16, iters, out);
    ESP_LOGD(TAG, "PBKDF2 (%lu iterations): %lld ms", (unsigned long)iters, (esp_timer_get_time() - t0) / 1000);
}

static esp_err_t store(const auth_rec_t *rec) {
    if (!s_nvs_ok) return ESP_OK;               /* RAM only this boot */
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, KEY, rec, sizeof(*rec));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* Hash pw into a new record and store it. Caller holds the lock. */
static esp_err_t set_locked(const char *pw, bool generated) {
    auth_rec_t rec = { .version = 1, .generated = generated, .iterations = ITERATIONS };
    esp_fill_random(rec.salt, sizeof(rec.salt));
    derive(pw, rec.salt, rec.iterations, rec.hash);
    esp_err_t err = store(&rec);
    if (err == ESP_OK) {
        s_rec = rec;
        s_have_rec = true;
        memset(s_setup, 0, sizeof(s_setup));
    }
    memset(&rec, 0, sizeof(rec));
    return err;
}

static void print_password(const char *pw, const char *why) {
    /* printf, not ESP_LOG: stays out of the log ring */
    printf("\n"
           "==============================================================\n"
           "  %s\n"
           "  Web admin password:  %s\n"
           "  It is shown only now. Change it in the web UI (Settings >\n"
           "  Password); 'password reset' on this console makes a new one.\n"
           "==============================================================\n\n",
           why, pw);
    fflush(stdout);
}

static esp_err_t generate_and_print(const char *why) {
    char pw[PL_WEB_PASSWORD_LEN + 1];
    pl_password_generate(pw, PL_WEB_PASSWORD_LEN, fill_random);
    lock();
    esp_err_t err = set_locked(pw, true);
    pl_sessions_end_all_except(&s_sessions, -1);
    unlock();
    if (err == ESP_OK) print_password(pw, why);
    memset(pw, 0, sizeof(pw));
    return err;
}

esp_err_t pl_web_auth_init(bool nvs_ok) {
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;
    s_nvs_ok = nvs_ok;
    pl_sessions_init(&s_sessions);
    pl_rl_init(&s_rl);
    if (nvs_ok) {
        nvs_handle_t h;
        size_t len = sizeof(s_rec);
        esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
        if (err == ESP_OK) {
            err = nvs_get_blob(h, KEY, &s_rec, &len);
            nvs_close(h);
        }
        if (err == ESP_OK && len == sizeof(s_rec) && s_rec.version == 1 && s_rec.iterations > 0) {
            s_have_rec = true;
            return ESP_OK;
        }
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE(TAG, "Reading the admin password: %s; making a new one", esp_err_to_name(err));
        }
        return generate_and_print("First start: a web admin password was generated.");
    }
    ESP_LOGW(TAG, "No NVS: the admin password lasts until the next reboot");
    return generate_and_print("Settings storage unavailable: temporary web admin password.");
}

esp_err_t pl_web_password_reset(void) {
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    return generate_and_print("A new web admin password was generated; everyone is logged out.");
}

bool pl_web_password_verify(const char *pw) {
    if (!pw || !s_have_rec) return false;
    lock();
    auth_rec_t rec = s_rec;
    unlock();
    uint8_t h[32];
    derive(pw, rec.salt, rec.iterations, h);
    uint8_t d = 0;
    for (int i = 0; i < 32; i++) d |= h[i] ^ rec.hash[i];
    memset(h, 0, sizeof(h));
    return d == 0;
}

static bool acceptable(const char *pw) {
    size_t n = pw ? strlen(pw) : 0;
    if (n < PW_MIN || n > PW_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        if ((unsigned char)pw[i] < 0x20 || pw[i] == 0x7f) return false;
    }
    return true;
}

bool pl_web_setup_open(void) {
    if (!pl_settings_is_provisioned()) return true;
    if (pl_settings_has_wifi() || !s_lock) return false;
    lock();
    bool generated = s_have_rec && s_rec.generated;
    unlock();
    return generated;
}

bool pl_web_setup_token(char out[PL_SESSION_HEX_LEN + 1]) {
    if (!s_lock) return false;
    lock();
    bool ok = s_have_rec && s_rec.generated;
    if (ok) {
        uint32_t now = pl_web_now_s();
        if (!s_setup[0] || now >= s_setup_until) {
            uint8_t b[PL_SESSION_TOKEN_LEN];
            esp_fill_random(b, sizeof(b));
            for (size_t i = 0; i < sizeof(b); i++) snprintf(s_setup + 2 * i, 3, "%02x", b[i]);
            memset(b, 0, sizeof(b));
        }
        s_setup_until = now + SETUP_TTL_S;
        memcpy(out, s_setup, sizeof(s_setup));
    }
    unlock();
    return ok;
}

esp_err_t pl_web_first_password(const char *setup, const char *pw, char token_out[PL_SESSION_HEX_LEN + 1]) {
    esp_err_t err = ESP_ERR_NOT_FOUND;
    uint32_t now = pl_web_now_s();
    lock();
    if (setup && strlen(setup) == PL_SESSION_HEX_LEN && s_setup[0] && now < s_setup_until) {
        uint8_t d = 0;
        for (int i = 0; i < PL_SESSION_HEX_LEN; i++) d |= (uint8_t)(setup[i] ^ s_setup[i]);
        if (d == 0) err = acceptable(pw) ? set_locked(pw, false) : ESP_ERR_INVALID_ARG;   /* ends the token */
    }
    if (err == ESP_OK) {
        uint8_t tok[PL_SESSION_TOKEN_LEN];
        pl_sessions_end_all_except(&s_sessions, -1);
        esp_fill_random(tok, sizeof(tok));
        pl_sessions_create(&s_sessions, tok, now, token_out);
        memset(tok, 0, sizeof(tok));
    }
    unlock();
    return err;
}

esp_err_t pl_web_password_set(const char *pw, int keep) {
    if (!acceptable(pw)) return ESP_ERR_INVALID_ARG;
    lock();
    esp_err_t err = set_locked(pw, false);
    if (err == ESP_OK) pl_sessions_end_all_except(&s_sessions, keep);
    unlock();
    return err;
}

const char *pl_web_login(const pl_ipaddr_t *peer, const char *pw, char token_out[PL_SESSION_HEX_LEN + 1],
                         uint32_t *retry_s) {
    uint32_t now = pl_web_now_s();
    *retry_s = 0;
    lock();
    uint32_t wait = pl_rl_check(&s_rl, peer, now);
    unlock();
    if (wait) {
        *retry_s = wait;
        return "429 Too Many Requests";
    }
    bool ok = pl_web_password_verify(pw);
    lock();
    if (ok) {
        pl_rl_success(&s_rl, peer);
        uint8_t tok[PL_SESSION_TOKEN_LEN];
        esp_fill_random(tok, sizeof(tok));
        pl_sessions_create(&s_sessions, tok, now, token_out);
        memset(tok, 0, sizeof(tok));
    } else {
        *retry_s = pl_rl_failure(&s_rl, peer, now);
    }
    unlock();
    if (!ok) ESP_LOGW(TAG, "Failed login%s", *retry_s ? " (source locked out for a while)" : "");
    return ok ? "200 OK" : "401 Unauthorized";
}

bool pl_web_session_check(const char *token, int *index) {
    lock();
    int i = pl_sessions_check(&s_sessions, token, pl_web_now_s());
    unlock();
    if (index) *index = i;
    return i >= 0;
}

void pl_web_session_end(const char *token) {
    lock();
    pl_sessions_end(&s_sessions, token);
    unlock();
}
