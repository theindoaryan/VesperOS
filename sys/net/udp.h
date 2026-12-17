// SPDX-License-Identifier: BSD-3-Clause
#ifndef HESPERNET_UDP_H
#define HESPERNET_UDP_H
#include "netif.h"

// handlers run in rx context, they must not block, poll nics or do ARP-resolving sends
// copy the data and return
typedef void (*udp_handler_t)(netif_t *nif, u32 src_ip, u16 src_port,
                              const u8 *data, u16 len);

int  udp_bind(u16 port, udp_handler_t handler);   // 0 = ok, -1 = table full / in use
void udp_unbind(u16 port);

void udp_input(netif_t *nif, u32 src, u32 dst, const u8 *p, u16 len);

// routed unicast send (blocking ARP)
int  udp_send(u32 dst, u16 sport, u16 dport, const u8 *data, u16 len);

// limited broadcast from one interface, source 0.0.0.0 until configured, never blocks (dhcp)
int  udp_send_broadcast(netif_t *nif, u16 sport, u16 dport, const u8 *data, u16 len);

#endif
