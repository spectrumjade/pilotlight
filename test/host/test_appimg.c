/* App image header parsing (OTA upload pre-check). */
#include "pl_appimg.h"
#include "pl_test.h"

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void make_image(uint8_t *img) {
    memset(img, 0, PL_APPIMG_HEAD_LEN);
    img[0] = 0xE9;
    img[12] = PL_APPIMG_CHIP_ESP32S3;
    uint8_t *d = img + 32;
    put32(d, 0xABCD5432u);
    memcpy(d + 16, "98f761a-dirty", 13);
    memcpy(d + 48, "pilotlight", 10);
    memcpy(d + 80, "19:40:01", 8);
    memcpy(d + 96, "Dec 13 2026", 11);
    memcpy(d + 112, "v5.5.6", 6);
    for (int i = 0; i < 32; i++) d[144 + i] = (uint8_t)(0xa0 + i);
}

int main(void) {
    uint8_t img[PL_APPIMG_HEAD_LEN];
    pl_appimg_info_t info;
    make_image(img);
    PL_CHECK_EQ_U(pl_appimg_parse(img, sizeof(img), &info), PL_APPIMG_OK);
    PL_CHECK_EQ_U(info.chip_id, PL_APPIMG_CHIP_ESP32S3);
    PL_CHECK_STR(info.version, "98f761a-dirty");
    PL_CHECK_STR(info.project_name, "pilotlight");
    PL_CHECK_STR(info.idf_ver, "v5.5.6");
    PL_CHECK_STR(info.date, "Dec 13 2026");
    char hex[65];
    pl_appimg_sha_hex(info.elf_sha256, 8, hex);
    PL_CHECK_STR(hex, "a0a1a2a3a4a5a6a7");
    pl_appimg_sha_hex(info.elf_sha256, 40, hex);       /* clamped to 32 */
    PL_CHECK_EQ_U(strlen(hex), 64);

    PL_CHECK_EQ_U(pl_appimg_parse(img, sizeof(img) - 1, &info), PL_APPIMG_SHORT);
    img[0] = 0;
    PL_CHECK_EQ_U(pl_appimg_parse(img, sizeof(img), &info), PL_APPIMG_NOT_IMAGE);
    make_image(img);
    img[32] = 0;
    PL_CHECK_EQ_U(pl_appimg_parse(img, sizeof(img), &info), PL_APPIMG_NO_DESC);

    /* full 32-byte strings without a NUL are cut, not overrun */
    make_image(img);
    memset(img + 32 + 16, 'v', 32);
    memset(img + 32 + 48, 'p', 32);
    PL_CHECK_EQ_U(pl_appimg_parse(img, sizeof(img), &info), PL_APPIMG_OK);
    PL_CHECK_EQ_U(strlen(info.version), 32);
    PL_CHECK_EQ_U(strlen(info.project_name), 32);
    PL_TEST_DONE();
}
