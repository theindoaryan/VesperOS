// SPDX-License-Identifier: BSD-3-Clause
#ifndef VESPEROS_PAGER_H
#define VESPEROS_PAGER_H
#include "../include/types.h"
// A full-screen text pager (the `less` of VesperOS): scroll with the arrow keys, page keys, search with /, leave with q, :q or Esc.
// The text is already wrapped to the screen width: lines end with '\n', a line that starts with '\x01' is a heading. See pager(1).

typedef struct {
    int  cols, rows;
    void (*put)(const char *s, int style);   // style 0 normal, 1 heading, 2 status bar (reverse video); never clears or scrolls by itself
    void (*clear)(void);                     // blank the whole screen, cursor to the top left
    int  (*key)(void);                       // waits for one character
    int  (*key_nb)(void);                    // one character if there is one waiting, else 0
} pager_env_t;

enum { PK_UP = 0x101, PK_DOWN, PK_LEFT, PK_RIGHT, PK_PGUP, PK_PGDN, PK_HOME, PK_END, PK_DEL };

// returns 0 when the user left; the screen is left cleared of the pager so the shell prompt can follow
int  pager_run(const pager_env_t *env, const char *title, const char *text);
// the key reader on its own, for tests: turns ESC [ A and friends into PK_* codes
int  pager_getkey(const pager_env_t *env);
#endif
