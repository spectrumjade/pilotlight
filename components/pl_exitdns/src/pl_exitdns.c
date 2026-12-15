/*
 * One task, one select() loop: a listener, a few client connections (each
 * carries one query at a time; clients open more for parallel lookups) and
 * one UDP socket to the DNS servers. Nothing here blocks on the network.
 */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/dns.h"
#include "lwip/sockets.h"
#include "pl_doh.h"
#include "pl_exitdns.h"
#include "pl_ts.h"

static const char *TAG = "pl_exitdns";

#define CLIENTS       6
#define SERVERS       2
#define REQ_MAX       (PL_DOH_HEAD_MAX + PL_DOH_QUERY_MAX)
#define REPLY_MAX     4096
#define HEAD_ROOM     160               /* response head, sent together with the reply */
#define IDLE_MS       60000
#define REQUEST_MS    10000             /* to send a whole request */
#define TRIES         3
#define TASK_STACK    4096

static const uint16_t TRY_MS[TRIES] = { 1000, 1500, 2000 };   /* clients give up after 5 s */

typedef struct {
    int fd;                             /* -1 = free slot */
    bool waiting;                       /* for a DNS server */
    bool keep_alive;
    uint8_t tries;
    uint16_t client_id, id;             /* the client's query ID, and ours upstream */
    uint32_t server;                    /* asked last, network order */
    size_t len;                         /* bytes in buf */
    size_t head_len, body_len;          /* of the request being answered */
    int64_t active_ms;                  /* last progress */
    int64_t retry_ms;
    char *buf;                          /* REQ_MAX */
} client_t;

static client_t s_cl[CLIENTS];
static uint8_t *s_reply;                /* HEAD_ROOM + REPLY_MAX */
static int s_listen = -1, s_udp = -1;
static volatile uint32_t s_answered, s_failed, s_refused;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void drop(client_t *c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    c->waiting = false;
    c->len = 0;
}

static bool send_all(client_t *c, const void *p, size_t n) {
    /* The TCP send buffer (32 KB) holds far more than one answer: anything
     * that doesn't go out at once means a dead or stuck client. */
    return send(c->fd, p, n, MSG_DONTWAIT) == (ssize_t)n;
}

static bool send_status(client_t *c, int status, bool keep_alive) {
    char h[HEAD_ROOM];
    size_t n = pl_doh_response_head(status, 0, keep_alive, h, sizeof(h));
    return n && send_all(c, h, n) && keep_alive;
}

/* The network's DNS servers (IPv4), network order */
static int servers(uint32_t out[SERVERS]) {
    int n = 0;
    for (int i = 0; i < DNS_MAX_SERVERS && n < SERVERS; i++) {
        const ip_addr_t *a = dns_getserver((u8_t)i);
        if (!a || !IP_IS_V4(a) || ip_addr_isany(a)) continue;
        uint32_t v = ip4_addr_get_u32(ip_2_ip4(a));
        if (n == 0 || out[0] != v) out[n++] = v;
    }
    return n;
}

static void ask(client_t *c) {
    uint32_t sv[SERVERS];
    int n = servers(sv);
    c->retry_ms = now_ms() + TRY_MS[c->tries];
    if (n) {
        c->server = sv[c->tries % n];
        struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = c->server };
        sendto(s_udp, c->buf + c->head_len, c->body_len, MSG_DONTWAIT, (struct sockaddr *)&to, sizeof(to));
    }
    c->tries++;
}

static uint16_t fresh_id(void) {
    for (;;) {
        uint16_t id = (uint16_t)esp_random();
        bool used = false;
        for (int i = 0; i < CLIENTS; i++) used |= s_cl[i].waiting && s_cl[i].id == id;
        if (!used) return id;
    }
}

