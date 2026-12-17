<!-- SPDX-License-Identifier: BSD-3-Clause -->
# VesperOS package repository (template)

Recipes in `packages/<name>/` build **static** Linux programs into `.vpk` packages; `scripts/build-all.sh` produces
`repo/x86_64/`, each with an `index` and a `pool/` of packages. VesperOS's `vpkg` installs from it.

## Create the GitHub repository
1. Make an empty repo on github.com (e.g. `vesper-packages`), or: `gh repo create vesper-packages --public --source=. --push` from this folder.
2. `git init && git add . && git commit -m "package repo" && git branch -M main && git remote add origin <url> && git push -u origin main`
3. The workflow `.github/workflows/build.yml` builds on every push and publishes `repo/` to the `gh-pages` branch. Enable
   *Settings -> Pages -> Deploy from branch -> gh-pages*. Your repo is then at `https://<user>.github.io/vesper-packages/x86_64/`.

## Use it from VesperOS
* **Today (no TLS yet):** GitHub Pages is HTTPS-only, which VesperOS cannot speak yet. Build locally (`scripts/build-all.sh`), serve on
  your LAN (`scripts/serve.sh`), then on VesperOS: `vpkg repo http://<pc-ip>:8000/x86_64`, `vpkg update`, `vpkg install hello`.
  Package integrity does not depend on the transport: the index carries every package's SHA-256 and vpkg checks it before unpacking.
* **Later:** when TLS lands, point `vpkg repo` at the Pages URL.

## Adding a package
Copy `packages/hello`, edit `package.conf` (`name`, `version`, `desc`, `depend=other1,other2`) and `build.sh`, which must leave a
**statically linked** tree under `$DESTDIR` (paths rooted at `/`: `usr/bin/...`). Test with `scripts/build-all.sh`. Dynamically linked
programs (most distro binaries, including a stock btop) will not work: rebuild them static against musl.
