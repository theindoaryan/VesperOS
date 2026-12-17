/* SPDX-License-Identifier: BSD-3-Clause */
#ifndef _SYS_SOCKET_H
#define _SYS_SOCKET_H
#include <stdint.h>
#include <stddef.h>
/* TCP over IPv4 only for now (VesperOS 1). The calls are the BSD ones. */
#define AF_INET      2
#define SOCK_STREAM  1
#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2
struct in_addr { uint32_t s_addr; };                          /* network byte order, as in BSD */
struct sockaddr { uint16_t sa_family; char sa_data[14]; };
struct sockaddr_in { uint16_t sin_family; uint16_t sin_port; struct in_addr sin_addr; uint8_t sin_zero[8]; };
typedef unsigned int socklen_t;
static inline uint16_t htons(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static inline uint32_t htonl(uint32_t v) { return ((v & 0xffu) << 24) | ((v & 0xff00u) << 8) | ((v >> 8) & 0xff00u) | (v >> 24); }
int socket(int domain, int type, int protocol);
int connect(int fd, const struct sockaddr *addr, socklen_t len);
ssize_t send(int fd, const void *buf, size_t len, int flags);
ssize_t recv(int fd, void *buf, size_t len, int flags);
int shutdown(int fd, int how);
/* name -> IPv4 address (host byte order, first octet in the top byte). 0 = ok, -1 = unknown host or no DNS server */
int vesper_resolve(const char *name, uint32_t *ip);
#endif
