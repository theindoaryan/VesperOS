# SPDX-License-Identifier: BSD-3-Clause
# VesperOS 1 "Aether" (kernel 0.1) build.
#
#   make iso        builds the x86_64 kernel and one bootable ISO with the VesperBoot menu (xorriso). VesperOS 1 is x86_64 only.
#   make x64        just the kernel (vesperkrnl-x86_64)
#   make boot       builds VesperBoot (BIOS stage 1+2, UEFI BOOTX64.EFI) into build/vb
#   make verify     mechanical checks of the built images (header checksum, page tables, mode-switch order ...)
#   make check      reports missing tools       make test-net   host tests for the network stack
#   make test-usbhid / test-xhci   host tests for the usb keyboard/dongle drivers
#
# Toolchain: works with GNU (gcc/ld) and LLVM-only systems such as FreeBSD and Chimera Linux (clang/ld.lld/lld-link).
# Auto-detected (clang first on BSDs); override explicitly with e.g.  gmake CC=clang LD=ld.lld
# This is a GNU Makefile: on FreeBSD/OpenBSD/NetBSD use gmake (the BSDmakefile next to this file forwards plain `make` to it).
# BSDs have no gcc/GNU ld in the base system: prefer clang there (the boot scripts in boot/ use the same rule, boot/toolchain.sh).
UNAME_S := $(shell uname -s)
ifneq ($(filter FreeBSD OpenBSD NetBSD DragonFly,$(UNAME_S)),)
PREFER_CLANG := 1
endif
ifeq ($(origin CC),default)
ifdef PREFER_CLANG
CC := $(shell command -v clang >/dev/null 2>&1 && echo clang || echo gcc)
else
CC := $(shell command -v gcc >/dev/null 2>&1 && echo gcc || echo clang)
endif
endif
ifeq ($(origin LD),default)
LD := $(shell command -v ld >/dev/null 2>&1 && echo ld || echo ld.lld)
endif
# compiler for the host-side tools and tests (mkesp, test-*, userland); HOSTCC=clang or HOSTCC=gcc to force one
ifndef HOSTCC
ifdef PREFER_CLANG
HOSTCC := $(shell command -v clang >/dev/null 2>&1 && echo clang || echo gcc)
else
HOSTCC := $(shell command -v gcc >/dev/null 2>&1 && echo gcc || echo clang)
endif
endif
# the boot scripts read CC and LD from the environment
export CC LD

