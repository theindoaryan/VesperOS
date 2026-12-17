<!-- SPDX-License-Identifier: BSD-3-Clause -->
# Hosting VesperOS packages

What `vpkg` can do today decides what hosting works: it speaks **plain HTTP only** (no TLS), it checks every package's SHA-256 against
the repository `index`, and the index itself is **not signed**. So the thing to host is a directory of static files:

    <repo>/x86_64/index
    <repo>/x86_64/pool/<name>-<version>-x86_64.vpk

`sys/repo-template` builds exactly that (`scripts/build-all.sh`). Ways to host it, from what works now to what needs more OS work:

1. **Your own LAN, today.** `scripts/serve.sh` (a one-line static server), then on VesperOS `vpkg repo http://<pc-ip>:8000/x86_64`,
   `vpkg update`, `vpkg install <name>`. Good for development; zero setup.
2. **A small server you control, today.** Any cheap VPS or a home box with nginx or Caddy serving the folder over **plain HTTP** on its
   own hostname. Sync it from your build machine with `rsync`. This is the realistic way to give other people packages before TLS exists.
   Since nothing signs the index, only point VesperOS at a server you run yourself.
3. **GitHub Pages / Releases, later.** The template already has a workflow that publishes `repo/` to Pages, but Pages is HTTPS-only and
   VesperOS cannot speak TLS yet. Until it can, use option 2 as a mirror: a cron job on your server that pulls the Pages branch and
   serves it over HTTP.
4. **What makes public hosting safe.** Two pieces of work, in this order: an Ed25519-signed index (so a mirror or a man in the middle
   cannot swap packages), then a TLS client in the network stack. After those, any static host works and GitHub Pages can be used directly.

Package space for Linux programs: a `.vpk` says `abi=linux-static` (musl, static) today. Dynamic musl, glibc and FreeBSD binaries need the
loader and libc to be installed as packages first; `/lib`, `/lib64`, `/usr/local` and `/opt` are where they go.
