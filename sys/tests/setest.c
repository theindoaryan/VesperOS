// SPDX-License-Identifier: BSD-3-Clause
// se's buffer and commands (kernel/seedit.c)
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../kernel/seedit.h"

static int fails, total;
#define CHECK(c) do { total++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static char store[256];
static se_text_t T;
static void load(const char *s) { se_text_init(&T, store, sizeof store); CHECK(se_text_load(&T, s, (int)strlen(s)) == 0); }
static int is(const char *s) { return !strcmp(T.buf, s); }

int main(void) {
    printf("[loading]\n");
    load("a\nb\nc\n"); CHECK(se_lines(&T) == 3 && !T.dirty);
    load("no newline at the end"); CHECK(is("no newline at the end\n") && se_lines(&T) == 1);   // always ends with a newline
    load("dos\r\nlines\r\n"); CHECK(is("dos\nlines\n"));
    load(""); CHECK(se_lines(&T) == 0 && T.len == 0);
    se_text_init(&T, store, sizeof store); CHECK(se_text_load(&T, "a\0b", 3) == -2);          // binary
    { char big[300]; memset(big, 'x', sizeof big); se_text_init(&T, store, sizeof store); CHECK(se_text_load(&T, big, sizeof big) == -1); }
    { int n; load("one\ntwo\n\nfour\n"); const char *l = se_line(&T, 2, &n); CHECK(l && n == 3 && !strncmp(l, "two", 3));
      l = se_line(&T, 3, &n); CHECK(l && n == 0); CHECK(se_line(&T, 5, &n) == NULL && se_line(&T, 0, &n) == NULL); }

    printf("[editing]\n");
    load("hostname=\"old\"\nverbose=\"TRUE\"\n");
    se_cmd_t c = se_exec(&T, "r 1 hostname=\"vesper\"");  CHECK(c.act == SE_NOP && T.dirty && is("hostname=\"vesper\"\nverbose=\"TRUE\"\n"));
    c = se_exec(&T, "a # added");                          CHECK(c.act == SE_NOP && is("hostname=\"vesper\"\nverbose=\"TRUE\"\n# added\n"));
    c = se_exec(&T, "i 2 # before verbose");               CHECK(is("hostname=\"vesper\"\n# before verbose\nverbose=\"TRUE\"\n# added\n"));
    c = se_exec(&T, "d 2");                                CHECK(is("hostname=\"vesper\"\nverbose=\"TRUE\"\n# added\n"));
    c = se_exec(&T, "r 3");                                CHECK(is("hostname=\"vesper\"\nverbose=\"TRUE\"\n\n"));      // empty text empties the line
    c = se_exec(&T, "i 4 last");                           CHECK(is("hostname=\"vesper\"\nverbose=\"TRUE\"\n\nlast\n"));  // lines + 1 appends
    c = se_exec(&T, "r 2   indented");                     CHECK(strstr(T.buf, "\n  indented\n") != NULL);              // spaces after the first one are kept
    c = se_exec(&T, "d 1"); c = se_exec(&T, "d 1"); c = se_exec(&T, "d 1"); c = se_exec(&T, "d 1"); CHECK(is("") && se_lines(&T) == 0);
    c = se_exec(&T, "a first");                            CHECK(is("first\n"));                                         // into an empty file

    printf("[errors leave the text alone]\n");
    load("x\ny\n");
    c = se_exec(&T, "r 3 z"); CHECK(c.act == SE_ERR && is("x\ny\n") && !T.dirty);
    c = se_exec(&T, "r 0 z"); CHECK(c.act == SE_ERR);
    c = se_exec(&T, "d 9");   CHECK(c.act == SE_ERR && is("x\ny\n"));
    c = se_exec(&T, "i 4 z"); CHECK(c.act == SE_ERR);
    c = se_exec(&T, "d");     CHECK(c.act == SE_ERR);
    c = se_exec(&T, "r x y"); CHECK(c.act == SE_ERR);
    c = se_exec(&T, "zap");   CHECK(c.act == SE_ERR);
    c = se_exec(&T, "wx");    CHECK(c.act == SE_ERR);
    { char fill[400]; memset(fill, 'q', sizeof fill - 1); fill[sizeof fill - 1] = 0; char cmd[420]; snprintf(cmd, sizeof cmd, "a %s", fill);
      c = se_exec(&T, cmd); CHECK(c.act == SE_ERR && is("x\ny\n")); }                                                    // too big for the buffer

    printf("[list, save, quit]\n");
    load("a\nb\nc\n");
    c = se_exec(&T, "p");     CHECK(c.act == SE_LIST && c.from == 1 && c.to == 3);
    c = se_exec(&T, "p 2");   CHECK(c.act == SE_LIST && c.from == 2 && c.to == 2);
    c = se_exec(&T, "p 2 3"); CHECK(c.act == SE_LIST && c.from == 2 && c.to == 3);
    c = se_exec(&T, "p 3 2"); CHECK(c.act == SE_ERR);
    c = se_exec(&T, "p 4");   CHECK(c.act == SE_ERR);
    c = se_exec(&T, "");      CHECK(c.act == SE_NOP);
    c = se_exec(&T, "h");     CHECK(c.act == SE_HELP);
    c = se_exec(&T, "q");     CHECK(c.act == SE_QUIT);                         // nothing changed: leaves at once
    c = se_exec(&T, "d 1");
    c = se_exec(&T, "q");     CHECK(c.act == SE_ERR);                          // unsaved changes are never dropped silently
    c = se_exec(&T, "q!");    CHECK(c.act == SE_QUIT);
    c = se_exec(&T, "w");     CHECK(c.act == SE_SAVE);
    c = se_exec(&T, "wq");    CHECK(c.act == SE_SAVEQUIT);
    load(""); c = se_exec(&T, "p"); CHECK(c.act == SE_ERR);

    printf("\n%d checks passed, %d failed\n", total - fails, fails);
    return fails ? 1 : 0;
}
