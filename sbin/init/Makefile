# SPDX-License-Identifier: BSD-3-Clause
SRCTOP ?= $(abspath ../..)
# Agni init: PID 1 in Ring 3 (the kernel executes /sbin/init). Reads /etc/agni/rc.conf, starts the services it lists, runs a login shell per VT.
PROG=		init
BINDIR=		/sbin


include $(SRCTOP)/share/mk/prog.mk
