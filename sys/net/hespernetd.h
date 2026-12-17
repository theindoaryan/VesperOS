// SPDX-License-Identifier: BSD-3-Clause
#ifndef HESPERNET_HESPERNETD_H
#define HESPERNET_HESPERNETD_H
#include "netif.h"

// hespernetd, the network manager: probes drivers, tracks link, non-blocking dhcp per interface, static config, event log
// runs as a service (on by default), no interrupts so hespernetd_poll() from the input pump drives it

typedef enum {
    NS_STOPPED = 0, NS_NOLINK, NS_DISCOVER, NS_REQUEST,
    NS_BOUND, NS_RENEW, NS_STATIC
} ns_state_t;

int  hespernetd_service_start(void);   // service hooks: 0 = success
void hespernetd_service_stop(void);
void hespernetd_poll(void);
bool hespernetd_running(void);

// boot helper: 1 once every interface settled or 10 s since t_start (a net_time_ms() value)
// a gigabit phy can need 4-5 s, so a down link gets 6.5 s
int  hespernetd_boot_ready(u32 t_start);

ns_state_t  hespernetd_state(const netif_t *nif);
const char *hespernetd_state_name(const netif_t *nif);
u32         hespernetd_lease_remaining_s(const netif_t *nif);   // 0 = n/a or infinite

void hespernetd_dhcp_restart(netif_t *nif);          // nif == NULL: all interfaces
int  hespernetd_set_static(netif_t *nif, u32 ip, u32 mask, u32 gw, u32 dns);  // 0 = ok

// bumped when an interface gets its first dhcp address (not renewals), lets the shell announce late leases
u32            hespernetd_bind_seq(void);
const netif_t *hespernetd_last_bound(void);

int         hespernetd_log_count(void);
const char *hespernetd_log_line(int i);              // 0 = oldest

#endif
