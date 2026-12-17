#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# builds the live/installer ISO with VesperBoot and xorriso. No GRUB, no grub-mkrescue, no mtools.
#   tools/mkiso.sh out.iso
# needs (make iso builds them first): vesperkrnl-x86_64, build/vb/{BOOTX64.EFI,vbstage1.bin,vbstage2.bin,cdboot.bin}
#
# the ISO holds two things:
#   BOOT/CDBOOT.BIN  El Torito boot image for BIOS machines: VesperBoot's CD stage 1 + stage 2
#   EFIBOOT.IMG      a FAT32 image: UEFI machines boot /EFI/BOOT/BOOTX64.EFI from it (El Torito EFI image), and VesperBoot reads its
#                    menu (/BOOT/vesperboot.conf), the kernels and the installer's files from the same image on both firmware types
# HYBRID=1 adds -isohybrid-gpt-basdat so the ISO can also be written to a USB stick for UEFI machines (see docs/BOOTLOADER.md)
set -e
OUT=${1:-vesperos1.iso}
K64=${K64:-vesperkrnl-x86_64}; VB=${VB:-build/vb}
W=build/iso
command -v xorriso >/dev/null 2>&1 || { echo "mkiso: xorriso is not installed (Alpine: apk add xorriso; Debian: apt install xorriso)"; exit 1; }
for f in "$K64" "$VB/BOOTX64.EFI" "$VB/vbstage1.bin" "$VB/vbstage2.bin" "$VB/cdboot.bin"; do
  [ -f "$f" ] || { echo "mkiso: missing $f (run: make boot x64)"; exit 1; }
done
[ -x build/mkesp ] || { echo "mkiso: build/mkesp is missing (make mkesp)"; exit 1; }

rm -rf "$W"; mkdir -p "$W/root/BOOT"

# ---- the menu
{
  echo '# VesperBoot configuration of the live ISO (see docs/BOOTLOADER.md). Same syntax as /etc/agni/rc.conf.'
  echo 'timeout="10"'
  echo 'default="1"'
  echo ''
  echo 'entry1_title="VesperOS 1 Aether (kernel 0.1) - x86_64"'
  echo 'entry1_kernel="/BOOT/vesperkrnl-x86_64"'
  echo 'entry1_args=""'
  [ -n "$BASE_TAR" ] && [ -f "$BASE_TAR" ] && echo 'entry1_modules="yes"'    # the base system (base.tar) rides along as a module: the kernel unpacks it and runs /sbin/init
  echo ''; echo 'entry2_title="Install VesperOS 1 Aether (kernel 0.1)"'
  echo 'entry2_kernel="/BOOT/vesperkrnl-x86_64"'; echo 'entry2_args="vesper.install"'; echo 'entry2_modules="yes"'
  echo ''
  echo '# files handed to the installer as multiboot2 modules (entries with entryN_modules="yes"); a file that is not there is skipped'
  echo 'module_1="k64=/BOOT/vesperkrnl-x86_64"'
  echo 'module_2="vbstage1=/BOOT/vbstage1"'
  echo 'module_3="vbstage2=/BOOT/vbstage2"'
  echo 'module_4="bootx64.efi=/BOOT/bootx64.efi"'
  echo 'module_5="base=/BOOT/base.tar"'
} > "$W/vesperboot.conf"

# ---- the FAT image
FILES="/EFI/BOOT/BOOTX64.EFI=$VB/BOOTX64.EFI /BOOT/vesperboot.conf=$W/vesperboot.conf /BOOT/vesperkrnl-x86_64=$K64 /BOOT/vbstage1=$VB/vbstage1.bin /BOOT/vbstage2=$VB/vbstage2.bin /BOOT/bootx64.efi=$VB/BOOTX64.EFI"
[ -n "$BASE_TAR" ] && [ -f "$BASE_TAR" ] && FILES="$FILES /BOOT/base.tar=$BASE_TAR"
# shellcheck disable=SC2086
build/mkesp "$W/root/EFIBOOT.IMG" 40 $FILES

# ---- the BIOS boot image and the tree
cp "$VB/cdboot.bin" "$W/root/BOOT/CDBOOT.BIN"
cat > "$W/root/README.TXT" <<'TXT'
VesperOS 1 Aether (kernel 0.1) live and installer ISO.
Boot loader: VesperBoot (BIOS El Torito: BOOT/CDBOOT.BIN, UEFI: EFIBOOT.IMG).
The menu, the kernels and the installer files are inside EFIBOOT.IMG (a FAT32 image).
TXT

HY=""; [ "${HYBRID:-0}" = 1 ] && HY="-isohybrid-gpt-basdat"
# shellcheck disable=SC2086
xorriso -as mkisofs -iso-level 3 -r -V VESPEROS1 -o "$OUT" \
  -b BOOT/CDBOOT.BIN -no-emul-boot -boot-load-size 4 -boot-info-table -c BOOT/BOOT.CAT \
  -eltorito-alt-boot -e EFIBOOT.IMG -no-emul-boot $HY \
  "$W/root"
ls -l "$OUT"
