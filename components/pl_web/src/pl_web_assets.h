#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *path;       /* "/index.html" */
    const char *mime;
    const uint8_t *gz;      /* gzip-compressed content */
    size_t gz_len;
    const char *etag;       /* quoted */
} pl_web_asset_t;

extern const pl_web_asset_t pl_web_assets[];
extern const size_t pl_web_asset_count;
