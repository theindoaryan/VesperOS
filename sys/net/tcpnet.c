// SPDX-License-Identifier: BSD-3-Clause
#include "tcpnet.h"
#include "ipv4.h"
#include "netif.h"
#include "netutil.h"

static tcp_stack_t g_tcp;
static bool inited = false;
static void (*g_pump)(void) = NULL;

static int  t_output(void *c, u32 dst, const u8 *seg, u16 len) { (void)c; return ipv4_send(dst, IPPROTO_TCP, seg, len); }
static u32  t_now(void *c) { (void)c; return net_time_ms(); }
static u32  t_lip(void *c, u32 dst) { (void)c; u32 nh; netif_t *n = net_route(dst, &nh); return n ? n->ip : 0; }
static void t_pump(void *c) { (void)c; if (g_pump) g_pump(); else net_poll_all(); }

tcp_stack_t *tcpnet(void) {
    if (!inited) { tcp_ops_t o = { t_output, t_now, t_lip, t_pump, 0 }; tcp_init(&g_tcp, &o); inited = true; }
    return &g_tcp;
}
void tcpnet_input(u32 src, u32 dst, const u8 *seg, u16 len) { tcp_input(tcpnet(), src, dst, seg, len); }
void tcpnet_poll(void) { if (inited) tcp_poll(&g_tcp); }
void tcpnet_set_pump(void (*pump)(void)) { g_pump = pump; }
