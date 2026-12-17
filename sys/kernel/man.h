// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_MAN_H
#define VESPEROS_MAN_H
#include "../include/types.h"
#include "pager.h"

// manual pages, built into the kernel image (docs/man/*.txt -> kernel/manpages_data.c by tools/genman.py).
// a page is plain text: the first line is "name(section) - one line summary", then the body. A line in capitals at the left margin
// is a section heading. Pages are written for 76 columns and wrapped again for narrower screens.

typedef struct { const char *name; char section; const char *summary; const char *text; } man_page_t;
extern const man_page_t man_pages[];
extern const int man_page_count;

typedef struct {
    int  cols, rows;                                 // the screen
    void (*put)(const char *s, bool heading);        // prints text (heading = highlighted)
    int  (*key)(void);                               // blocks for a key, for the "-- more --" fallback
    const pager_env_t *pager;                        // when set, pages are shown in the full-screen pager (arrows, search, q or :q)
    // reads /usr/share/man/man<section>/<name>.<section> into buf (NUL terminated); returns its length, or < 0 if there is no such file
    int  (*read_page)(char section, const char *name, char *buf, int cap);
} man_env_t;

const man_page_t *man_find(const char *name, char section);          // section 0 = the first match in 1,8,5,7,3 order
int  man_search(const char *word, int *out, int max);                // pages whose name or summary contain `word`
int  man_main(const man_env_t *env, int argc, char **argv);          // the `man` command: 0 ok, 1 not found
int  man_wrap(const char *text, int cols, int line_from, char *out, int outmax);   // test helper: formats one screen line, returns the next line start

#endif
