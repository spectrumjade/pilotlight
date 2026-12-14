/*
 * lwIP hooks, compiled into the lwip component via ESP_IDF_LWIP_HOOK_FILENAME
 * (see this component's CMakeLists.txt). Keep it to declarations: it is
 * included from lwIP's own headers.
 */
#pragma once

struct pbuf;
struct netif;

int pl_fwd_guard_ip4_input(struct pbuf *p, struct netif *inp);
#define LWIP_HOOK_IP4_INPUT(p, inp) pl_fwd_guard_ip4_input((p), (inp))
