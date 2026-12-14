/*
 * Firmware updates (docs/DESIGN.md section 7): upload into the other OTA
 * slot, the strict confirm of a freshly booted image, rollback detection.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* At boot, after NVS and settings: notices whether the last update was
 * rolled back (and logs it). */
void pl_ota_init(void);

/* Start the confirm watcher if the running image is pending verification.
 * Call once the web server is up. */
esp_err_t pl_ota_confirm_start(void);

/* An upload is in progress (LED pattern; the recovery ladder defers reboots). */
bool pl_ota_busy(void);

/* The running firmware is new and still on probation (PENDING_VERIFY). */
bool pl_ota_pending(void);

/* This boot is the one right after a rollback (it doesn't count as a
 * failed boot). Valid after pl_ota_init(). */
bool pl_ota_rolled_back_this_boot(void);

typedef struct {
    char running_slot[17];
    char version[33];
    char elf_sha[17];             /* first 8 bytes of the ELF SHA-256, hex */
    bool pending_verify;
    int confirm_left_s;           /* -1 unless pending_verify */
    char confirm_waiting_for[64]; /* what the confirm still waits for */
    char other_slot[17];
    char other_version[33];       /* "" if the slot holds no valid app */
    size_t slot_size;
    bool busy;
    size_t upload_done, upload_total;
    char last_result[16];         /* "", "confirmed", "rolled_back" */
    char last_version[33];        /* the update that last_result is about */
} pl_ota_info_t;

void pl_ota_get_info(pl_ota_info_t *out);

/* ---- upload (pl_web streams the request body through these) ---- */

typedef struct pl_ota_upload pl_ota_upload_t;

/* ESP_ERR_INVALID_STATE: another upload runs (or an update is being
 * confirmed); ESP_ERR_INVALID_SIZE: larger than the slot. err gets a
 * message for the user. */
esp_err_t pl_ota_upload_begin(size_t total, bool force, pl_ota_upload_t **out, char *err, size_t err_len);

/* Write the next piece. The first PL_APPIMG_HEAD_LEN bytes are checked
 * before anything is written: an ESP32-S3 image whose project is
 * "pilotlight" (unless force). */
esp_err_t pl_ota_upload_write(pl_ota_upload_t *u, const void *data, size_t len, char *err, size_t err_len);

/* Verify the whole image (esp_ota_end), make it the boot image and record
 * it as pending. version_out gets its version. The caller reboots. The
 * upload is freed in every case. */
esp_err_t pl_ota_upload_finish(pl_ota_upload_t *u, char version_out[33], char *err, size_t err_len);

void pl_ota_upload_abort(pl_ota_upload_t *u);

#ifdef __cplusplus
}
#endif
