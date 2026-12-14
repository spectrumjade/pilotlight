/*
 * The start of an ESP-IDF app image, as uploaded for OTA: the image header
 * (magic 0xE9, chip ID), then the first segment, which begins with the app
 * description (version, project name, ELF SHA-256). Parsing these early
 * lets an upload be refused before anything is written to flash. Pure code,
 * no ESP-IDF headers; the layout is fixed by the image format.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_APPIMG_HEAD_LEN   (32 + 256)     /* bytes needed to parse */
#define PL_APPIMG_CHIP_ESP32S3 9

typedef struct {
    uint16_t chip_id;
    char version[33];
    char project_name[33];
    char idf_ver[33];
    char date[17], time[17];
    uint8_t elf_sha256[32];
} pl_appimg_info_t;

typedef enum {
    PL_APPIMG_OK = 0,
    PL_APPIMG_SHORT,          /* fewer than PL_APPIMG_HEAD_LEN bytes */
    PL_APPIMG_NOT_IMAGE,      /* image magic missing */
    PL_APPIMG_NO_DESC,        /* app description magic missing */
} pl_appimg_result_t;

pl_appimg_result_t pl_appimg_parse(const uint8_t *buf, size_t len, pl_appimg_info_t *out);

/* First n bytes of the ELF SHA-256 as lowercase hex (n <= 32; out holds 2n+1). */
void pl_appimg_sha_hex(const uint8_t sha[32], size_t n, char *out);

#ifdef __cplusplus
}
#endif
