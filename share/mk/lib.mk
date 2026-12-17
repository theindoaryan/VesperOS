# SPDX-License-Identifier: BSD-3-Clause
# LIB= c -> libc.a   SRCS=   INCS= headers installed in INCSDIR   CRTS= objects installed beside the library
include $(SRCTOP)/share/mk/config.mk
SRCS ?= $(LIB).c
OBJS := $(patsubst %.S,%.o,$(SRCS:.c=.o))
INCSDIR ?= $(INCDIR)
INCSRCDIR ?= .

all: lib$(LIB).a $(CRTS)

lib$(LIB).a: $(OBJS)
	$(RM) $@
	$(AR) rcs $@ $(OBJS)

install: all
	$(INSTALL) -d $(DESTDIR)$(LIBDIR)
	$(INSTALL) -m $(NOBINMODE) lib$(LIB).a $(DESTDIR)$(LIBDIR)/lib$(LIB).a
	for c in $(CRTS); do $(INSTALL) -m $(NOBINMODE) $$c $(DESTDIR)$(LIBDIR)/$$c; done
	$(INSTALL) -d $(DESTDIR)$(INCSDIR)
	for h in $(INCS); do $(INSTALL) -d $(DESTDIR)$(INCSDIR)/`dirname $$h`; $(INSTALL) -m $(NOBINMODE) $(INCSRCDIR)/$$h $(DESTDIR)$(INCSDIR)/$$h; done

clean:
	$(RM) lib$(LIB).a $(OBJS) $(CRTS)

.PHONY: all install clean
