# SPDX-License-Identifier: BSD-3-Clause
SRCTOP ?= $(abspath ../..)
PROG=		shutdown
BINDIR=		/sbin

# halt, poweroff and reboot are the same program under other names
install: install-names
install-names: all
	$(INSTALL) -d $(DESTDIR)$(BINDIR)
	for n in halt poweroff reboot; do $(INSTALL) -m $(BINMODE) $(PROG) $(DESTDIR)$(BINDIR)/$$n; done

include $(SRCTOP)/share/mk/prog.mk
.PHONY: install-names
