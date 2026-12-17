<!-- SPDX-License-Identifier: BSD-3-Clause -->
# Boot, `/sbin/init` and `/etc/agni/rc.conf`

## What happens at boot

1. The boot loader (VesperBoot, on installed disks and on the live ISO) loads the kernel executable (`vesperkrnl-x86_64` or `vesperkrnl-i686` on the ISO, `/BOOT/vesperkrnl` on an installed disk).
2. **Stage 1, the kernel** (`kernel/agni_init.c`, `agni_boot()`): console, PS/2 input, PCI scan, the storage drivers (AHCI, NVMe),
   mount `/` (the installed data partition, or a RAM volume on a live boot).
3. The kernel runs the init program: `/sbin/init`, or the program given by `init=<path>` on the kernel command line. If that path is
   not a program, it tries `/sbin/init`; if nothing works it starts the emergency shell.
4. **Stage 2, `/sbin/init`** (`agni_init_main()`): reads `/etc/agni/rc.conf` if there is one, applies it, starts USB, the network
   manager and the other services, restores installed packages, shows the banner, runs the installer on the install entry, and
   finally starts the console shell. It never returns.

`/sbin/init` is a program node in the root directory like the programs in `/bin`, so `ls /` shows it. Running it by hand after boot only
prints "already running".

The storage drivers load in stage 1 because `/etc/agni/rc.conf` lives on the volume they mount. That is why they have no setting.

## `/etc/agni/rc.conf`

Optional. You never need it: without the file init starts its defaults and `agni enable <service>` keeps working. Edit it when you
want full control. New volumes start with the settings written out and **active** (hostname, the network daemon `hespernetd`, `boot_wait_network`,
the USB host controllers, the banner and boot messages), so the file shows what really runs; the installer writes the host name you typed.
Earlier releases wrote every line commented out, which made the file look empty while the defaults ran anyway. A volume with such
a file is rewritten automatically at boot (only when the file has no active setting at all, the host name is kept); `agni conf create` does the same by hand.

    # comment
    hostname="vesperos1"
    xhci_enable_init="FALSE"
    hespernetd_enable_init="TRUE"      # trailing comments are fine
    boot_wait_network=NO               # quotes are optional

Syntax: `name="value"`, `name='value'` or `name=value`; several assignments may share a line; `#` starts a comment; inside
double quotes `\"` and `\\` are escapes. There are no `$variables` and nothing is executed: it is a list of settings. A line that is
not a setting is reported at boot with its line number and skipped, the rest still loads. The last assignment of a name wins.
Booleans are `TRUE`/`FALSE`, `YES`/`NO`, `ON`/`OFF` or `1`/`0` in any case.

| setting | default | meaning |
|---|---|---|
| `<name>_enable_init` | the thing's default | start (`TRUE`) or skip (`FALSE`) a module, service or feature. `<name>` is anything `agni list` shows; a `-` in a name is written `_`. `<name>_enable` also works (FreeBSD style) |
| `hostname` | `vesperos1` | shell prompt and DHCP option 12 (40 characters at most on the wire) |
| `boot_wait_network` | `TRUE` | wait up to about 8 s for a DHCP lease before the prompt |

Things you can switch with `<name>_enable_init`: modules `usb_uhci` and `xhci` (both on by default, turn off a USB driver that hangs
on your board), services `hespernetd` (on by default), features `welcome_art` and `verbose_boot` (on by default).
A typo in the name of an `_enable_init` setting is reported as "not a module, service or feature".

### Which setting wins

1. `/etc/agni/rc.conf`
2. `/var/lib/agni/enabled.list` (services turned on with `agni enable <service>`)
3. the built-in default

So `hespernetd_enable_init="FALSE"` keeps the network manager off even though it is on by default. (`agni disable hespernetd` only stops it for this session: a service that is on by default comes back at the next boot unless the file turns it off.) `agni conf` prints every setting
init reads, its value, and where it comes from (the file and line, `/var/lib/agni/enabled.list`, or `default`).

## Kernel command line

`init=<path>` runs another init program. `vesper.install` is set by the ISO's "Install VesperOS" menu entries (see BOOTLOADER.md).

## Files

* `kernel/agni_init.c` stage 1, `/sbin/init`, `agni conf`
* `kernel/init.c` which settings win, the `agni enable` list
* `kernel/rcconf.c` the parser (host tested: `make test-rcconf`)
* `kernel/rc_template.h` the template
* `tests/boottest.c` boots the real init code on a real volume with the hardware stubbed (`make test-boot`)
