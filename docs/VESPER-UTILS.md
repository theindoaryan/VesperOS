<!-- SPDX-License-Identifier: BSD-3-Clause -->
# vesper-utils

**vesper-utils** is the name of the VesperOS userland: everything outside the kernel that runs in ring 3, built from `bin/`, `sbin/`,
`usr.bin/`, `usr.sbin/`, `lib/` (the libc) and `share/`, plus the defaults in `etc/`.

* `gmake buildworld installworld distribution` builds and installs it into `obj/dest`.
* `gmake vesper-utils` packs it as `obj/vesper-utils-1.tar` (the same archive the boot loader hands the kernel as the module named `base`).
* The installer unpacks it onto the new volume; `/etc/vesper-utils-release` says which version is installed.
* Programs: `init` (Agni), `twsh`, `ls cat cp mv rm mkdir touch uname echo rmdir pwd clear`, `id whoami`, `shutdown halt reboot poweroff`,
  `man pager se vespfetch`, and `vcurl` (also `/bin/curl`).

It did not carry this name before this release: the earlier tree only had the directories.
