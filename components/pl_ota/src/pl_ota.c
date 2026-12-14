/*
 * Firmware updates (docs/DESIGN.md section 6).
 *
 * Upload: the first bytes of the image are checked (ESP32-S3 image, project
 * "pilotlight") before the other slot is touched; then the image's range is
 * erased and it streams in, esp_ota_end() verifies it, and it becomes the boot
 * image. Uploads are serialized: httpd serves one request at a time. Its version and ELF SHA-256 are recorded in NVS (pl_sys/ota_pend).
 *
 * Confirm: the new image boots PENDING_VERIFY (bootloader rollback is on).
 * A watcher marks it valid only when Tailscale has been connected for 10 s
 * (or, on an unprovisioned device, the web server has been healthy for
 * 60 s), a loopback GET /api/health answers 200, and the internal heap is
 * above 40 KB, all at the same time. If ota.confirm_timeout_s passes first
 * it reboots and the bootloader goes back to the previous image. (A task
 * watchdog event panics and reboots, which has the same effect.)
 *
 * Rollback detection: at boot, an ota_pend record whose image is now the
 * "last invalid" partition means the update was rolled back.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "pl_appimg.h"
#include "pl_ota.h"
#include "pl_settings.h"
#include "pl_ts.h"

static const char *TAG = "pl_ota";

#define NS               "pl_sys"
#define KEY_PEND         "ota_pend"
#define KEY_LAST         "ota_last"
#define CONNECTED_MIN_S  10
#define WEB_ONLY_MIN_S   60
#define HEAP_MIN         (40 * 1024)

typedef struct {
    char version[33];
    uint8_t sha[32];
} pend_rec_t;

typedef struct {
    uint8_t result;          /* 1 confirmed, 2 rolled back */
    char version[33];
} last_rec_t;

struct pl_ota_upload {
    const esp_partition_t *part;
    esp_ota_handle_t handle;
    bool begun, force;
    size_t total, done;
    uint8_t head[PL_APPIMG_HEAD_LEN];
    size_t head_len;
    pl_appimg_info_t info;
    int last_pct;
};

static SemaphoreHandle_t s_lock;
static bool s_busy;
static size_t s_done, s_total;
static volatile int s_confirm_left = -1;
static char s_waiting[64];
static last_rec_t s_last;
static bool s_rolled_back;

/* ---- NVS records ---- */

static bool nvs_get(const char *key, void *buf, size_t len) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = len;
    esp_err_t err = nvs_get_blob(h, key, buf, &n);
    nvs_close(h);
    return err == ESP_OK && n == len;
}

static void nvs_put(const char *key, const void *buf, size_t len) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err = buf ? nvs_set_blob(h, key, buf, len) : nvs_erase_key(h, key);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) nvs_commit(h);
    else ESP_LOGW(TAG, "NVS %s: %s", key, esp_err_to_name(err));
    nvs_close(h);
}

static void record_last(uint8_t result, const char *version) {
    memset(&s_last, 0, sizeof(s_last));
    s_last.result = result;
    snprintf(s_last.version, sizeof(s_last.version), "%s", version);
    nvs_put(KEY_LAST, &s_last, sizeof(s_last));
    nvs_put(KEY_PEND, NULL, 0);
}

/* ---- boot ---- */

