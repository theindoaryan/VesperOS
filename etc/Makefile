# SPDX-License-Identifier: BSD-3-Clause
SRCTOP ?= $(abspath ..)
# Configuration files and the empty directories every system has. An existing /etc/agni/rc.conf on a volume is never overwritten
# when base.tar is unpacked.
FILES=		agni/rc.conf agni/modules.conf agni/services.conf hostname fstab ttys twshrc vesper-utils-release
FILESDIR=	/etc
DIRS=		root tmp home mnt media opt run run/agni services lib/modules/aether lib/firmware lib64 proc sys boot dev usr/local usr/local/bin usr/share/man var/lib/agni/enabled \
		var var/log var/log/agni var/lib var/lib/agni var/lib/vpkg var/cache var/spool var/tmp \
		usr/share usr/bin usr/sbin usr/lib usr/include volumes volumes/system volumes/data volumes/archive volumes/snapshots
EXTRAMODES=	1777:tmp 1777:var/tmp 700:root

include $(SRCTOP)/share/mk/files.mk
