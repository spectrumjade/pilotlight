#include "pl_netbrowse.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Length of the valid UTF-8 sequence at s and its code point, or 0. */
static int utf8_next(const unsigned char *s, uint32_t *cp) {
    int n = s[0] < 0x80 ? 1 : (s[0] & 0xE0) == 0xC0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3 : (s[0] & 0xF8) == 0xF0 ? 4 : 0;
    if (!n) return 0;
    uint32_t c = n == 1 ? s[0] : s[0] & (0x7Fu >> n);
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;        /* also stops at the NUL */
        c = c << 6 | (s[i] & 0x3F);
    }
    static const uint32_t MIN[] = { 0, 0, 0x80, 0x800, 0x10000 };
    if (c < MIN[n] || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0;
    *cp = c;
    return n;
}

static bool hidden(uint32_t c) {
    return c < 0x20 || (c >= 0x7F && c < 0xA0) ||           /* control */
           c == 0x200E || c == 0x200F || c == 0x2028 || c == 0x2029 ||
           (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069);    /* text direction */
}

/* Copy as displayable UTF-8, cut at a character boundary. */
static void clean(char *dst, size_t size, const char *src) {
    size_t w = 0;
    const unsigned char *s = (const unsigned char *)(src ? src : "");
    while (*s) {
        uint32_t c;
        int n = utf8_next(s, &c);
        bool ok = n && !hidden(c);
        size_t len = ok ? (size_t)n : 1;
        if (w + len >= size) break;
        if (ok) memcpy(dst + w, s, len);
        else dst[w] = '?';
        w += len;
        s += n ? n : 1;
    }
    dst[w] = '\0';
}

void pl_nb_clear(pl_netbrowse_t *nb) {
    nb->count = 0;
    nb->truncated = false;
}

pl_nb_host_t *pl_nb_host(pl_netbrowse_t *nb, const char *name) {
    char n[PL_NB_NAME_MAX + 1];
    clean(n, sizeof(n), name);
    size_t len = strlen(n);
    if (len > 6 && strcasecmp(n + len - 6, ".local") == 0) n[len - 6] = '\0';
    if (!n[0]) return NULL;
    for (int i = 0; i < nb->count; i++) {
        if (strcasecmp(nb->hosts[i].name, n) == 0) return &nb->hosts[i];
    }
    if (nb->count == PL_NB_MAX_HOSTS) {
        nb->truncated = true;
        return NULL;
    }
    pl_nb_host_t *h = &nb->hosts[nb->count++];
    memset(h, 0, sizeof(*h));
    memcpy(h->name, n, sizeof(n));
    return h;
}

void pl_nb_add_ipv4(pl_nb_host_t *h, uint32_t ip) {
    if (!h->ipv4) h->ipv4 = ip;
}

static bool link_local(const uint8_t ip[16]) { return ip[0] == 0xFE && (ip[1] & 0xC0) == 0x80; }

void pl_nb_add_ipv6(pl_nb_host_t *h, const uint8_t ip[16]) {
    if (h->has_ipv6 && (!link_local(h->ipv6) || link_local(ip))) return;
    memcpy(h->ipv6, ip, 16);
    h->has_ipv6 = true;
}

void pl_nb_add_service(pl_netbrowse_t *nb, pl_nb_host_t *h, const char *type, const char *name, uint16_t port) {
    pl_nb_service_t s;
    memset(&s, 0, sizeof(s));
    clean(s.type, sizeof(s.type), type);
    for (char *c = s.type; *c; c++) {
        if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
    }
    clean(s.name, sizeof(s.name), name);
    s.port = port;
    for (int i = 0; i < h->service_count; i++) {
        const pl_nb_service_t *o = &h->services[i];
        if (o->port == port && strcmp(o->type, s.type) == 0 && strcasecmp(o->name, s.name) == 0) return;
    }
    if (h->service_count == PL_NB_MAX_SERVICES) {
        nb->truncated = true;
        return;
    }
    h->services[h->service_count++] = s;
}

static int by_type(const void *a, const void *b) {
    const pl_nb_service_t *x = a, *y = b;
    int c = strcmp(x->type, y->type);
    if (!c) c = strcasecmp(x->name, y->name);
    return c ? c : (int)x->port - (int)y->port;
}

static int by_name(const void *a, const void *b) {
    return strcasecmp(((const pl_nb_host_t *)a)->name, ((const pl_nb_host_t *)b)->name);
}

void pl_nb_sort(pl_netbrowse_t *nb) {
    for (int i = 0; i < nb->count; i++) {
        qsort(nb->hosts[i].services, nb->hosts[i].service_count, sizeof(pl_nb_service_t), by_type);
    }
    qsort(nb->hosts, (size_t)nb->count, sizeof(pl_nb_host_t), by_name);
}

/* RFC 6335: "_" and 1-15 letters, digits, hyphens (some devices also use "_"). */
static bool label_ok(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n < 2 || n > 16 || s[0] != '_') return false;
    for (const char *c = s + 1; *c; c++) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) {
            return false;
        }
    }
    return true;
}

bool pl_nb_add_type(pl_nb_types_t *t, const char *service, const char *proto) {
    if (!label_ok(service) || !proto || (strcasecmp(proto, "_tcp") != 0 && strcasecmp(proto, "_udp") != 0)) return false;
    char type[PL_NB_TYPE_MAX + 1];
    snprintf(type, sizeof(type), "%.16s.%.4s", service, proto);
    for (int i = 0; i < t->count; i++) {
        if (strcasecmp(t->types[i], type) == 0) return true;
    }
    if (t->count == PL_NB_MAX_TYPES) return false;
    memcpy(t->types[t->count++], type, sizeof(type));
    return true;
}
