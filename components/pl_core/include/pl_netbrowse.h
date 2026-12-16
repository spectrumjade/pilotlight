/*
 * pl_netbrowse: turns mDNS answers into a list of devices and the services
 * each offers (docs/DESIGN.md 4.9). Pure C, host-tested; the queries are in
 * pl_uplink (pl_mdns_scan.c). Names come from whoever is on the network:
 * invalid UTF-8, control and text-direction characters become '?'.
 * The caller serialises access.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_NB_MAX_HOSTS     128
#define PL_NB_MAX_SERVICES  16      /* per host */
#define PL_NB_MAX_TYPES     64
#define PL_NB_NAME_MAX      63
#define PL_NB_TYPE_MAX      23      /* "_http._tcp"; service names are at most 15 characters */

typedef struct {
    char type[PL_NB_TYPE_MAX + 1];  /* lowercase */
    char name[PL_NB_NAME_MAX + 1];  /* instance name */
    uint16_t port;
} pl_nb_service_t;

typedef struct {
    char name[PL_NB_NAME_MAX + 1];  /* host name without ".local" */
    uint32_t ipv4;                  /* host byte order, 0 = none */
    bool has_ipv6;
    uint8_t ipv6[16];
    uint8_t service_count;
    pl_nb_service_t services[PL_NB_MAX_SERVICES];
} pl_nb_host_t;

typedef struct {                    /* ~200 KB: keep it in PSRAM */
    int count;
    bool truncated;                 /* something didn't fit */
    pl_nb_host_t hosts[PL_NB_MAX_HOSTS];
} pl_netbrowse_t;

void pl_nb_clear(pl_netbrowse_t *nb);

/* The host, added if it is new (names match ignoring case). NULL if the name
 * is empty or the list is full. */
pl_nb_host_t *pl_nb_host(pl_netbrowse_t *nb, const char *name);

/* Addresses: the first IPv4 address stays; for IPv6 a global or unique local
 * one replaces a link-local one. */
void pl_nb_add_ipv4(pl_nb_host_t *h, uint32_t ip);
void pl_nb_add_ipv6(pl_nb_host_t *h, const uint8_t ip[16]);

/* Add a service once (it is answered over IPv4 and IPv6, and repeatedly). */
void pl_nb_add_service(pl_netbrowse_t *nb, pl_nb_host_t *h, const char *type, const char *name, uint16_t port);

/* Hosts by name, services by type; ignoring case. */
void pl_nb_sort(pl_netbrowse_t *nb);

/* Service types to ask for, without repeats. */
typedef struct {
    int count;
    char types[PL_NB_MAX_TYPES][PL_NB_TYPE_MAX + 1];
} pl_nb_types_t;

/* service "_http", proto "_tcp". False if malformed or the list is full;
 * true if it is in the list, now or already. */
bool pl_nb_add_type(pl_nb_types_t *t, const char *service, const char *proto);

#ifdef __cplusplus
}
#endif
