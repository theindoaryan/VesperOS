#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# builds the BIOS boot loader: build/vb/vbstage1.bin (512 bytes, goes into the MBR) and build/vb/vbstage2.bin (goes to LBA 1..)
set -e
. "$(dirname "$0")/../toolchain.sh"      # CC / LD: gcc+GNU ld, or clang+ld.lld (auto-detected, override with CC= LD=)
OUT=${1:-build/vb}
mkdir -p "$OUT"
CF="-m32 -march=i686 -std=gnu11 -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector -mgeneral-regs-only -nostdlib -fno-ident -Os -Wall -Wextra"
$CC -m32 -c boot/bios/stage1.S -o $OUT/stage1.o
$LD -m elf_i386 -Ttext=0x7C00 --oformat binary -o $OUT/vbstage1.bin $OUT/stage1.o
$CC -m32 -c boot/bios/stage2.S -o $OUT/stage2s.o
for f in boot/bios/bios.c boot/common/vb_conf.c boot/common/vb_fat.c boot/common/vb_elf.c boot/common/vb_mb2.c boot/common/vb_ui.c boot/common/vb_iso.c boot/common/vb_lib.c kernel/rcconf.c kernel/string.c; do
  $CC $CF -c $f -o $OUT/$(basename $f .c).o
done
$LD -m elf_i386 -T boot/bios/linker.ld -o $OUT/vbstage2.bin $OUT/stage2s.o $OUT/bios.o $OUT/vb_conf.o $OUT/vb_fat.o $OUT/vb_elf.o $OUT/vb_mb2.o $OUT/vb_ui.o $OUT/vb_iso.o $OUT/vb_lib.o $OUT/rcconf.o $OUT/string.o
ls -l $OUT/vbstage1.bin $OUT/vbstage2.bin
[ "$(wc -c < $OUT/vbstage1.bin)" -eq 512 ] || { echo "build.sh: vbstage1.bin is not 512 bytes (MBR boot code must fit 512 bytes)"; exit 1; }
# the CD boot image for El Torito: stage 1 for CDs (one 2048-byte sector) followed by stage 2, both padded to whole CD sectors
$CC -m32 -c boot/bios/cdstage1.S -o $OUT/cdstage1.o
$LD -m elf_i386 -Ttext=0x7C00 --oformat binary -o $OUT/cdstage1.bin $OUT/cdstage1.o
command -v python3 >/dev/null 2>&1 || { echo "build.sh: python3 is needed to pad the CD boot image"; exit 1; }
python3 - "$OUT" <<'PY'
import sys
o = sys.argv[1]
s1 = open(o + "/cdstage1.bin", "rb").read(); s2 = open(o + "/vbstage2.bin", "rb").read()
assert len(s1) == 2048, len(s1)
open(o + "/cdboot.bin", "wb").write(s1 + s2 + b"\0" * (-len(s2) % 2048))
print(o + "/cdboot.bin:", 2048 + len(s2) + (-len(s2) % 2048), "bytes")
PY