COMMON_SRC = $(wildcard kernel/*.c) $(wildcard drivers/*.c) $(wildcard net/*.c) $(wildcard bundled/*.c)

# ------------------------------------------------------------------------------------------- x86_64
X64_BIN    = vesperkrnl-x86_64
X64_CFLAGS = -m64 -mcmodel=small -mno-red-zone -mgeneral-regs-only -fno-builtin -std=gnu11 -ffreestanding \
             -fno-pie -fno-pic -fno-stack-protector -fno-stack-check -fno-asynchronous-unwind-tables \
             -nostdlib -nostdinc -Wall -Wextra -O1 -fstack-usage -Iinclude -Ikernel -Idrivers -Inet
X64_LDFLAGS = -m elf_x86_64 -z max-page-size=0x1000 -nostdlib -T arch/x86_64/linker.ld
X64_OBJ    = $(patsubst %.c,build/x86_64/%.o,$(COMMON_SRC) $(wildcard arch/x86_64/*.c)) \
             $(patsubst %.S,build/x86_64/%.o,$(wildcard arch/x86_64/*.S))

ISO    = vesperos1.iso

.PHONY: userland man boot mkesp test-snap test-man test-user test-acct test-twsh test-vb all x64 iso verify verify-x64 clean run run-usb run-virtio run-rtl8139 test-net test-arch test-vga test-storage test-mfs test-vfs test-persist test-tcp test-vpk test-usbhid test-xhci test-rcconf test-boot test-spdx test-se test check

all: x64

x64: $(X64_BIN)

build/x86_64/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(X64_CFLAGS) -c $< -o $@

build/x86_64/%.o: %.S
	@mkdir -p $(@D)
	$(CC) -m64 -c $< -o $@

$(X64_BIN): $(X64_OBJ) arch/x86_64/linker.ld
	$(LD) $(X64_LDFLAGS) -o $@ $(X64_OBJ)

# the manual pages built into the kernel: docs/man/*.txt -> kernel/manpages_data.c
man:
	python3 tools/genman.py

# user programs: userland/*.c -> ELF -> kernel/userprog_*.c (built into the image, installed to /usr/bin by the installer and the live volume)
USERCC = $(HOSTCC) -O2 -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables -fPIE -pie -nostdlib \
         -Wl,--no-dynamic-linker -Wl,-z,norelro -Wl,-z,noseparate-code -Wl,--build-id=none -Wl,-e,_start
userland:
	$(USERCC) -o build/hello userland/hello.c
	python3 tools/bin2c.py build/hello kernel/userprog_hello.c userprog_hello

# VesperBoot, the boot loader the installer puts on the disk: BIOS (MBR) stage 1 + stage 2, and a UEFI application.
# gcc + GNU ld, or clang + lld (lld-link for the UEFI PE image): see boot/toolchain.sh
boot:
	sh boot/bios/build.sh build/vb
	sh boot/uefi/build.sh build/vb

# host tool: FAT32 image builder (uses the installer's FAT writer) for the ISO's boot image
mkesp: build/mkesp
build/mkesp: tools/mkesp.c kernel/diskfmt.c drivers/blk.c kernel/string.c
	@mkdir -p build
	$(HOSTCC) -O1 -Wall -o $@ tools/mkesp.c kernel/diskfmt.c drivers/blk.c kernel/string.c

# the ISO: VesperBoot (BIOS El Torito + UEFI) packed by xorriso
iso: $(X64_BIN) boot mkesp
	sh tools/mkiso.sh $(ISO)

verify-x64: $(X64_BIN)
	python3 tests/verify_boot.py $(X64_BIN) 

verify: $(X64_BIN)
	python3 tests/verify_boot.py $(X64_BIN) 

# QEMU (needs qemu-system-x86_64). User-mode networking: guest gets 10.0.2.15 via DHCP, gateway 10.0.2.2, DNS 10.0.2.3.
# The VesperBoot menu appears: first entry = x86_64. Debug output (port 0xE9) goes to qemu-debug.log.
# The RTL8168 has no QEMU model - test that one on real hardware.
QEMU = qemu-system-x86_64 -cdrom $(ISO) -m 512M -serial stdio -debugcon file:qemu-debug.log
run: iso
	$(QEMU) -netdev user,id=n0 -device e1000,netdev=n0

run-virtio: iso
	$(QEMU) -netdev user,id=n0 -device virtio-net-pci,netdev=n0,disable-modern=on

run-rtl8139: iso
	$(QEMU) -netdev user,id=n0 -device rtl8139,netdev=n0

# UEFI: needs OVMF (Alpine: apk add ovmf; the firmware file is /usr/share/ovmf/OVMF.fd or similar, override with OVMF=...)
OVMF ?= /usr/share/ovmf/OVMF.fd
run-uefi: iso
	qemu-system-x86_64 -bios $(OVMF) -cdrom $(ISO) -m 512M -serial stdio -debugcon file:qemu-debug.log -netdev user,id=n0 -device e1000,netdev=n0

run-usb: iso
	$(QEMU) -usb -device usb-kbd -device usb-mouse

# Reports which build/ISO/test tools are missing on this machine.
check:
	@echo "compiler: $(CC)   linker: $(LD)   host tools: $(HOSTCC)"
	@for t in $(CC) $(LD) $(HOSTCC) xorriso python3 qemu-system-x86_64; do \
	  if command -v $$t >/dev/null 2>&1; then echo "  ok       $$t"; else echo "  MISSING  $$t"; fi; \
	done
	@if $(CC) --version 2>/dev/null | grep -qi clang; then \
	  if command -v lld-link >/dev/null 2>&1 || command -v lld >/dev/null 2>&1 || command -v ld.lld >/dev/null 2>&1; then echo "  ok       lld-link (UEFI PE link with clang)"; else echo "  MISSING  lld-link (needed for BOOTX64.EFI with clang)"; fi; fi
	@echo "xorriso is the only ISO tool (no GRUB, no mtools). VesperBoot itself needs gcc+ld or clang+lld."

# Host-side unit tests for the network stack + hespernetd (simulated LAN, ASan/UBSan, fuzzing)
test-net:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	    -o nettest tests/nettest.c net/netif.c net/netutil.c net/arp.c net/ipv4.c net/icmp.c net/udp.c \
	    net/dhcp.c net/dns.c net/hespernetd.c net/tcpnet.c net/tcp.c kernel/string.c
	./nettest

# Host-side tests for the x86_64 arch code: IDT/TSS bit encodings, trap-frame layout, crash-dump text, mmio_map page tables
test-arch:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o archtest tests/archtest.c arch/x86_64/traps.c arch/x86_64/mmio.c
	./archtest

# Host-side test of the framebuffer text renderer: pixel-identical to the old renderer, never writes outside the console
test-vga:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o vgatest tests/vgatest.c kernel/vga.c kernel/string.c
	./vgatest

# Host tests of the storage stack: block layer, AHCI + NVMe drivers against simulated controllers, FAT32/GPT/MBR writers,
# and the whole installer, whose output disk images are then re-parsed by an independent Python verifier.
test-storage:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o storagetest tests/storagetest.c drivers/blk.c drivers/ahci.c drivers/nvme.c kernel/diskfmt.c kernel/installer.c kernel/mfs_untar.c kernel/mfsfs.c kernel/mfs_skel.c kernel/manpages_data.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/string.c
	./storagetest

# vpkg v2: .vpk packages built by tools/vpkg-build.py, installed by kernel/vpk.c onto a real MFS volume; SHA-256 against NIST vectors
test-vpk:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o vpktest tests/vpktest.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/vpk.c kernel/sha256.c kernel/string.c
	./vpktest

# every source file carries an SPDX license identifier
test-spdx:
	python3 tools/spdxcheck.py

# /etc/agni/rc.conf parser
test-rcconf:
	$(HOSTCC) -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o rcconftest tests/rcconftest.c kernel/rcconf.c kernel/string.c
	./rcconftest

# boot path: stage 1 + /sbin/init + rc.conf on a real MFS volume, hardware stubbed
test-boot:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -Wno-unused-function -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o boottest tests/boottest.c kernel/agni_init.c kernel/init.c kernel/svcdef.c kernel/rcconf.c kernel/services.c kernel/vfs.c kernel/mfsfs.c \
	    kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/diskfmt.c drivers/blk.c net/dhcp.c net/netutil.c kernel/athenalibc.c kernel/string.c
	./boottest

# automatic snapshots: MFS.conf, the 3-day timer, change gap, updates, rotation (kernel/mfs_autosnap.c on a real MFS volume)
test-snap:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o snaptest tests/snaptest.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/mfs_autosnap.c kernel/rcconf.c kernel/string.c
	./snaptest

# VesperBoot's portable parts on a disk the real installer wrote: FAT32 long names, config, ELF loader (real kernel), multiboot2, menu
test-vb: x64 mkesp
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -Wno-unused-function -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o vbtest tests/vbtest.c boot/uefi/tramp.S boot/common/vb_iso.c boot/common/vb_conf.c boot/common/vb_fat.c boot/common/vb_elf.c boot/common/vb_mb2.c boot/common/vb_ui.c \
	    drivers/blk.c kernel/diskfmt.c kernel/installer.c kernel/mfs_untar.c kernel/mfsfs.c kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/multiboot2.c kernel/rcconf.c kernel/athenalibc.c kernel/string.c
	./vbtest
	$(HOSTCC) -O1 -Wall -no-pie -o build/vbshot tests/vbshot.c boot/common/vb_ui.c boot/common/vb_conf.c boot/common/vb_lib.c kernel/rcconf.c kernel/string.c -fno-builtin
	./build/vbshot build/vb.ppm && python3 -c "from PIL import Image; Image.open('build/vb.ppm').save('build/vb-menu.png')" && echo "screenshot: build/vb-menu.png"

# accounts, groups, password hashes, passwd/group/shadow, permissions, aegis policy and command
test-acct:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o acctest tests/acctest.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/string.c
	./acctest

# twsh scripting engine: quoting, expansion, if/while/until/for/case, functions, redirection, errors
test-twsh:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -Wno-missing-field-initializers -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o twshtest tests/twshtest.c kernel/twsh_script.c kernel/string.c
	./twshtest

# user space: physical memory manager, user page tables, the ELF loader (on the real hello program), start-up stack, Linux syscalls
test-user: userland
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o utest tests/utest.c kernel/pmm.c kernel/vm.c kernel/uexec.c kernel/syscall.c kernel/string.c
	./utest

# the manual: every page, lookup, search, wrapping, pager
test-se:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o setest tests/setest.c kernel/seedit.c
	./setest
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o sevoltest tests/sevoltest.c bundled/se.c kernel/seedit.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/vfs.c kernel/string.c
	./sevoltest

test-unixvm:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o unixvmtest tests/unixvmtest.c kernel/pmm.c kernel/vm.c kernel/string.c
	./unixvmtest

test-man:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o mantest tests/mantest.c kernel/man.c kernel/pager.c kernel/manpages_data.c kernel/string.c
	./mantest

# usb hid: report/config descriptor parsing, keyboard decoding, key repeat (no hardware)
test-usbhid:
	$(HOSTCC) -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o usbhidtest tests/usbhidtest.c drivers/usbhid.c
	./usbhidtest

# xHCI driver against a strict simulated controller: handoff, scratchpads, 32/64-byte contexts, composite devices,
# stalls, transfer errors, hot plug, several controllers
test-xhci:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o xhcitest tests/xhcitest.c drivers/xhci.c drivers/usbhid.c kernel/athenalibc.c kernel/string.c
	./xhcitest

# TCP: two stacks over a simulated lossy wire (virtual clock), plus a header cross-check by an independent Python implementation
test-tcp:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o tcptest tests/tcptest.c net/tcp.c net/netutil.c kernel/string.c
	./tcptest httptest vpktest
	python3 tests/tcp_headercheck.py /tmp/tcp-syn.hex
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o httptest tests/httptest.c net/tcp.c net/http.c net/netutil.c kernel/string.c
	./httptest

# Interop with the REAL Linux TCP stack through a TUN device (needs root + /dev/net/tun): TCP, HTTP, and the whole vpkg chain.
test-interop:
	cd repo-template && ./scripts/build-all.sh >/dev/null
	$(HOSTCC) -DHOST_TEST -O1 -Wall -no-pie -o tcp_tun_test tests/tcp_tun_test.c net/tcp.c net/http.c net/netutil.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/vpk.c kernel/sha256.c kernel/string.c
	python3 tests/tcp_interop.py

# Cold-boot persistence: installer -> boot -> work on /usr -> reboot -> still there (real storage_mount.c, vfs.c)
test-persist:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o persisttest tests/persisttest.c drivers/blk.c kernel/diskfmt.c kernel/installer.c kernel/mfs_untar.c kernel/mfsfs.c kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/vfs.c kernel/storage_mount.c kernel/mfs_autosnap.c kernel/mfs_scrub.c kernel/rcconf.c kernel/string.c
	./persisttest

# VFS-over-MFS integration and `agni enable` persistence (init.c)
test-vfs:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o vfstest tests/vfstest.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/mfs_skel.c kernel/users.c kernel/aegis.c kernel/sha256.c kernel/vfs.c kernel/init.c kernel/svcdef.c kernel/rcconf.c kernel/services.c kernel/string.c
	./vfstest

# MFS (the copy-on-write filesystem): model-based fuzzing, power-loss injection at every write, snapshots, corruption.
test-mfs:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o mfstest tests/mfstest.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/string.c
	./mfstest

test: test-net test-arch test-vga test-storage test-mfs test-vfs test-persist test-tcp test-vpk test-usbhid test-xhci test-rcconf test-boot test-snap test-man test-user test-unixvm test-acct test-twsh test-se test-vb test-spdx verify

clean:
	rm -rf build setest sevoltest archtest vgatest storagetest mfstest vfstest persisttest tcptest httptest vpktest $(X64_BIN) vesperos1-x86_64.bin $(ISO) nettest archtest vgatest vesperos2.bin boot.o qemu-debug.log
	rm -f kernel/*.o drivers/*.o net/*.o bundled/*.o
	rm -rf build/iso build/vb build/mkesp

# time zones: offsets and daylight-saving switch instants (kernel/timezones.c)
test-tz:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o tztest tests/tztest.c kernel/timezones.c kernel/string.c
	./tztest

# the full-screen pager used by man (kernel/pager.c)
test-pager:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o pagertest tests/pagertest.c kernel/pager.c kernel/string.c
	./pagertest

# Agni service definitions: parser and dependency ordering (kernel/svcdef.c)
test-svc:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o svcdeftest tests/svcdeftest.c kernel/svcdef.c kernel/string.c
	./svcdeftest

# the 16 GiB RAM limit (kernel/pmm.c)
test-pmm:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o pmmtest tests/pmmtest.c kernel/pmm.c kernel/string.c
	./pmmtest

# the 4 KiB kernel stack goal: lists the functions whose stack frame is too big for it
stackcheck: $(X64_BIN)
	@python3 tools/stackcheck.py || true
.PHONY: stackcheck

# fsck.mfs, the MFS volume checker written in C on the kernel's own MFS code (tools/fsck_mfs.c)
fsck.mfs: tools/fsck_mfs.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/string.c
	$(HOSTCC) -DHOST_TEST -O1 -g -Wall -Wextra -no-pie -o fsck.mfs tools/fsck_mfs.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/string.c
test-fsck: fsck.mfs
	$(HOSTCC) -DHOST_TEST -O1 -g -Wall -Wextra -no-pie -o fsckmfs_mk tests/fsckmfs_test.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/string.c
	./fsckmfs_mk /tmp/fscktest.img
	./fsck.mfs -v -s 0 /tmp/fscktest.img | tee /tmp/fsck1.txt; grep -q "clean" /tmp/fsck1.txt && echo "PASS: a good volume is reported clean"
	python3 -c "d=bytearray(open('/tmp/fscktest.img','rb').read()); i=d.find(b'abcdefghijklmnopqrstuvwxyzabcdefgh'); assert i>0; d[i+10]^=0xFF; open('/tmp/fscktest_bad.img','wb').write(d)"
	! ./fsck.mfs -s 0 /tmp/fscktest_bad.img > /tmp/fsck2.txt; grep -q "DAMAGE" /tmp/fsck2.txt && echo "PASS: a flipped byte in file data is found"
	./fsck.mfs -s 0 /tmp/fscktest_bad.img >/dev/null; [ $$? -eq 2 ] && echo "PASS: exit status 2 for damage"
	head -c 100000 /dev/urandom > /tmp/notmfs.img; ./fsck.mfs -s 0 /tmp/notmfs.img >/dev/null; [ $$? -eq 8 ] && echo "PASS: exit status 8 when it is not an MFS volume"
.PHONY: fsck.mfs test-fsck

# loadable modules: modules/*.c -> build/modules/<name>.ko (relocatable objects the kernel links itself, see kernel/kmod.h)
MODCFLAGS = -c -O1 -ffreestanding -fno-pic -fno-pie -mcmodel=small -mno-red-zone -mgeneral-regs-only -fno-stack-protector -fno-asynchronous-unwind-tables -fcf-protection=none -Wall -Wextra
MODULES = $(patsubst modules/%.c,build/modules/%.ko,$(wildcard modules/*.c))
modules: $(MODULES)
build/modules/%.ko: modules/%.c kernel/kmod.h
	@mkdir -p build/modules
	$(CC) $(MODCFLAGS) -o $@ $<
# copies the modules into a root directory tree: make install-modules DESTDIR=/path
install-modules: modules
	mkdir -p $(DESTDIR)/lib/modules/aether $(DESTDIR)/lib/firmware
	cp $(MODULES) $(DESTDIR)/lib/modules/aether/
# the loader itself, against real objects built by gcc
test-kmod:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o kmodtest tests/kmodtest.c kernel/kmod.c kernel/string.c
	ASAN_OPTIONS=detect_leaks=0 ./kmodtest
.PHONY: modules install-modules test-kmod

# /etc/agni/modules.conf parser (kernel/modconf.c)
test-modconf:
	$(HOSTCC) -DHOST_TEST -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o modconftest tests/modconftest.c kernel/modconf.c kernel/string.c
	./modconftest
.PHONY: test-modconf

# vcurl, run for real against a local HTTP server (usr.bin/vcurl built for the host with -DVCURL_HOST)
test-vcurl:
	$(HOSTCC) -DVCURL_HOST -O1 -g -Wall -o vcurl_host ../usr.bin/vcurl/vcurl.c
	python3 tests/vcurltest.py ./vcurl_host
.PHONY: test-vcurl

# snapshot space management and the integrity scrub (kernel/mfs_autosnap.c, kernel/mfs_scrub.c)
test-scrub:
	$(HOSTCC) -DHOST_TEST -D_GNU_SOURCE -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o scrubtest tests/scrubtest.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/mfs_autosnap.c kernel/mfs_scrub.c kernel/rcconf.c kernel/string.c
	ASAN_OPTIONS=detect_leaks=0 ./scrubtest
.PHONY: test-scrub

# booting from a snapshot (kernel/snapboot.c)
test-snapboot:
	$(HOSTCC) -DHOST_TEST -D_GNU_SOURCE -g -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=undefined -no-pie \
	    -o snapboottest tests/snapboottest.c drivers/blk.c kernel/diskfmt.c kernel/mfsfs.c kernel/snapboot.c kernel/pager.c kernel/mfs_autosnap.c kernel/rcconf.c kernel/string.c
	ASAN_OPTIONS=detect_leaks=0 ./snapboottest
.PHONY: test-snapboot
