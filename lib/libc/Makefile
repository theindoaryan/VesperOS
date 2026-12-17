# SPDX-License-Identifier: BSD-3-Clause
SRCTOP ?= $(abspath ../..)
# AthenaLibc for Ring 3: libc.a and crt0.o. Everything else links against these (and nothing from the host).
LIB=		c
SRCS=		src/syscall.S src/sys.c src/string.c src/stdlib.c src/stdio.c
CRTS=		crt0.o
INCS=		stddef.h stdint.h stdarg.h stdbool.h limits.h errno.h string.h ctype.h stdlib.h stdio.h fcntl.h unistd.h \
		termios.h dirent.h signal.h time.h agni.h \
		sys/socket.h sys/types.h sys/stat.h sys/wait.h sys/ioctl.h sys/utsname.h sys/mman.h sys/sysinfo.h
INCSRCDIR=	include
CFLAGS=		$(USERCFLAGS) -Iinclude

crt0.o: src/crt0.S
	$(CC) $(CFLAGS) -c src/crt0.S -o crt0.o


include $(SRCTOP)/share/mk/lib.mk
