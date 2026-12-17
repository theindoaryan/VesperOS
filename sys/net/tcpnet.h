// SPDX-License-Identifier: BSD-3-Clause
#ifndef HESPERNET_TCPNET_H
#define HESPERNET_TCPNET_H
#include "tcp.h"

// the kernel's TCP instance, wired to IPv4 (RX hook)
tcp_stack_t *tcpnet(void);
void tcpnet_input(u32 src, u32 dst, const u8 *seg, u16 len);   // called by ipv4_input
void tcpnet_poll(void);                                         // main-loop hook: timers, ACKs, retransmits
void tcpnet_set_pump(void (*pump)(void));                       // what blocking calls run while they wait
#endif
