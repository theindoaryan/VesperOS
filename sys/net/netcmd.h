// SPDX-License-Identifier: BSD-3-Clause
#ifndef HESPERNET_NETCMD_H
#define HESPERNET_NETCMD_H
#include "../include/types.h"

// shell commands for the net stack (ifconfig, lsnet, ping, nslookup, hespernetctl)
// returns 1 if argv[0] was one of them
int  netcmd_dispatch(int argc, char **argv);

// prints the per-interface summary shown at boot (after hespernetd has run)
void netcmd_boot_report(bool verbose);

// announces (one line) a DHCP lease that arrived after the boot-time wait
void netcmd_async_notice(void);
void netcmd_notice_sync(void);     // mark everything announced so far as already reported

// one pass of everything that must keep running while the shell waits for input
void netcmd_pump(void);

extern const char NETCMD_HELP[];

#endif