/* Act on what is in the buffer, if it is a whole request. */
static void process(client_t *c) {
    if (c->waiting || c->len == 0) return;
    pl_doh_req_t r;
    pl_doh_result_t res = pl_doh_parse(c->buf, c->len, &r);
    if (res == PL_DOH_MORE) return;
    uint8_t *q = (uint8_t *)c->buf + r.head_len;
    if (res == PL_DOH_READY && !pl_dns_query_ok(q, r.body_len)) {
        res = PL_DOH_ERROR;
        r.status = 400;
    }
    if (res == PL_DOH_ERROR) {
        send_status(c, r.status, false);
        drop(c);
        return;
    }
    c->head_len = r.head_len;
    c->body_len = r.body_len;
    c->keep_alive = r.keep_alive;
    c->client_id = pl_dns_id(q);
    c->id = fresh_id();
    pl_dns_set_id(q, c->id);
    c->waiting = true;
    c->tries = 0;
    ask(c);
}

/* The current request is answered: go on with what follows it. */
static void next_request(client_t *c, bool ok) {
    c->waiting = false;
    if (!ok || !c->keep_alive) {
        drop(c);
        return;
    }
    size_t used = c->head_len + c->body_len;
    memmove(c->buf, c->buf + used, c->len - used);
    c->len -= used;
    c->active_ms = now_ms();
    process(c);
}

static void on_reply(void) {
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    uint8_t *m = s_reply + HEAD_ROOM;
    ssize_t n = recvfrom(s_udp, m, REPLY_MAX, MSG_DONTWAIT, (struct sockaddr *)&from, &fl);
    if (n < PL_DNS_HEADER_LEN || from.sin_port != htons(53)) return;
    for (int i = 0; i < CLIENTS; i++) {
        client_t *c = &s_cl[i];
        if (!c->waiting || c->server != from.sin_addr.s_addr ||
            !pl_dns_reply_matches((uint8_t *)c->buf + c->head_len, c->body_len, m, (size_t)n)) continue;
        pl_dns_set_id(m, c->client_id);
        char h[HEAD_ROOM];
        size_t hl = pl_doh_response_head(200, (size_t)n, c->keep_alive, h, sizeof(h));
        memcpy(m - hl, h, hl);
        s_answered++;
        next_request(c, send_all(c, m - hl, hl + (size_t)n));
        return;
    }
}

