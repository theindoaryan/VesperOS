#!/bin/sh
# checkbase.sh PROGRAM BASE: fail the build if the lowest PT_LOAD of PROGRAM is below BASE (the kernel would refuse it with error -1000).
f=$1; base=$2
command -v readelf >/dev/null 2>&1 || command -v llvm-readelf >/dev/null 2>&1 || exit 0
RE=$(command -v readelf || command -v llvm-readelf)
lo=$($RE -lW "$f" | awk '$1=="LOAD"{print $3}' | sort | head -n 1)
[ -n "$lo" ] || exit 0
if [ $((lo)) -lt $((base)) ]; then
    echo "error: $f is linked at $lo, below the user base $base: the kernel would reject it (error -1000)" >&2
    rm -f "$f"; exit 1
fi
