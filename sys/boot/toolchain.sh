# SPDX-License-Identifier: BSD-3-Clause
# sourced by boot/bios/build.sh and boot/uefi/build.sh:   . "$(dirname "$0")/../toolchain.sh"
# Picks the compiler and linker (GNU or LLVM) unless the caller set CC / LD, and says which family they are.
#   sets: CC  LD  IS_CLANG (1/0)  LD_IS_LLD (1/0)
# BSD systems (FreeBSD ...) have no gcc/GNU ld in the base system, so clang and ld.lld are preferred there.
have() { command -v "$1" >/dev/null 2>&1; }
if [ -z "${CC:-}" ]; then
  case "$(uname -s)" in
    FreeBSD|OpenBSD|NetBSD|DragonFly) if have clang; then CC=clang; elif have gcc; then CC=gcc; else CC=cc; fi ;;
    *)                                if have gcc; then CC=gcc; elif have clang; then CC=clang; else CC=cc; fi ;;
  esac
fi
if [ -z "${LD:-}" ]; then
  if have ld; then LD=ld; elif have ld.lld; then LD=ld.lld; else LD=ld; fi
fi
IS_CLANG=0; LD_IS_LLD=0
if "$CC" --version 2>/dev/null | grep -qi clang; then IS_CLANG=1; fi
if "$LD" --version 2>/dev/null | grep -qi 'lld\|llvm'; then LD_IS_LLD=1; fi
true   # a sourced file's last status must be 0: the build scripts run with set -e
