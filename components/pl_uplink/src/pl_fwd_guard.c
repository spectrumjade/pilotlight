#include "pl_fwd_guard.h"
#include "pl_lwip_hooks.h"
#include "esp_log.h"
#include "esp_netif_net_stack.h"
#include "lwip/ip4.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/ip4.h"

static const char *TAG = "pl_fwd_guard";

#define MAX_WATCHED 4

/* Written before the interface carries traffic, read on tcpip_thread. */
static struct netif *volatile s_watched[MAX_WATCHED];
static volatile uint32_t s_drops;

esp_err_t pl_fwd_guard_watch(esp_netif_t *netif) {
    struct netif *n = netif ? esp_netif_get_netif_impl(netif) : NULL;
    if (!n) return ESP_ERR_INVALID_ARG;
    for (int i = 0; i < MAX_WATCHED; i++) {
        if (s_watched[i] == n) return ESP_OK;
        if (!s_watched[i]) {
            s_watched[i] = n;
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

uint32_t pl_fwd_guard_drops(void) {
    return s_drops;
}

/* LWIP_HOOK_IP4_INPUT: runs on tcpip_thread for every IPv4 packet, before
 * lwIP has validated the header and before NAPT rewrites a reply's
 * destination. Returns 1 if the packet was consumed (freed). */
int pl_fwd_guard_ip4_input(struct pbuf *p, struct netif *inp) {
    bool watched = false;
    for (int i = 0; i < MAX_WATCHED && !watched; i++) watched = s_watched[i] == inp;
    if (!watched || !p || p->len < IP_HLEN) return 0;   /* lwIP rejects runts itself */

    const struct ip_hdr *h = (const struct ip_hdr *)p->payload;
    ip4_addr_t dest;
    ip4_addr_copy(dest, h->dest);
    const ip4_addr_t *own = netif_ip4_addr(inp);

    if (ip4_addr_isany(own) ||                   /* no address yet: DHCP must get through */
        ip4_addr_cmp(&dest, own) ||
        ip4_addr_isbroadcast(&dest, inp) ||
        ip4_addr_ismulticast(&dest)) {
        return 0;
    }
    /* Addressed to someone else (or to another of our interfaces, such as
     * the tailnet address): an attempt to route through us. */
    uint32_t n = ++s_drops;
    if ((n & (n - 1)) == 0) {   /* log the 1st, 2nd, 4th, 8th ... drop */
        ip4_addr_t src;
        ip4_addr_copy(src, h->src);
        char s_src[IP4ADDR_STRLEN_MAX], s_dst[IP4ADDR_STRLEN_MAX];
        ESP_LOGW(TAG, "Dropped a packet from %s to %s arriving on %c%c%u (%lu so far)",
                 ip4addr_ntoa_r(&src, s_src, sizeof(s_src)), ip4addr_ntoa_r(&dest, s_dst, sizeof(s_dst)),
                 inp->name[0], inp->name[1], inp->num, (unsigned long)n);
    }
    pbuf_free(p);
    return 1;
}
