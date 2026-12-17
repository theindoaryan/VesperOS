// SPDX-License-Identifier: BSD-3-Clause
// /etc/agni/rc.conf as every new volume gets it, also written by `agni conf create`
// the settings are ACTIVE: what the file says is what init really uses, nothing is hidden behind a '#'
// (the old template had every line commented out, so the file looked empty while the defaults ran anyway)
#ifndef VESPEROS_RC_TEMPLATE_H
#define VESPEROS_RC_TEMPLATE_H
#include "string.h"

#define AGNI_RC_PATH "/etc/agni/rc.conf"
#define AGNI_DEFAULT_HOSTNAME "vesperos1"
#define AGNI_RC_MAX 1536

static const char agni_rc_head[] =
    "# /etc/agni/rc.conf: settings for /sbin/init, in the style of FreeBSD's rc.conf\n"
    "#\n"
    "# These are the settings in effect. Edit a value and reboot; 'agni conf' shows what init uses and where each setting comes from.\n"
    "# format:    name=\"value\"      # '#' starts a comment, quotes are optional, no $variables, nothing is executed\n"
    "# booleans:  TRUE or FALSE (YES/NO, ON/OFF and 1/0 work too)\n"
    "# a module, service or feature that 'agni list' shows is switched with  <name>_enable_init  (a '-' in a name is written '_')\n"
    "\n"
    "# ---- identity\n";

static const char agni_rc_tail[] =
    "\n# ---- network\n"
    "hespernetd_enable_init=\"TRUE\"      # network manager: NIC drivers, DHCP, ARP, ICMP, UDP, DNS\n"
    "boot_wait_network=\"TRUE\"           # wait for a DHCP lease before the prompt (up to about 8 seconds)\n"
    "\n# ---- input\n"
    "usb_uhci_enable_init=\"TRUE\"        # UHCI (USB 1.1) host controller, what QEMU -usb has\n"
    "xhci_enable_init=\"TRUE\"            # xHCI (USB 2/3) host controller, USB on real hardware\n"
    "\n# ---- console\n"
    "welcome_art_enable_init=\"TRUE\"     # the banner at login\n"
    "verbose_boot_enable_init=\"TRUE\"    # the [ ok ] lines while init runs\n"
    "\n# the storage drivers (ahci, nvme) load before this file can be read, so they have no setting here\n"
    "# automatic snapshots are configured in /boot/vesperkrnl/MFS.conf\n";

// is `h` a usable host name? letters, digits, '-' and '.', 1..40 characters (DHCP option 12 carries 40 on the wire)
static inline int agni_hostname_ok(const char *h) {
    size_t n = k_strlen(h);
    if (n == 0 || n > 40) return 0;
    for (size_t i = 0; i < n; i++) {
        char c = h[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) return 0;
    }
    return h[0] != '-' && h[0] != '.';
}

// renders the file for `hostname` (NULL or invalid = the default). returns the length
static inline size_t agni_rc_render(char *out, size_t outsz, const char *hostname) {
    if (!hostname || !agni_hostname_ok(hostname)) hostname = AGNI_DEFAULT_HOSTNAME;
    size_t o = 0;
    const char *parts[5] = { agni_rc_head, "hostname=\"", hostname, "\"\n", agni_rc_tail };
    for (int i = 0; i < 5; i++)
        for (const char *p = parts[i]; *p && o + 1 < outsz; p++) out[o++] = *p;
    out[o] = 0;
    return o;
}

#endif
