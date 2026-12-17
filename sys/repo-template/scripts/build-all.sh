#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
# Builds every recipe in packages/ for x86_64 and writes repo/<arch>/{index,pool/*.vpk}.
# Requires: python3, a C toolchain able to link static binaries (musl-gcc recommended; gcc -static works for testing).
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="${VPKG_TOOLS:-$HERE/tools}"
OUT="$HERE/repo"
rm -rf "$OUT"
for ARCH in x86_64; do
  mkdir -p "$OUT/$ARCH/pool"
  for R in "$HERE"/packages/*/; do
    [ -f "$R/package.conf" ] || continue
    # read package.conf as plain key=value data (never executed as shell)
    conf() { sed -n "s/^$1=//p" "$R/package.conf" | head -n 1; }
    name="$(conf name)"; version="$(conf version)"; desc="$(conf desc)"; depend="$(conf depend)"
    STAGE="$(mktemp -d)"
    if "$R/build.sh" "$ARCH" "$STAGE" >/dev/null 2>"$STAGE.log"; then
      python3 "$TOOLS/vpkg-build.py" "$STAGE" --name "$name" --version "$version" --arch "$ARCH" --depend "$depend" --desc "$desc" -o "$OUT/$ARCH/pool/$name-$version-$ARCH.vpk"
    else
      echo "skipped $name for $ARCH (build failed: see $STAGE.log)"; sed 's/^/    /' "$STAGE.log" | head -5
    fi
    rm -rf "$STAGE"
  done
  python3 "$TOOLS/vpkg-repo.py" "$OUT/$ARCH/pool" -o "$OUT/$ARCH/index"
done
echo; echo "Repository ready in $OUT. Serve it on your LAN with: scripts/serve.sh"
