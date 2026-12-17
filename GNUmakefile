# SPDX-License-Identifier: BSD-3-Clause
# VesperOS 1 "Aether" (kernel 0.1) top-level makefile. GNU make only (gmake on FreeBSD), compilers: gcc or clang.
#
#   gmake buildworld buildkernel                 build userland (obj/) and the kernel vesperkrnl (sys/)
#   gmake DESTDIR=/tmp/root installworld installkernel distribution
#   gmake world                                  everything, ending with the bootable ISO
#   gmake CC=clang world                         pick the compiler (gcc or clang; anything else is refused)
#   gmake check                                  report the toolchain and the host tools that are missing
SRCTOP := $(CURDIR)
export SRCTOP
DESTDIR ?= $(SRCTOP)/obj/dest
include $(SRCTOP)/share/mk/config.mk
export CC

export DESTDIR OBJTOP WORLDTMP
KERNCONF ?= GENERIC
WORLD_SUBDIRS ?= bin sbin usr.bin usr.sbin share
# the kernel tree has its own flags: userland's CFLAGS/LDFLAGS from the command line must not leak into it
KMAKE = env -u MAKEFLAGS -u MAKELEVEL -u MFLAGS $(MAKE) -C $(SRCTOP)/sys CC=$(CC)

.DEFAULT_GOAL := buildworld

buildworld:
	@echo "=== buildworld ($(CC), $(CC_FLAVOR); user programs linked at $(USER_BASE)): libc -> $(WORLDTMP)"
	$(MAKE) -C $(SRCTOP)/lib all
	mkdir -p $(WORLDTMP)
	$(MAKE) -C $(SRCTOP)/lib DESTDIR=$(WORLDTMP) install
	@for d in $(WORLD_SUBDIRS); do echo "=== buildworld: $$d"; $(MAKE) -C $(SRCTOP)/$$d all || exit 1; done

buildkernel:
	@echo "=== buildkernel: sys/ ($(KERNCONF))"
	mkdir -p $(SRCTOP)/sys/build
	$(KMAKE) x64

installworld: buildworld
	@echo "=== installworld -> $(DESTDIR)"
	mkdir -p $(DESTDIR)
	$(MAKE) -C $(SRCTOP)/lib install
	@for d in $(WORLD_SUBDIRS); do $(MAKE) -C $(SRCTOP)/$$d install || exit 1; done

distribution:
	mkdir -p $(DESTDIR)
	$(MAKE) -C $(SRCTOP)/etc install

installkernel: buildkernel
	mkdir -p $(DESTDIR)/boot
	cp $(SRCTOP)/sys/vesperkrnl-x86_64 $(DESTDIR)/boot/vesperkrnl-x86_64
	$(MAKE) -C $(SRCTOP)/sys install-modules DESTDIR=$(DESTDIR)

# the runtime system: everything except the development sysroot (headers, libc.a, crt0.o)
base.tar: installworld distribution
	cd $(DESTDIR) && tar --format=ustar --numeric-owner --owner=0 --group=0 --exclude=./usr/include --exclude=./usr/lib -cf $(OBJTOP)/base.tar .
	@ls -l $(OBJTOP)/base.tar

# the userland has a name: vesper-utils (see docs/VESPER-UTILS.md). Same archive as base.tar.
vesper-utils: base.tar
	cp $(OBJTOP)/base.tar $(OBJTOP)/vesper-utils-1.tar
	@ls -l $(OBJTOP)/vesper-utils-1.tar

iso: buildkernel base.tar
	BASE_TAR=$(OBJTOP)/base.tar $(KMAKE) iso
	@ls -l $(SRCTOP)/sys/vesperos1.iso

world: buildworld buildkernel installworld installkernel distribution base.tar iso

check:
	@echo "make: $(MAKE_VERSION)   CC: $(CC) ($(CC_FLAVOR))   user base: $(USER_BASE) ($(USER_BASE_FLAG))"
	@$(KMAKE) check

clean:
	$(MAKE) -C $(SRCTOP)/lib clean
	@for d in $(WORLD_SUBDIRS); do $(MAKE) -C $(SRCTOP)/$$d clean; done
	rm -rf $(OBJTOP)

.PHONY: vesper-utils buildworld buildkernel installworld installkernel distribution base.tar iso world check clean
