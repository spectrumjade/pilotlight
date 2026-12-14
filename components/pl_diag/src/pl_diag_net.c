/* Ping (esp_ping) and TCP connect tests. Names resolve through the
 * uplink's DNS; IPv4 is preferred when a name has both families. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "ping/ping_sock.h"
#include "pl_diag.h"

static void set_err(char *dst, size_t n, const char *msg) { snprintf(dst, n, "%s", msg); }

/* Resolve host into *ss; addr gets the text form. */
static bool resolve(const char *host, struct sockaddr_storage *ss, char *addr, size_t addr_len,
                    char *err, size_t err_len) {
    if (!host || !host[0] || strlen(host) > 253) {
        set_err(err, err_len, "invalid host");
        return false;
    }
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM, .ai_family = AF_UNSPEC };
    struct addrinfo *res = NULL;
    int rc = getaddrinfo(host, NULL, &hints, &res);
    if (rc != 0 || !res) {
        set_err(err, err_len, "could not resolve the name");
        return false;
    }
    struct addrinfo *pick = res;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        if (a->ai_family == AF_INET) {
            pick = a;
            break;
        }
    }
    memset(ss, 0, sizeof(*ss));
    memcpy(ss, pick->ai_addr, pick->ai_addrlen);
    if (pick->ai_family == AF_INET) {
        inet_ntop(AF_INET, &((struct sockaddr_in *)ss)->sin_addr, addr, addr_len);
    } else {
        inet_ntop(AF_INET6, &((struct sockaddr_in6 *)ss)->sin6_addr, addr, addr_len);
    }
    freeaddrinfo(res);
    return true;
}

/* ---- ping ---- */

typedef struct {
    pl_diag_ping_t *out;
    SemaphoreHandle_t done;
} ping_ctx_t;

static void on_success(esp_ping_handle_t h, void *arg) {
    ping_ctx_t *c = arg;
    uint16_t seq;
    uint32_t ms;
    esp_ping_get_profile(h, ESP_PING_PROF_SEQNO, &seq, sizeof(seq));
    esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &ms, sizeof(ms));
    if (seq >= 1 && seq <= PL_DIAG_PING_MAX) c->out->rtt_ms[seq - 1] = (int32_t)ms;
}

static void on_timeout(esp_ping_handle_t h, void *arg) { (void)h; (void)arg; }

static void on_end(esp_ping_handle_t h, void *arg) {
    ping_ctx_t *c = arg;
    uint32_t sent = 0, recv = 0;
    esp_ping_get_profile(h, ESP_PING_PROF_REQUEST, &sent, sizeof(sent));
    esp_ping_get_profile(h, ESP_PING_PROF_REPLY, &recv, sizeof(recv));
    c->out->sent = (int)sent;
    c->out->received = (int)recv;
    xSemaphoreGive(c->done);
}

