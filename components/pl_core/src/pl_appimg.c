#include "pl_appimg.h"
#include <string.h>

#define IMAGE_MAGIC     0xE9
#define DESC_MAGIC      0xABCD5432u
#define DESC_OFF        32              /* 24-byte image header + 8-byte segment header */

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static void copy_str(char *dst, size_t dst_len, const uint8_t *src, size_t src_len) {
    size_t n = 0;
    while (n < src_len && n < dst_len - 1 && src[n]) n++;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

pl_appimg_result_t pl_appimg_parse(const uint8_t *buf, size_t len, pl_appimg_info_t *out) {
    memset(out, 0, sizeof(*out));
    if (len < PL_APPIMG_HEAD_LEN) return PL_APPIMG_SHORT;
    if (buf[0] != IMAGE_MAGIC) return PL_APPIMG_NOT_IMAGE;
    out->chip_id = (uint16_t)(buf[12] | buf[13] << 8);
    const uint8_t *d = buf + DESC_OFF;
    if (le32(d) != DESC_MAGIC) return PL_APPIMG_NO_DESC;
    copy_str(out->version, sizeof(out->version), d + 16, 32);
    copy_str(out->project_name, sizeof(out->project_name), d + 48, 32);
    copy_str(out->time, sizeof(out->time), d + 80, 16);
    copy_str(out->date, sizeof(out->date), d + 96, 16);
    copy_str(out->idf_ver, sizeof(out->idf_ver), d + 112, 32);
    memcpy(out->elf_sha256, d + 144, 32);
    return PL_APPIMG_OK;
}

void pl_appimg_sha_hex(const uint8_t sha[32], size_t n, char *out) {
    static const char hx[] = "0123456789abcdef";
    if (n > 32) n = 32;
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hx[sha[i] >> 4];
        out[2 * i + 1] = hx[sha[i] & 15];
    }
    out[2 * n] = '\0';
}
