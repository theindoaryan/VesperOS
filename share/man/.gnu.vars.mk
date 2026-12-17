# SPDX-License-Identifier: BSD-3-Clause
# manual pages: man1 man5 man7 man8 -> ${MANDIR}/manN
SECTIONS=	1 5 7 8


all:

install:
	for s in ${SECTIONS}; do ${INSTALL} -d ${DESTDIR}${MANDIR}/man$$s; for f in man$$s/*; do ${INSTALL} -m 444 $$f ${DESTDIR}${MANDIR}/man$$s/; done; done

clean:

.PHONY: all install clean
