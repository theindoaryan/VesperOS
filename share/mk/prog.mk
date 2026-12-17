# SPDX-License-Identifier: BSD-3-Clause
# PROG= name   SRCS= a.c b.c (default $(PROG).c)   BINDIR= /bin   LDADD=
include $(SRCTOP)/share/mk/config.mk
SRCS ?= $(PROG).c
OBJS := $(patsubst %.S,%.o,$(SRCS:.c=.o))

all: $(PROG)

$(PROG): $(OBJS) $(CRT0) $(LIBCA)
	$(CC) $(USERLDFLAGS) -o $@ $(CRT0) $(OBJS) $(LDADD) $(LIBCA)
	@sh $(SRCTOP)/share/mk/checkbase.sh $@ $(USER_BASE)

install: all
	$(INSTALL) -d $(DESTDIR)$(BINDIR)
	$(INSTALL) -m $(BINMODE) $(PROG) $(DESTDIR)$(BINDIR)/$(PROG)

clean:
	$(RM) $(PROG) $(OBJS)

.PHONY: all install clean
