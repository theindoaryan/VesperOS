// SPDX-License-Identifier: BSD-3-Clause
#include "seedit.h"

void se_text_init(se_text_t *t, char *storage, int cap) { t->buf = storage; t->cap = cap; t->len = 0; t->dirty = 0; if (cap > 0) storage[0] = 0; }

int se_text_load(se_text_t *t, const char *data, int len) {
    int o = 0;
    for (int i = 0; i < len; i++) {
        if (data[i] == 0) return -2;
        if (data[i] == '\r') continue;
        if (o + 2 >= t->cap) return -1;
        t->buf[o++] = data[i];
    }
    if (o && t->buf[o - 1] != '\n') t->buf[o++] = '\n';
    t->buf[o] = 0; t->len = o; t->dirty = 0;
    return 0;
}

int se_lines(const se_text_t *t) { int n = 0; for (int i = 0; i < t->len; i++) if (t->buf[i] == '\n') n++; return n; }

// byte offset where line n starts; n == lines + 1 is the end of the text. -1 otherwise
static int line_off(const se_text_t *t, int n) {
    if (n < 1) return -1;
    int off = 0;
    for (int l = 1; l < n; l++) {
        while (off < t->len && t->buf[off] != '\n') off++;
        if (off >= t->len) return -1;
        off++;
    }
    return off;
}

const char *se_line(const se_text_t *t, int n, int *len) {
    int o = line_off(t, n);
    if (o < 0 || o >= t->len) return 0;
    int e = o; while (e < t->len && t->buf[e] != '\n') e++;
    if (len) *len = e - o;
    return t->buf + o;
}

// replaces bytes [a, b) with s (sl bytes) plus a newline when nl is set. 0, or -1 when it would not fit
static int splice(se_text_t *t, int a, int b, const char *s, int sl, int nl) {
    int add = sl + (nl ? 1 : 0), nlen = t->len - (b - a) + add;
    if (nlen + 1 >= t->cap) return -1;
    if (add < b - a) { for (int i = b; i < t->len; i++) t->buf[i - (b - a) + add] = t->buf[i]; }
    else if (add > b - a) { for (int i = t->len - 1; i >= b; i--) t->buf[i + add - (b - a)] = t->buf[i]; }
    for (int i = 0; i < sl; i++) t->buf[a + i] = s[i];
    if (nl) t->buf[a + sl] = '\n';
    t->len = nlen; t->buf[nlen] = 0; t->dirty = 1;
    return 0;
}

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }

static se_cmd_t fail(const char *m) { se_cmd_t c = { SE_ERR, 0, 0, m }; return c; }
static se_cmd_t ok(se_act_t a, int from, int to) { se_cmd_t c = { a, from, to, 0 }; return c; }

// a number at *p (leading spaces skipped). returns -1 when there is none
static int num(const char **p) {
    const char *s = *p; while (*s == ' ') s++;
    if (*s < '0' || *s > '9') return -1;
    int v = 0; while (*s >= '0' && *s <= '9') { if (v < 100000) v = v * 10 + (*s - '0'); s++; }
    *p = s; return v;
}
// the text of a command: what follows one space, spaces after that are part of it
static const char *rest(const char *p) { return *p == ' ' ? p + 1 : p; }

se_cmd_t se_exec(se_text_t *t, const char *cmd) {
    while (*cmd == ' ') cmd++;
    if (!*cmd) return ok(SE_NOP, 0, 0);
    int lines = se_lines(t);
    const char *p = cmd + 1;
    char c = cmd[0];
    if (cmd[1] && cmd[1] != ' ' && !(cmd[0] == 'w' && cmd[1] == 'q' && !cmd[2]) && !(cmd[0] == 'q' && cmd[1] == '!' && !cmd[2])) return fail("unknown command, h lists them");
    if (c == 'w' && cmd[1] == 'q') return ok(SE_SAVEQUIT, 0, 0);
    if (c == 'q' && cmd[1] == '!') return ok(SE_QUIT, 0, 0);
    switch (c) {
        case 'h': case '?': return ok(SE_HELP, 0, 0);
        case 'w': return ok(SE_SAVE, 0, 0);
        case 'q': return t->dirty ? fail("unsaved changes: w saves, q! throws them away") : ok(SE_QUIT, 0, 0);
        case 'p': case 'l': {
            if (lines == 0) return fail("the file is empty (a TEXT adds a line)");
            int a = num(&p), b;
            if (a < 0) { a = 1; b = lines; }
            else { b = num(&p); if (b < 0) b = a; }
            if (a < 1 || b > lines || a > b) return fail("no such line");
            return ok(SE_LIST, a, b);
        }
        case 'a': { const char *s = rest(p); return splice(t, t->len, t->len, s, slen(s), 1) ? fail("the file is full") : ok(SE_NOP, 0, 0); }
        case 'i': case 'r': case 'd': {
            int n = num(&p);
            if (n < 0) return fail("a line number is needed");
            if (c == 'i') { if (n < 1 || n > lines + 1) return fail("no such line"); int o = line_off(t, n); const char *s = rest(p); return splice(t, o, o, s, slen(s), 1) ? fail("the file is full") : ok(SE_NOP, 0, 0); }
            if (n < 1 || n > lines) return fail("no such line");
            int o = line_off(t, n), e = o; while (t->buf[e] != '\n') e++;
            e++;
            if (c == 'd') return splice(t, o, e, "", 0, 0) ? fail("the file is full") : ok(SE_NOP, 0, 0);
            const char *s = rest(p); return splice(t, o, e, s, slen(s), 1) ? fail("the file is full") : ok(SE_NOP, 0, 0);
        }
    }
    return fail("unknown command, h lists them");
}
