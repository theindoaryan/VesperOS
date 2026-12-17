# SPDX-License-Identifier: BSD-3-Clause
# SUBDIR= a b c : every target is passed down, in order.
include $(SRCTOP)/share/mk/config.mk
all install clean:
	@for d in $(SUBDIR); do echo "===> $$d ($@)"; $(MAKE) -C $$d $@ || exit 1; done

.PHONY: all install clean