esp_err_t pl_diag_ping(const char *host, int count, pl_diag_ping_t *out) {
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < PL_DIAG_PING_MAX; i++) out->rtt_ms[i] = -1;
    if (count < 1 || count > PL_DIAG_PING_MAX) {
        set_err(out->error, sizeof(out->error), "count must be 1-10");
        return ESP_ERR_INVALID_ARG;
    }
    struct sockaddr_storage ss;
    if (!resolve(host, &ss, out->addr, sizeof(out->addr), out->error, sizeof(out->error))) {
        return ESP_FAIL;
    }
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    if (ss.ss_family == AF_INET) {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)&ss;
        ip_addr_set_ip4_u32(&cfg.target_addr, s4->sin_addr.s_addr);
    } else {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&ss;
        IP_ADDR6(&cfg.target_addr, s6->sin6_addr.un.u32_addr[0], s6->sin6_addr.un.u32_addr[1],
                 s6->sin6_addr.un.u32_addr[2], s6->sin6_addr.un.u32_addr[3]);
    }
    cfg.count = (uint32_t)count;
    cfg.interval_ms = 500;
    cfg.timeout_ms = 1000;
    ping_ctx_t ctx = { .out = out, .done = xSemaphoreCreateBinary() };
    if (!ctx.done) return ESP_ERR_NO_MEM;
    esp_ping_callbacks_t cbs = { .cb_args = &ctx, .on_ping_success = on_success,
                                 .on_ping_timeout = on_timeout, .on_ping_end = on_end };
    esp_ping_handle_t h = NULL;
    esp_err_t err = esp_ping_new_session(&cfg, &cbs, &h);
    if (err == ESP_OK) err = esp_ping_start(h);
    if (err == ESP_OK) {
        if (xSemaphoreTake(ctx.done, pdMS_TO_TICKS(count * 1600 + 2000)) != pdTRUE) {
            esp_ping_stop(h);
            set_err(out->error, sizeof(out->error), "ping did not finish");
            err = ESP_ERR_TIMEOUT;
        }
    } else {
        set_err(out->error, sizeof(out->error), "could not start ping");
    }
    if (h) esp_ping_delete_session(h);
    vSemaphoreDelete(ctx.done);
    return err;
}

/* ---- TCP ---- */

esp_err_t pl_diag_tcp(const char *host, uint16_t port, uint32_t timeout_ms, pl_diag_tcp_t *out) {
    memset(out, 0, sizeof(*out));
    if (port == 0 || timeout_ms < 100 || timeout_ms > 10000) {
        set_err(out->error, sizeof(out->error), "port 1-65535, timeout 100-10000 ms");
        return ESP_ERR_INVALID_ARG;
    }
    struct sockaddr_storage ss;
    if (!resolve(host, &ss, out->addr, sizeof(out->addr), out->error, sizeof(out->error))) {
        return ESP_FAIL;
    }
    socklen_t sl;
    if (ss.ss_family == AF_INET) {
        ((struct sockaddr_in *)&ss)->sin_port = htons(port);
        sl = sizeof(struct sockaddr_in);
    } else {
        ((struct sockaddr_in6 *)&ss)->sin6_port = htons(port);
        sl = sizeof(struct sockaddr_in6);
    }
    int fd = socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        out->err = errno;
        set_err(out->error, sizeof(out->error), "no socket available");
        return ESP_FAIL;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    int64_t t0 = esp_timer_get_time();
    int rc = connect(fd, (struct sockaddr *)&ss, sl);
    if (rc != 0 && errno == EINPROGRESS) {
        fd_set wf;
        FD_ZERO(&wf);
        FD_SET(fd, &wf);
        struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
        rc = select(fd + 1, NULL, &wf, NULL, &tv);
        if (rc == 1) {
            int soerr = 0;
            socklen_t len = sizeof(soerr);
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len);
            rc = soerr ? -1 : 0;
            out->err = soerr;
        } else {
            out->err = rc == 0 ? ETIMEDOUT : errno;
            rc = -1;
        }
    } else if (rc != 0) {
        out->err = errno;
    }
    out->ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    out->ok = rc == 0;
    if (!out->ok) {
        switch (out->err) {
        case ETIMEDOUT:    set_err(out->error, sizeof(out->error), "timed out"); break;
        case ECONNREFUSED: set_err(out->error, sizeof(out->error), "connection refused"); break;
        case EHOSTUNREACH: set_err(out->error, sizeof(out->error), "host unreachable"); break;
        case ENETUNREACH:  set_err(out->error, sizeof(out->error), "network unreachable"); break;
        case ECONNRESET:   set_err(out->error, sizeof(out->error), "connection reset"); break;
        default:           snprintf(out->error, sizeof(out->error), "error %d", out->err); break;
        }
    }
    close(fd);
    return ESP_OK;
}

/* GET /api/health over loopback: exercises lwIP, httpd and our handlers. */
bool pl_diag_web_self_check(void) {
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