static bool running_pending(void) {
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    return run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void pl_ota_init(void) {
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    nvs_get(KEY_LAST, &s_last, sizeof(s_last));
    s_last.version[sizeof(s_last.version) - 1] = '\0';

    pend_rec_t pend;
    if (!nvs_get(KEY_PEND, &pend, sizeof(pend))) return;
    pend.version[sizeof(pend.version) - 1] = '\0';
    const esp_app_desc_t *me = esp_app_get_description();
    if (memcmp(pend.sha, me->app_elf_sha256, 32) == 0) {
        if (!running_pending()) record_last(1, pend.version);    /* confirmed before a crash */
        else ESP_LOGI(TAG, "New firmware %s: waiting to confirm it", pend.version);
        return;
    }
    /* Running something else. A rollback leaves the update as the last invalid partition. */
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    if (bad && esp_ota_get_partition_description(bad, &d) == ESP_OK && memcmp(d.app_elf_sha256, pend.sha, 32) == 0) {
        ESP_LOGE(TAG, "Firmware %s didn't pass its checks and was rolled back; running %s again", pend.version,
                 me->version);
        record_last(2, pend.version);
        s_rolled_back = true;
    } else {
        nvs_put(KEY_PEND, NULL, 0);     /* superseded (e.g. flashed over USB) */
    }
}

/* ---- confirm ---- */

/* GET /api/health over loopback: exercises lwIP, httpd and our handlers. */
static bool health_ok(void) {
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return false;
    struct timeval tv = { .tv_sec = 3 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(80), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    bool ok = false;
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0) {
        static const char req[] = "GET /api/health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
        char buf[512];
        if (send(fd, req, sizeof(req) - 1, 0) == (int)sizeof(req) - 1) {
            /* Read the whole response before closing: closing with unread
             * data resets the connection while httpd is still sending,
             * which it logs as an error on every check. httpd may keep the
             * connection open, so stop at headers + Content-Length. */
            size_t got = 0, need = 0;
            int n;
            while (got < sizeof(buf) - 1 && (n = recv(fd, buf + got, sizeof(buf) - 1 - got, 0)) > 0) {
                got += (size_t)n;
                buf[got] = '\0';
                char *end = strstr(buf, "\r\n\r\n");
                if (!end) continue;
                char *cl = strcasestr(buf, "\r\nContent-Length:");
                need = (size_t)(end + 4 - buf) + (cl && cl < end ? (size_t)atoi(cl + 17) : 0);
                if (got >= need) break;
            }
            ok = need && got >= need && strncmp(buf, "HTTP/1.1 200", 12) == 0;
        }
    }
    close(fd);
    return ok;
}

static void set_waiting(const char *w) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_waiting, sizeof(s_waiting), "%s", w);
    xSemaphoreGive(s_lock);
}

static void confirm_task(void *arg) {
    (void)arg;
    pl_settings_t *s = malloc(sizeof(*s));
    uint32_t timeout = 300;
    bool provisioned = pl_settings_is_provisioned();
    if (s) {
        pl_settings_get(s);
        timeout = s->ota.confirm_timeout_s;
        memset(s, 0, sizeof(*s));
        free(s);
    }
    const esp_app_desc_t *me = esp_app_get_description();
    ESP_LOGW(TAG, "Firmware %s is on probation: it must connect%s within %lu s or the previous firmware returns",
             me->version, provisioned ? " to Tailscale" : " (web server only: not provisioned)", (unsigned long)timeout);
    int64_t start = esp_timer_get_time();
    int64_t web_ok_since = 0;
    pl_ts_status_t *ts = malloc(sizeof(*ts));
    for (;;) {
        uint32_t elapsed = (uint32_t)((esp_timer_get_time() - start) / 1000000);
        s_confirm_left = elapsed >= timeout ? 0 : (int)(timeout - elapsed);
        if (elapsed >= timeout) break;

        bool web = health_ok();
        int64_t now = esp_timer_get_time();
        if (!web) web_ok_since = 0;
        else if (!web_ok_since) web_ok_since = now;
        bool connected;
        if (provisioned) {
            if (ts) pl_ts_get_status(ts);
            connected = ts && ts->running && ts->state == ML_STATE_CONNECTED && ts->connected_for_s >= CONNECTED_MIN_S;
        } else {
            connected = web_ok_since && (now - web_ok_since) / 1000000 >= WEB_ONLY_MIN_S;
        }
        bool heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) > HEAP_MIN;

        if (connected && web && heap) {
            esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "Firmware %s confirmed", me->version);
                record_last(1, me->version);
                s_confirm_left = -1;
                set_waiting("");
                free(ts);
                vTaskDelete(NULL);
                return;
            }
            ESP_LOGE(TAG, "Confirming failed: %s", esp_err_to_name(err));
        }
        set_waiting(!connected ? (provisioned ? "Tailscale connected for 10 s" : "web server healthy for 60 s")
                    : !web     ? "the web server to answer"
                               : "more free memory");
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGE(TAG, "Firmware %s wasn't confirmed in time (still waiting for %s); restarting into the previous one",
             me->version, s_waiting);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

