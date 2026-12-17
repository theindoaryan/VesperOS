#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# Build recipe. Called as:  build.sh <arch: x86_64|i686> <DESTDIR>
# Must leave the finished tree (paths as they should appear on VesperOS, rooted at /) under $DESTDIR, built STATICALLY.
set -e
ARCH="$1"; DESTDIR="$2"
mkdir -p "$DESTDIR/usr/bin"
cat > /tmp/hello-$$.c <<'C'
#include <stdio.h>
int main(void) { puts("Hello from a VesperOS package!"); return 0; }
C
case "$ARCH" in
  x86_64) CC="${MUSL_CC:-musl-gcc}"; command -v "$CC" >/dev/null 2>&1 || CC=gcc; FLAGS="-static -Os -s" ;;
  i686)   CC="${MUSL_CC32:-gcc}"; FLAGS="-m32 -static -Os -s" ;;
esac
$CC $FLAGS -o "$DESTDIR/usr/bin/hello" /tmp/hello-$$.c
rm -f /tmp/hello-$$.c
