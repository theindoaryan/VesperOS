<!-- SPDX-License-Identifier: BSD-3-Clause -->
# vpkg v2: .vpk packages for static Linux programs

Status: **implemented and tested**: package format, build tools, repository index, installer, database, rollback, TCP+HTTP download.
**Not implemented:** TLS (https://), signed indexes, gzip, and *running* the installed programs (the kernel has no user mode yet:
`docs/USERLAND.md`). Installing a package today stores and verifies its files; it does not make them executable by the CPU.

## Your questions, answered

**"Must work on the libc we have (AthenaLibc)":** a *static* binary contains its own C library, so it never uses the target's libc at all;
it only needs the kernel's system-call interface. That makes the kernel's syscall layer the thing that matters, not AthenaLibc. A package
declares which it is in `.PKGINFO`: `abi=linux-static` (built with musl, uses Linux syscalls) or `abi=athena` (built against AthenaLibc's
future user-space build). `vpkg` accepts both; whichever the kernel can run first will run first.

**"If it isn't possible, install like a normal distro":** that is exactly what happens. A `.vpk` is unpacked into the real filesystem
(`/usr/bin/foo`, `/etc/foo.conf`), and the file list, modes and SHA-256s are recorded in `/var/lib/vpkg/db/<name>` so `vpkg remove`
and `vpkg verify` work like `apk del` / `dpkg -V`.

## The format

A `.vpk` is a **ustar tar archive** (readable with `tar -tvf`), laid out like an Alpine `.apk`:

    .PKGINFO   pkgname= pkgver= arch=x86_64 abi=(linux-static|athena) depend=a,b desc= size=
    .FILES     one line per payload entry:   F <sha256> <mode-octal> <size> <path> | L <target> <path> | D <path>
    payload    directories, files and symlinks, paths relative to /  (usr/bin/btop ...)

Rules enforced by the installer: `.PKGINFO` then `.FILES` first; every payload entry must be listed in `.FILES` and every listed file must
be present; no absolute paths, `..`, spaces or paths over 240 bytes; no device nodes/FIFOs/pax headers; arch must match the kernel; an
existing file is never overwritten (conflict = refusal); each file's SHA-256 must match `.FILES`. Limits for now: about 250 entries
(`.FILES` must fit 32 KiB) and no compression (a gzip decoder comes with the PMM-backed heap).

## Safety properties (all covered by `make test-vpk`)

* If the repo index gives the package's SHA-256, the **whole file is hashed before a single header is read**; a mismatch changes nothing.
* Any failure midway (truncated archive, bad checksum, conflict, full disk) **leaves the volume exactly as it was**: nothing is committed
  until the end and the uncommitted work is thrown away (MFS makes this free).
* `vpkg` takes an MFS snapshot (`vpkg-auto-<n>`, newest 6 kept) before every install/remove: **`vpkg rollback`** undoes a whole operation.
* Upgrades replace the old version's files (including removing ones the new version dropped); `remove` refuses while another package depends on it.

## Repository

    <repo>/index              vpkg-index 1 | generated <epoch> | P name ver arch abi size sha256 file | R name deps... | D name description
    <repo>/pool/<name>-<ver>-<arch>.vpk

`tools/vpkg-repo.py` writes the index. The index carries every package's SHA-256, so integrity does not depend on the transport.
It is **not signed yet**: whoever controls the index controls what you install, so use a repository you control or a network you trust
until Ed25519 signatures land (the one deliberate gap in the security model).

## Using it

    vpkg repo http://192.168.1.10:8000/x86_64       set the repository (the directory containing `index`)
    vpkg update                                      fetch the index
    vpkg search [text]   vpkg info <name>   vpkg list
    vpkg install <name>                              resolve dependencies, download, verify SHA-256, unpack, record
    vpkg install /root/foo.vpk                       install a local file
    vpkg remove <name>   vpkg verify [name]   vpkg rollback

There are no bundled packages: the demo programs that used to be built into the kernel were removed, and `vpkg` handles `.vpk` archives only.

## Getting packages onto GitHub

`repo-template/` is a complete project: recipes (`packages/<name>/{package.conf,build.sh}`), `scripts/build-all.sh` (builds x86_64
static `.vpk`s and the indexes), a GitHub Actions workflow that does it on every push and publishes `repo/` to GitHub Pages, and
`scripts/serve.sh` to serve the repo on your LAN. **GitHub Pages is HTTPS-only and VesperOS has no TLS**, so for now build locally and serve
over plain HTTP on your network; packages stay protected by the SHA-256 in the index. Direct GitHub access needs a TLS client (next big
networking task). See `repo-template/README.md` for the exact steps.

## What "static" means for what you can package

Programs must be **statically linked** (musl: `musl-gcc -static`, or Go, Rust with the musl target). Most distro binaries are dynamically linked
against glibc and need a dynamic loader plus shared libraries, which VesperOS will not have; a stock btop would have to be rebuilt static
(C++, needs threads and `/proc`, so it comes late: after user mode, a libc with threads, and a minimal procfs).
