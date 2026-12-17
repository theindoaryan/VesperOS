// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_NETFETCH_H
#define VESPEROS_NETFETCH_H
#include "../include/types.h"
// `wget <url> [file]`: HTTP GET over the TCP stack
void netfetch_command(int argc, char **argv);
// `tcpstat`: socket table and counters
void netfetch_tcpstat(void);
// fetch http://host/path into the volume file `dest`, returns 0 or a negative HTTP_E_/TCP_E_/errno code
int  netfetch_to_file(const char *url, const char *dest, u32 *bytes, bool verbose);
#endif
