# SPDX-License-Identifier: BSD-3-Clause
# FILES= a b c  FILESDIR= /etc  FILESMODE= 644   DIRS= root tmp ... (created under DESTDIR with mode DIRMODE)   EXTRAMODES= 1777:tmp
include $(SRCTOP)/share/mk/config.mk
FILESMODE ?= 644
DIRMODE ?= 755

install:
	$(INSTALL) -d $(DESTDIR)$(FILESDIR)
	for f in $(FILES); do $(INSTALL) -d $(DESTDIR)$(FILESDIR)/`dirname $$f`; $(INSTALL) -m $(FILESMODE) $$f $(DESTDIR)$(FILESDIR)/$$f; done
	for d in $(DIRS); do $(INSTALL) -d -m $(DIRMODE) $(DESTDIR)/$$d; done
	for m in $(EXTRAMODES); do chmod `echo $$m | cut -d: -f1` $(DESTDIR)/`echo $$m | cut -d: -f2`; done

clean:

.PHONY: all install clean
