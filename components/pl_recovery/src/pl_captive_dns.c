/*
 * Captive-portal DNS for the rescue AP: every A query gets the AP's own
 * address, every other type an empty answer. Bound to the AP address only,
 * so nothing on the LAN or tailnet ever sees it.
 */
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "pl_captive_dns.h"

static const char *TAG = "pl_dns";

static TaskHandle_t s_task;
static volatile uint32_t s_ip;      /* host byte order */

/* Build the answer in place. Returns its length, 0 to stay silent. */
static int answer(uint8_t *b, int n, int cap) {
    if (n < 12 || (b[2] & 0x80)) return 0;                   /* too short, or a response */
    uint16_t qd = (uint16_t)(b[4] << 8 | b[5]);
    if (qd != 1 || (b[2] & 0x78)) return 0;                  /* one standard query only */
    int i = 12;
    while (i < n && b[i]) {
        if (b[i] & 0xC0) return 0;                           /* no compression in questions */
        i += b[i] + 1;
    }
    if (i + 5 > n) return 0;
    uint16_t qtype = (uint16_t)(b[i + 1] << 8 | b[i + 2]);
    int qend = i + 5;
    bool a = qtype == 1;
    if (a && qend + 16 > cap) return 0;
    b[2] = 0x84 | (b[2] & 0x01);                             /* QR, AA, keep RD */
    b[3] = 0x00;                                             /* no RA, NOERROR */
    b[6] = 0;
    b[7] = a ? 1 : 0;                                        /* answers */
    b[8] = b[9] = b[10] = b[11] = 0;
    if (!a) return qend;
    uint8_t *r = b + qend;
    const uint8_t rr[] = { 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4 };   /* A IN TTL 30 */
    memcpy(r, rr, sizeof(rr));
    uint32_t ip = s_ip;
    r[12] = (uint8_t)(ip >> 24);
    r[13] = (uint8_t)(ip >> 16);
    r[14] = (uint8_t)(ip >> 8);
    r[15] = (uint8_t)ip;
    return qend + 16;
}

static void dns_task(void *arg) {
    (void)arg;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(s_ip) };
    if (fd < 0 || bind(fd, (struct sockaddr *)&me, sizeof(me)) != 0) {
        ESP_LOGE(TAG, "Can't listen on port 53");
        if (fd >= 0) close(fd);
        s_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    uint8_t buf[512];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) continue;
        int m = answer(buf, n, sizeof(buf));
        if (m > 0) sendto(fd, buf, m, 0, (struct sockaddr *)&from, fl);
    }
}

esp_err_t pl_captive_dns_start(uint32_t ap_ip) {
    s_ip = ap_ip;
    if (s_task) return ESP_OK;              /* already listening (the AP address never changes) */
    return xTaskCreate(dns_task, "pl_dns", 3072, NULL, 3, &s_task) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