esp_err_t pl_ota_confirm_start(void) {
    if (!running_pending()) return ESP_OK;
    s_confirm_left = 0;
    return xTaskCreate(confirm_task, "pl_ota_ok", 4096, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

/* ---- info ---- */

bool pl_ota_busy(void) { return s_busy; }

bool pl_ota_pending(void) { return running_pending(); }

bool pl_ota_rolled_back_this_boot(void) { return s_rolled_back; }

void pl_ota_get_info(pl_ota_info_t *out) {
    memset(out, 0, sizeof(*out));
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_app_desc_t *me = esp_app_get_description();
    snprintf(out->running_slot, sizeof(out->running_slot), "%s", run ? run->label : "?");
    snprintf(out->version, sizeof(out->version), "%s", me->version);
    pl_appimg_sha_hex(me->app_elf_sha256, 8, out->elf_sha);
    out->pending_verify = running_pending();
    out->confirm_left_s = out->pending_verify ? s_confirm_left : -1;
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (next) {
        snprintf(out->other_slot, sizeof(out->other_slot), "%s", next->label);
        out->slot_size = next->size;
        esp_app_desc_t d;
        if (esp_ota_get_partition_description(next, &d) == ESP_OK) {
            snprintf(out->other_version, sizeof(out->other_version), "%s", d.version);
        }
    }
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    out->busy = s_busy;
    out->upload_done = s_done;
    out->upload_total = s_total;
    snprintf(out->confirm_waiting_for, sizeof(out->confirm_waiting_for), "%s", out->pending_verify ? s_waiting : "");
    if (s_lock) xSemaphoreGive(s_lock);
    snprintf(out->last_result, sizeof(out->last_result), "%s",
             s_last.result == 1 ? "confirmed" : s_last.result == 2 ? "rolled_back" : "");
    snprintf(out->last_version, sizeof(out->last_version), "%s", s_last.version);
}

/* ---- upload ---- */

esp_err_t pl_ota_upload_begin(size_t total, bool force, pl_ota_upload_t **out, char *err, size_t err_len) {
    *out = NULL;
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (running_pending()) {
        /* the other slot is what we'd fall back to: keep it */
        snprintf(err, err_len, "the running firmware is still being confirmed; try again once it is");
        return ESP_ERR_INVALID_STATE;
    }
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next) {
        snprintf(err, err_len, "no OTA slot to write to");
        return ESP_FAIL;
    }
    if (total < PL_APPIMG_HEAD_LEN || total > next->size) {
        snprintf(err, err_len, "the image must be between %u and %u bytes", (unsigned)PL_APPIMG_HEAD_LEN,
                 (unsigned)next->size);
        return ESP_ERR_INVALID_SIZE;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool busy = s_busy;
    if (!busy) {
        s_busy = true;
        s_done = 0;
        s_total = total;
    }
    xSemaphoreGive(s_lock);
    if (busy) {
        snprintf(err, err_len, "another upload is in progress");
        return ESP_ERR_INVALID_STATE;
    }
    pl_ota_upload_t *u = calloc(1, sizeof(*u));
    if (!u) {
        s_busy = false;
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    u->part = next;
    u->total = total;
    u->force = force;
    *out = u;
    ESP_LOGI(TAG, "Receiving firmware (%u bytes) into %s", (unsigned)total, next->label);
    return ESP_OK;
}

static esp_err_t check_head(pl_ota_upload_t *u, char *err, size_t err_len) {
    pl_appimg_result_t r = pl_appimg_parse(u->head, u->head_len, &u->info);
    if (r != PL_APPIMG_OK) {
        snprintf(err, err_len, "%s", r == PL_APPIMG_NOT_IMAGE ? "not an ESP32 firmware image (use the .bin, not the .elf)"
                                                             : "not an ESP-IDF app image");
        return ESP_ERR_INVALID_ARG;
    }
    if (u->info.chip_id != PL_APPIMG_CHIP_ESP32S3) {
        snprintf(err, err_len, "the image was built for another chip (ID %u), not the ESP32-S3", u->info.chip_id);
        return ESP_ERR_INVALID_ARG;
    }
    if (!u->force && strcmp(u->info.project_name, "pilotlight") != 0) {
        snprintf(err, err_len, "the image is \"%.32s\", not Pilot Light (add ?force=1 to install it anyway)",
                 u->info.project_name);
        return ESP_ERR_INVALID_ARG;
    }
    /* Erase the image's range up front: block erases, several times
     * faster than erasing sector by sector as the data arrives. */
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = esp_ota_begin(u->part, u->total, &u->handle);
    if (e != ESP_OK) {
        snprintf(err, err_len, "couldn't start writing: %s", esp_err_to_name(e));
        return e;
    }
    u->begun = true;
    ESP_LOGI(TAG, "Erased %u bytes in %lld ms", (unsigned)u->total, (esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "Image: %s %s (ESP-IDF %s)", u->info.project_name, u->info.version, u->info.idf_ver);
    return esp_ota_write(u->handle, u->head, u->head_len);
}

esp_err_t pl_ota_upload_write(pl_ota_upload_t *u, const void *data, size_t len, char *err, size_t err_len) {
    const uint8_t *p = data;
    if (u->done + len > u->total) {
        snprintf(err, err_len, "more data than announced");
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t e = ESP_OK;
    if (!u->begun) {
        size_t take = sizeof(u->head) - u->head_len;
        if (take > len) take = len;
        memcpy(u->head + u->head_len, p, take);
        u->head_len += take;
        p += take;
        len -= take;
        u->done += take;
        if (u->head_len == sizeof(u->head)) e = check_head(u, err, err_len);
    }
    if (e == ESP_OK && len) {
        e = esp_ota_write(u->handle, p, len);
        if (e != ESP_OK) snprintf(err, err_len, "writing to flash failed: %s", esp_err_to_name(e));
        u->done += len;
    }
    s_done = u->done;
    int pct = (int)(u->done * 100 / u->total);
    if (pct / 25 != u->last_pct / 25) ESP_LOGI(TAG, "Received %d%%", pct);
    u->last_pct = pct;
    return e;
}

void pl_ota_upload_abort(pl_ota_upload_t *u) {
    if (!u) return;
    if (u->begun) esp_ota_abort(u->handle);
    ESP_LOGW(TAG, "Upload abandoned at %u of %u bytes", (unsigned)u->done, (unsigned)u->total);
    free(u);
    s_busy = false;
}

esp_err_t pl_ota_upload_finish(pl_ota_upload_t *u, char version_out[33], char *err, size_t err_len) {
    esp_err_t e = ESP_OK;
    if (u->done != u->total || !u->begun) {
        snprintf(err, err_len, "the upload is incomplete");
        e = ESP_ERR_INVALID_SIZE;
    }
    if (e == ESP_OK) {
        e = esp_ota_end(u->handle);
        u->begun = false;
        if (e == ESP_ERR_OTA_VALIDATE_FAILED) {
            snprintf(err, err_len, "the image failed verification (corrupt, or not for this device)");
        } else if (e != ESP_OK) {
            snprintf(err, err_len, "finishing the write failed: %s", esp_err_to_name(e));
        }
    }
    if (e == ESP_OK) {
        e = esp_ota_set_boot_partition(u->part);
        if (e != ESP_OK) snprintf(err, err_len, "couldn't select the new image: %s", esp_err_to_name(e));
    }
    if (e == ESP_OK) {
        pend_rec_t pend = { 0 };
        snprintf(pend.version, sizeof(pend.version), "%s", u->info.version);
        memcpy(pend.sha, u->info.elf_sha256, 32);
        nvs_put(KEY_PEND, &pend, sizeof(pend));
        snprintf(version_out, 33, "%s", u->info.version);
        ESP_LOGI(TAG, "Firmware %s written to %s; it starts on the next boot", u->info.version, u->part->label);
    }
    if (u->begun) esp_ota_abort(u->handle);
    free(u);
    s_busy = false;
    return e;
}
