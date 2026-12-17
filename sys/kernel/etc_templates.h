// SPDX-License-Identifier: BSD-3-Clause
// text of the small configuration files every volume starts with (the skeleton writes them if they are missing, an existing file is never touched)
#ifndef VESPEROS_ETC_TEMPLATES_H
#define VESPEROS_ETC_TEMPLATES_H

static const char etc_modules_conf[] =
    "# /etc/agni/modules.conf: kernel modules Agni brings up at boot. See modules.conf(5).\n"
    "#\n"
    "# Built-in drivers (compiled into vesperkrnl) that can be switched: xhci, uhci. Anything else named here is loaded from\n"
    "# /lib/modules/aether/<name>.ko, the way FreeBSD loads kernel modules. Try it by hand first: kldload hello, kldstat, kldunload hello.\n"
    "[Modules]\n"
    "xhci=true        # USB 3 host controller (keyboards on real hardware)\n"
    "uhci=true        # USB 1.1 host controller (QEMU -usb)\n"
    "# hello=true     example module: /lib/modules/aether/hello.ko\n";

static const char etc_services_conf[] =
    "# /etc/agni/services.conf: how Agni treats each service. See services.conf(5).\n"
    "# The services themselves are described in /services/*.service; this file only holds policy.\n"
    "#\n"
    "# [hespernetd]\n"
    "# Restart=on-failure\n"
    "# StartTimeout=10\n";

static const char etc_fstab[] =
    "# /etc/fstab: filesystems to mount besides the root volume, which the kernel mounts itself. See fstab(5).\n"
    "# <volume>   <mount point>   <type>   <options>   <dump> <pass>\n"
    "#  data       /home           mfs      rw          0      0\n";

static const char etc_ttys[] =
    "# /etc/ttys: the terminals init runs a login on, one per line: <name> on|off. See ttys(5).\n"
    "# Switch between them with Alt+F1 .. Alt+F4 (PS/2 and USB keyboards).\n"
    "tty1\ton\ntty2\ton\ntty3\ton\ntty4\ton\n";

static const char svc_hespernetd[] =
    "# /services/hespernetd.service: the network manager. See agni.service(5).\n"
    "[Service]\n"
    "Name=hespernetd\n"
    "Description=VesperOS Network Manager\n"
    "\n"
    "[Start]\n"
    "ExecStart=/usr/sbin/hespernetd\n"
    "\n"
    "[Install]\n"
    "DefaultEnabled=true\n";

#endif
