# SPDX-License-Identifier: BSD-3-Clause
# VesperOS share/mk/config.mk: toolchain detection and variables every GNU makefile in the tree shares.
# Supported: GNU make + (gcc or clang) on Linux and FreeBSD (gmake on FreeBSD). No other make, no other compiler.
ifeq ($(origin MAKE_VERSION),undefined)
$(error VesperOS needs GNU make (on FreeBSD: pkg install gmake, then run gmake))
endif

UNAME_S := $(shell uname -s)
ifneq ($(filter FreeBSD,$(UNAME_S)),)
PREFER_CLANG := 1
endif

# CC: gcc on Linux, clang on FreeBSD, whichever exists otherwise. CC=gcc / CC=clang on the command line overrides.
ifeq ($(origin CC),default)
ifdef PREFER_CLANG
CC := $(shell command -v clang >/dev/null 2>&1 && echo clang || echo gcc)
else
CC := $(shell command -v gcc >/dev/null 2>&1 && echo gcc || echo clang)
endif
endif
# refuse anything that is not gcc or clang (tcc, pcc, icc ... are not supported)
CC_VERSION_TEXT := $(shell $(CC) --version 2>&1 | head -n 5)
ifneq ($(findstring clang,$(CC_VERSION_TEXT)),)
CC_FLAVOR := clang
else ifneq ($(findstring gcc,$(CC_VERSION_TEXT))$(findstring GCC,$(CC_VERSION_TEXT)),)
CC_FLAVOR := gcc
else
$(error CC=$(CC) is neither gcc nor clang: VesperOS supports only gcc and clang)
endif
HOSTCC ?= $(CC)
AR     ?= ar
INSTALL ?= install
RM     := rm -f

# Linker flavour: GNU ld/gold and LLVM's ld.lld spell the image-base option differently. The user programs MUST be linked at
# USER_BASE: the kernel refuses an ET_EXEC below its user base ("error -1000", UE_RANGE) and a toolchain default is not it
# (GNU ld links at 0x400000, ld.lld at 0x200000, which is the "/sbin/init failed to load (error -1000)" boot failure).
USER_BASE ?= 0x400000
LD_VERSION_TEXT := $(shell $(CC) -Wl,--version -x c /dev/null -o /dev/null 2>&1 | head -n 3)
ifneq ($(findstring LLD,$(LD_VERSION_TEXT)),)
USER_BASE_FLAG := -Wl,--image-base=$(USER_BASE)
else
USER_BASE_FLAG := -Wl,-Ttext-segment=$(USER_BASE)
endif

SRCTOP  ?= $(abspath .)
DESTDIR ?=
OBJTOP  ?= $(SRCTOP)/obj
WORLDTMP ?= $(OBJTOP)/world

BINDIR   ?= /bin
SBINDIR  ?= /sbin
LIBDIR   ?= /usr/lib
INCDIR   ?= /usr/include
ETCDIR   ?= /etc
MANDIR   ?= /usr/share/man
BINMODE  ?= 555
NOBINMODE ?= 444

# Ring 3 is built against the world sysroot: our own headers, our own libc, no host library anywhere.
USERCFLAGS ?= -O2 -pipe -m64 -std=gnu11 -ffreestanding -fno-builtin -fno-stack-protector -fno-pie -fno-asynchronous-unwind-tables \
              -Wall -Wextra -nostdinc -I$(WORLDTMP)/usr/include
USERLDFLAGS ?= -m64 -static -nostdlib -no-pie -Wl,-z,max-page-size=0x1000 $(USER_BASE_FLAG)
CFLAGS ?= $(USERCFLAGS)
CRT0   ?= $(WORLDTMP)/usr/lib/crt0.o
LIBCA  ?= $(WORLDTMP)/usr/lib/libc.a

.DEFAULT_GOAL := all
all:

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@
%.o: %.S
	$(CC) $(CFLAGS) -c $< -o $@
