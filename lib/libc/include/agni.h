/* SPDX-License-Identifier: BSD-3-Clause */
/* VesperOS extensions: the Agni service interface of the kernel (see sbin/init) */
#ifndef _AGNI_H_
#define _AGNI_H_
#define AGNI_SVC_START 1       /* agni(AGNI_SVC_START, "hespernetd"): start a kernel service (network manager, input drivers ...) */
#define AGNI_SVC_STOP 2
#define AGNI_SVC_STATUS 3
#define AGNI_HOSTNAME 4        /* agni(AGNI_HOSTNAME, buf, size): the kernel's idea of the host name (from /etc/agni/rc.conf) */
#define AGNI_REBOOT 5
#define AGNI_HALT 6
#define AGNI_AUTH     10      /* agni(AGNI_AUTH, user, password, &rec): check a password, fill {uid, gid, home[40], shell[24]}; root only, 0 or -EACCES */
#define AGNI_RESOLVE  9       /* agni(AGNI_RESOLVE, name, &ip): DNS lookup, see vesper_resolve() in sys/socket.h */
#define AGNI_POWEROFF 8       /* agni(AGNI_POWEROFF): switch the machine off (root only; works on QEMU, Bochs, VirtualBox, see shutdown(8)) */
#define AGNI_BOOTDONE 7        /* init tells the kernel that boot is complete */
long agni(int op, ...);
#endif