static void on_client(client_t *c) {
    if (c->len >= REQ_MAX) {            /* pipelining beyond reason */
        drop(c);
        return;
    }
    ssize_t n = recv(c->fd, c->buf + c->len, REQ_MAX - c->len, MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
    if (n <= 0) {
        drop(c);
        return;
    }
    if (c->len == 0) c->active_ms = now_ms();
    c->len += (size_t)n;
    process(c);
}

static client_t *free_slot(void) {
    client_t *idle = NULL;
    for (int i = 0; i < CLIENTS; i++) {
        client_t *c = &s_cl[i];
        if (c->fd < 0) return c;
        if (!c->waiting && c->len == 0 && (!idle || c->active_ms < idle->active_ms)) idle = c;
    }
    if (idle) drop(idle);               /* a kept-alive connection nobody is using */
    return idle;
}

static void on_connection(client_t *c) {
    struct sockaddr_in peer;
    socklen_t pl = sizeof(peer);
    int fd = accept(s_listen, (struct sockaddr *)&peer, &pl);
    if (fd < 0) return;
    c->fd = fd;
    c->len = 0;
    c->waiting = false;
    c->active_ms = now_ms();
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (!pl_ts_exit_dns_allowed(ntohl(peer.sin_addr.s_addr))) {
        s_refused++;
        send_status(c, 403, false);
        drop(c);
    }
}

static void stop_listening(void) {
    for (int i = 0; i < CLIENTS; i++) drop(&s_cl[i]);
    if (s_listen >= 0) close(s_listen);
    if (s_udp >= 0) close(s_udp);
    s_listen = s_udp = -1;
}

static bool start_listening(uint32_t ip) {
    s_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    s_udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    int one = 1;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PL_TS_EXIT_DNS_PORT),
                             .sin_addr.s_addr = htonl(ip) };
    struct sockaddr_in any = { .sin_family = AF_INET };
    if (s_listen < 0 || s_udp < 0 ||
        setsockopt(s_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 ||
        bind(s_listen, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(s_listen, 4) != 0 ||
        fcntl(s_listen, F_SETFL, O_NONBLOCK) != 0 || bind(s_udp, (struct sockaddr *)&any, sizeof(any)) != 0) {
        ESP_LOGE(TAG, "Can't listen on port %d: errno %d", PL_TS_EXIT_DNS_PORT, errno);
        stop_listening();
        return false;
    }
    ESP_LOGI(TAG, "Answering DNS for exit-node clients on port %d", PL_TS_EXIT_DNS_PORT);
    return true;
}

static void exitdns_task(void *arg) {
    (void)arg;
    uint32_t ip = 0;                    /* listening on */
    int64_t next_check = 0;
    for (;;) {
        int64_t now = now_ms();
        if (now >= next_check) {
            uint32_t want = pl_ts_exit_node_ip();
            if (want != ip) {
                stop_listening();
                ip = want && start_listening(want) ? want : 0;
                next_check = now + (want && !ip ? 10000 : 1000);
            } else {
                next_check = now + 1000;
            }
        }
        if (!ip) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        for (int i = 0; i < CLIENTS; i++) {
            client_t *c = &s_cl[i];
            if (c->fd < 0) continue;
            if (c->waiting && now >= c->retry_ms) {
                if (c->tries < TRIES) {
                    ask(c);
                } else {
                    s_failed++;
                    next_request(c, send_status(c, 504, c->keep_alive));   /* the client reports SERVFAIL */
                }
            } else if (!c->waiting && now - c->active_ms >= (c->len ? REQUEST_MS : IDLE_MS)) {
                drop(c);
            }
        }

        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s_listen, &rd);
        FD_SET(s_udp, &rd);
        int max = s_listen > s_udp ? s_listen : s_udp;
        for (int i = 0; i < CLIENTS; i++) {
            if (s_cl[i].fd < 0 || s_cl[i].waiting) continue;
            FD_SET(s_cl[i].fd, &rd);
            if (s_cl[i].fd > max) max = s_cl[i].fd;
        }
        struct timeval tv = { .tv_usec = 250000 };
        if (select(max + 1, &rd, NULL, NULL, &tv) <= 0) continue;
        /* Clients first: on_connection() may reuse a slot (and its fd number). */
        for (int i = 0; i < CLIENTS; i++) {
            if (s_cl[i].fd >= 0 && !s_cl[i].waiting && FD_ISSET(s_cl[i].fd, &rd)) on_client(&s_cl[i]);
        }
        if (FD_ISSET(s_udp, &rd)) on_reply();
        if (FD_ISSET(s_listen, &rd)) {
            client_t *c = free_slot();
            if (c) on_connection(c);
            else vTaskDelay(pdMS_TO_TICKS(10));   /* all busy: it waits in the backlog */
        }
    }
}

esp_err_t pl_exitdns_start(void) {
    s_reply = heap_caps_malloc(HEAD_ROOM + REPLY_MAX, MALLOC_CAP_SPIRAM);
    char *bufs = heap_caps_malloc(CLIENTS * REQ_MAX, MALLOC_CAP_SPIRAM);
    if (!s_reply || !bufs) return ESP_ERR_NO_MEM;
    for (int i = 0; i < CLIENTS; i++) {
        s_cl[i].fd = -1;
        s_cl[i].buf = bufs + i * REQ_MAX;
    }
    return xTaskCreate(exitdns_task, "pl_exitdns", TASK_STACK, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void pl_exitdns_get_stats(pl_exitdns_stats_t *out) {
    *out = (pl_exitdns_stats_t){ .answered = s_answered, .failed = s_failed, .refused = s_refused };
}
