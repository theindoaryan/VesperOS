# SPDX-License-Identifier: BSD-3-Clause
SRCTOP ?= $(abspath ../..)
include $(SRCTOP)/share/mk/config.mk
# The manual pages are plain text and live in docs/man/<name>.<section>.txt; that one copy is also built into the kernel
# (sys/tools/genman.py). install puts them in $(MANDIR)/man<section>/<name>.<section>, where `man` looks.
DOCMAN=		$(SRCTOP)/docs/man

all:

install:
	for s in 1 5 7 8; do $(INSTALL) -d $(DESTDIR)$(MANDIR)/man$$s; done
	for f in $(DOCMAN)/*.txt; do b=$$(basename $$f .txt); s=$${b##*.}; \
	    $(INSTALL) -m 444 $$f $(DESTDIR)$(MANDIR)/man$$s/$$b; done

clean:

.PHONY: all install clean
