#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# builds the UEFI boot loader: build/vb/BOOTX64.EFI (PE32+, EFI application; the installer copies it to /EFI/BOOT/BOOTX64.EFI)
#   GNU:   gcc -mabi=ms (ELF objects) + GNU ld -m i386pep
#   LLVM:  clang --target=x86_64-unknown-windows (COFF objects, the Windows x64 ABI is the UEFI ABI) + lld-link
# which one is used follows CC (auto-detected, see boot/toolchain.sh); override with  CC=clang  or  CC=gcc
set -e
. "$(dirname "$0")/../toolchain.sh"
OUT=${1:-build/vb}
mkdir -p "$OUT/efi"
SRC="boot/uefi/uefi.c boot/common/vb_conf.c boot/common/vb_fat.c boot/common/vb_elf.c boot/common/vb_mb2.c boot/common/vb_ui.c boot/common/vb_iso.c boot/common/vb_lib.c kernel/rcconf.c kernel/string.c"
OBJS="$OUT/efi/uefi.o $OUT/efi/tramp.o"
for f in $SRC; do case "$f" in boot/uefi/uefi.c) ;; *) OBJS="$OBJS $OUT/efi/$(basename $f .c).o" ;; esac; done

if [ "$IS_CLANG" = 1 ]; then
  # ---- LLVM: no GNU binutils, no gcc, no -mabi=ms
  T="--target=x86_64-unknown-windows"
  CF="$T -std=gnu11 -ffreestanding -fno-builtin -fno-stack-protector -mno-red-zone -mgeneral-regs-only -mno-stack-arg-probe -fshort-wchar -fno-ident -nostdlib -Os -Wall -Wextra"
  for f in $SRC; do $CC $CF -c $f -o $OUT/efi/$(basename $f .c).o; done
  $CC $T -c boot/uefi/tramp.S -o $OUT/efi/tramp.o
  LINKARGS="/subsystem:efi_application /entry:efi_main /base:0x100000 /align:4096 /filealign:512 /nodefaultlib /highentropyva:no /out:$OUT/BOOTX64.EFI"
  if   command -v lld-link >/dev/null 2>&1; then lld-link $LINKARGS $OBJS
  elif command -v lld      >/dev/null 2>&1; then lld -flavor link $LINKARGS $OBJS
  elif command -v ld.lld   >/dev/null 2>&1; then
    ld.lld -m i386pep --subsystem efi_application --entry efi_main --image-base 0x100000 --section-alignment 4096 --file-alignment 512 -o $OUT/BOOTX64.EFI $OBJS
  else echo "uefi/build.sh: no lld-link / lld / ld.lld found (FreeBSD: pkg install llvm; Debian: apt install lld)"; exit 1; fi
else
  # ---- GNU: ELF objects built with -mabi=ms, turned into PE32+ by GNU ld's i386pep emulation (LLVM's lld cannot link ELF objects into PE)
  GLD=$LD
  if [ "$LD_IS_LLD" = 1 ]; then
    GLD=
    for c in gld ld.bfd x86_64-pc-linux-gnu-ld; do command -v $c >/dev/null 2>&1 && { GLD=$c; break; }; done
    [ -n "$GLD" ] || { echo "uefi/build.sh: CC=$CC needs GNU ld for the PE link but ld here is LLVM's lld (FreeBSD: pkg install binutils, which gives gld)."; echo "                Or build with LLVM only:  gmake iso CC=clang"; exit 1; }
  fi
  CF="-m64 -mabi=ms -std=gnu11 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector -mno-red-zone -mgeneral-regs-only -fshort-wchar -fno-ident -mcmodel=small -nostdlib -Os -Wall -Wextra"
  for f in $SRC; do $CC $CF -c $f -o $OUT/efi/$(basename $f .c).o; done
  $CC -m64 -c boot/uefi/tramp.S -o $OUT/efi/tramp.o
  $GLD -m i386pep --subsystem 10 --entry efi_main --image-base 0x100000 --section-alignment 4096 --file-alignment 512 -o $OUT/BOOTX64.EFI $OBJS
fi
ls -l $OUT/BOOTX64.EFI
